// A whole definition checked and applied in one step, for a program that
// edits a draft (SimulatorSession::checkConfiguration, applyConfiguration).
#include <algorithm>
#include <memory>

#include "Host/OperatorIo.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/DiskBackend.h"

namespace sim36::monitor {

using configuration::ConfigField;
using configuration::ConfigProblem;
using configuration::EmulatorConfig;
using configuration::StationConfig;

namespace {

// Lets listenerFailed collect for as long as it lives.
class CollectWarnings {
public:
    CollectWarnings(std::vector<ConfigProblem>*& slot, std::vector<ConfigProblem>& into) : slot_(slot) { slot_ = &into; }
    ~CollectWarnings() { slot_ = nullptr; }
    CollectWarnings(const CollectWarnings&) = delete;
    CollectWarnings& operator=(const CollectWarnings&) = delete;

private:
    std::vector<ConfigProblem>*& slot_;
};

}  // namespace

std::vector<ConfigProblem> SimulatorSession::checkConfiguration(const EmulatorConfig& draft) const
{
    std::vector<ConfigProblem> problems = configuration::checkDraft(draft, guiTerminals_);
    // As `attach disk0` does; a running machine holds the current image.
    if (!draft.volumePath.empty() && draft.volumePath != definition_.volumePath) {
        try {
            storage::DiskBackend(draft.volumePath, storage::VolumeMode::ReadOnly);
        } catch (const std::runtime_error& e) {
            problems.push_back({ConfigField::disk("path"), e.what(), false});
        }
    }
    return problems;
}

std::vector<ConfigProblem> SimulatorSession::applyConfiguration(EmulatorConfig draft)
{
    requireConfigurable();
    draft.applyDefaultStationsIfNoneDeclared();
    std::vector<ConfigProblem> problems = checkConfiguration(draft);
    if (std::any_of(problems.begin(), problems.end(), [](const ConfigProblem& p) { return !p.onlyStopsIpl; })) {
        // The first one is the message, so it has to be one that refuses.
        std::stable_partition(problems.begin(), problems.end(), [](const ConfigProblem& p) { return !p.onlyStopsIpl; });
        throw ConfigurationError(std::move(problems));
    }

    draft.normalize();
    std::sort(draft.commLines.begin(), draft.commLines.end(),
              [](const auto& a, const auto& b) { return a.line < b.line; });
    draft.diskettePath = definition_.diskettePath;
    draft.disketteReadOnly = definition_.disketteReadOnly;
    draft.tape = definition_.tape ? std::make_unique<configuration::TapeConfig>(*definition_.tape) : nullptr;
    if (!draft.volumePath.empty() && draft.volumePath != definition_.volumePath) reportVolume(draft.volumePath);

    std::vector<ConfigProblem> warnings;
    const CollectWarnings collecting(applyWarnings_, warnings);
    std::swap(definition_, draft);   // `draft` is now the old definition
    activated_ = true;               // a draft is a whole definition

    // Every listener that moves or goes is closed before one is opened, so
    // an endpoint can change hands.
    for (const StationConfig& s : draft.stations) {
        const StationConfig* now = definition_.findStation(s.port, s.address);
        const auto backend = stationBackends_.find(s.id());
        if (backend != stationBackends_.end() && (now == nullptr || !backendFits(*now, backend->second.get())))
            closeStationBackend(s.id(), now != nullptr);
    }
    closeMovedTwx1();
    reconcileMultiplexer(draft);
    reconcileTwx1();
    reconcileListeners();
    publishView();
    return warnings;
}

void SimulatorSession::reconcileMultiplexer(const EmulatorConfig& old)
{
    // One that failed to start is tried again.
    if (!multiplexer_) multiplexerNeeded_ = false;
    if (multiplexer_) {
        for (const StationConfig& s : old.stations)
            if (definition_.findStation(s.port, s.address) == nullptr) multiplexer_->disconnectStation(s.id());
        const bool moved = old.multiplexHost != definition_.multiplexHost || old.multiplexPort != definition_.multiplexPort;
        if (moved && definition_.multiplexerNeeded(guiTerminals_)) {
            try {
                multiplexer_->rebind(definition_.multiplexHost, definition_.multiplexPort);
                host::print("station multiplexer: now listening on {}\n", multiplexer_->endpoint());
            } catch (const std::runtime_error& e) {
                // Without a listener there is no multiplexer; `set terminal
                // multiplex on` tries again.
                stopMultiplexer();
                listenerFailed(ConfigField::multiplex(), e.what());
            }
        }
    }
    // Starts or stops it, and drops clients from stations it no longer serves.
    reconcileAccess();
}

void SimulatorSession::listenerFailed(ConfigField field, const std::string& message)
{
    if (applyWarnings_ != nullptr) applyWarnings_->push_back({std::move(field), message, false});
    else if (bindFailureIsFatal()) throw MonitorError(message);
    host::print("warning: {}\n", message);
}

}  // namespace sim36::monitor
