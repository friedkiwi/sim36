#include "Processors/Microcode/MicrocodeControlProcessor.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <system_error>

#include "Configuration/EmulatorConfig.h"
#include "Firmware/FirmwareExtract.h"
#include "Firmware/FirmwareLocator.h"
#include "Firmware/FirmwareTable.h"
#include "Machine/MachineState.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/Bootstrap.h"

namespace sim36::processors::microcode {

namespace {

// Where the well-known firmware files live: the current folder, as for the
// `firmware` commands.
std::string firmwareFolder()
{
    std::error_code ec;
    const std::filesystem::path here = std::filesystem::current_path(ec);
    return ec ? std::string(".") : here.u8string();
}

constexpr const char* kLevelFiveAnswer =
    "the microcode control storage processor serves MSP events through level 5, not as host calls";

}  // namespace

MicrocodeControlProcessor::MicrocodeControlProcessor(machine::MachineState& m, const configuration::EmulatorConfig& cfg,
                                                     monitor::Tracer& trace)
    : m_(m),
      cfg_(cfg),
      trace_(trace),
      family_(CspFamily::forModel(cfg.model)),
      cs_(family_.installedControlStoreWords)
{
    msp_ = std::make_unique<MainStorageProcessor>(m_, *this, trace_);
    bridge_ = std::make_unique<MspBridge>(state_, family_, *msp_, m_);
    panel_ = std::make_unique<PanelServiceProcessor>(family_);
    channel_ = std::make_unique<Channel>(state_, family_);
    control_ = std::make_unique<CspProcessorControl>(state_, family_, *bridge_, *panel_);
    core_ = std::make_unique<CspCore>(state_, cs_, family_, *bridge_, *channel_, *control_);
    channel_->setCore(core_.get());
    // The MSP begins stopped, as after an MSP reset: only the CSP starts it.
    bridge_->resetMsp();
}

MicrocodeControlProcessor::~MicrocodeControlProcessor() = default;

std::string MicrocodeControlProcessor::modelName() const { return "microcode"; }

void MicrocodeControlProcessor::powerOnReset(const std::function<void()>& clearScheduledEvents)
{
    msp_->reset();
    bridge_->resetMsp();
    clearScheduledEvents();
    bringUpControlProcessor();
    iplMainProcessor();
}

// Stage A.  The ROS is found the way `firmware status` finds it, without
// asking: a ROS that is missing is an error that names the file and the
// commands that fetch it, and nothing is downloaded at power-on.
void MicrocodeControlProcessor::bringUpControlProcessor()
{
    const firmware::RosImage* image = firmware::findRosImage(family_.firmwareModel);
    if (image == nullptr)
        throw firmware::FirmwareError("the microcode CSP knows no IPL ROS for machine model " + family_.model);
    const firmware::FirmwareLocator locator(firmwareFolder());
    const auto configured = cfg_.firmwarePaths.find(image->model);
    const firmware::RosLookup found =
        locator.locate(*image, configured == cfg_.firmwarePaths.end() ? std::string() : configured->second);
    if (found.source == firmware::RosSource::Missing) throw firmware::FirmwareError(locator.missingMessage(*image));
    const firmware::RosLoad ros = firmware::FirmwareLocator::load(found);

    state_ = CspState{};
    Bootstrap::powerOn(cs_, family_, ros);
    bridge_->resetMsp();
    core_->reset();
}

void MicrocodeControlProcessor::iplMainProcessor() { runLoop(kIplInstructionCap, true); }

void MicrocodeControlProcessor::controlStorageTerminate() {}
bool MicrocodeControlProcessor::powerOffRequested() const { return state_.stop == CspStop::PowerOff; }

// ---- MSP events ----------------------------------------------------------------
// With its hardware surfaces on, the MSP stops itself, latches the cause and
// raises level 5 for every event, and asks only onHardwareStop().  The
// native-model forms are answered as the hardware would: by level 5.

controlstorage::DispatchClass MicrocodeControlProcessor::classify(uint8_t) const
{
    return controlstorage::DispatchClass::Immediate;
}
bool MicrocodeControlProcessor::svc(controlstorage::SvcRequest&) { return false; }
std::string MicrocodeControlProcessor::lastRefusal() const
{
    return state_.stopDetail.empty() ? std::string(kLevelFiveAnswer) : state_.stopDetail;
}
bool MicrocodeControlProcessor::raiseStorageProtection(uint16_t, bool, StorageExceptionCause) { return false; }
bool MicrocodeControlProcessor::consumeInvalidOpcodeCheck(uint16_t) { return true; }
bool MicrocodeControlProcessor::extendedControlStore(uint8_t, uint8_t, uint16_t) { return false; }
MspEventOutcome MicrocodeControlProcessor::onSupervisorCall(controlstorage::SvcRequest&)
{
    return MspEventOutcome::Level5Pending;
}
// Both causes latch the same storage exception (SB5 01, SB2 02) and raise
// level 5: the cause matters only to the native model's report.
MspEventOutcome MicrocodeControlProcessor::onStorageException(uint16_t, bool, StorageExceptionCause)
{
    return MspEventOutcome::Level5Pending;
}
MspEventOutcome MicrocodeControlProcessor::onInvalidInstruction(uint16_t) { return MspEventOutcome::Level5Pending; }
MspEventOutcome MicrocodeControlProcessor::onExtendedControlStore(uint8_t, uint8_t, uint16_t)
{
    return MspEventOutcome::Level5Pending;
}
MspEventOutcome MicrocodeControlProcessor::onHardwareStop(MspStopCause) { return MspEventOutcome::Level5Pending; }

// ---- the run loop ----------------------------------------------------------------

// The request each level 1-5 sees, the 8-ms timer's latch included: a change
// is a point where the CSP and the MSP synchronise.
std::array<bool, 6> MicrocodeControlProcessor::pendingRequests() const
{
    std::array<bool, 6> r{};
    for (int k = 1; k <= 5; ++k) r[k] = state_.levelRequest(k);
    return r;
}

uint64_t MicrocodeControlProcessor::run(uint64_t cspInstructions) { return runLoop(cspInstructions, false); }

// One guest thread, one clock in CSP instruction units (spec 00 section 5).
// While the MSP runs, each MSP instruction follows a quantum of up to
// kCspPerMspInstruction CSP instructions.  A quantum ends early at a point
// where the two synchronise: a CSP access to the MSP (a register, a run
// control, main storage), the MSP's level 5 request, or a newly raised
// interrupt request (a device completion).  The MSP instruction that
// follows then sees what the CSP just did.  An MSP held by a temporary stop
// request at a preemption point does not run.
uint64_t MicrocodeControlProcessor::runLoop(uint64_t limit, bool untilMspStarts)
{
    uint64_t ran = 0;
    mspLastRun_ = 0;
    while (ran < limit) {
        if (untilMspStarts && bridge_->mspRunning()) break;
        const bool mspRuns = bridge_->mspRunning() && !bridge_->mspHeld();
        const uint64_t quantum = mspRuns ? std::min<uint64_t>(kCspPerMspInstruction, limit - ran) : limit - ran;
        bridge_->takeSynchronisation();
        bool cspStopped = false;
        for (uint64_t i = 0; i < quantum; ++i) {
            bridge_->sampleLevelFive();
            const std::array<bool, 6> requests = pendingRequests();
            if (!core_->step()) {
                cspStopped = true;
                break;
            }
            ++ran;
            if (bridge_->takeSynchronisation() || pendingRequests() != requests) break;
            // While the MSP is stopped there is nothing to interleave, but
            // the stage B search still ends at its start.
            if (!mspRuns && (bridge_->mspRunning() || ran >= limit)) break;
        }
        if (cspStopped) break;
        if (mspRuns) {
            msp_->step();
            ++mspLastRun_;
            bridge_->sampleLevelFive();
        }
    }
    return ran;
}

}  // namespace sim36::processors::microcode
