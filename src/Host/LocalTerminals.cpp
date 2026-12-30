#include "Host/LocalTerminals.h"

#include <algorithm>
#include <utility>

namespace sim36::host {

LocalTerminals::~LocalTerminals() { sync({}); }

std::vector<std::string> LocalTerminals::stations() const
{
    std::lock_guard<std::mutex> lock(gate_);
    std::vector<std::string> ids;
    for (const auto& pair : entries_) ids.push_back(pair.first);
    return ids;
}

std::shared_ptr<LocalTerminalSession> LocalTerminals::session(const std::string& station) const
{
    std::lock_guard<std::mutex> lock(gate_);
    auto it = entries_.find(station);
    return it == entries_.end() ? nullptr : it->second.session;
}

bool LocalTerminals::attach(const std::string& station, LocalTerminalSession::Terminal terminal)
{
    // Held throughout, so the backend cannot go away under the repaint.
    std::lock_guard<std::mutex> lock(gate_);
    auto it = entries_.find(station);
    if (it == entries_.end() || !it->second.session->connected()) return false;
    auto* display = dynamic_cast<WorkstationBackend*>(it->second.backend);
    const bool console = display != nullptr && display->isConsoleAttachment();
    if (console) it->second.session->dropHeld();
    it->second.session->attachTerminal(std::move(terminal));
    if (console) display->repaintConsole();
    return true;
}

void LocalTerminals::detach(const std::string& station)
{
    if (auto s = session(station)) s->detachTerminal();
}

void LocalTerminals::sync(const std::vector<std::string>& stations)
{
    std::vector<std::shared_ptr<LocalTerminalSession>> gone;
    {
        std::lock_guard<std::mutex> lock(gate_);
        for (auto it = entries_.begin(); it != entries_.end();) {
            const bool wanted = std::find(stations.begin(), stations.end(), it->first) != stations.end();
            if (wanted && it->second.session->connected()) {
                ++it;
                continue;
            }
            gone.push_back(it->second.session);
            it = entries_.erase(it);
        }
        for (const std::string& id : stations)
            if (entries_.count(id) == 0)
                entries_[id].session = std::make_shared<LocalTerminalSession>("station " + id, trace_);
    }
    for (auto& s : gone) s->dispose();
}

bool LocalTerminals::switchOff(const std::string& station)
{
    // Outside the lock: the terminal is told.
    const std::shared_ptr<LocalTerminalSession> s = session(station);
    if (s == nullptr || !s->connected()) return false;
    s->dispose();
    return true;
}

bool LocalTerminals::renew(const std::string& station)
{
    std::shared_ptr<LocalTerminalSession> ended;
    std::lock_guard<std::mutex> lock(gate_);
    const auto it = entries_.find(station);
    if (it == entries_.end() || it->second.session->connected()) return false;
    ended = std::exchange(it->second.session, std::make_shared<LocalTerminalSession>("station " + station, trace_));
    it->second.backend = nullptr;
    return true;
}

void LocalTerminals::rebind(const std::vector<MultiplexStationView>& stations)
{
    std::lock_guard<std::mutex> lock(gate_);
    for (const MultiplexStationView& v : stations) {
        auto it = entries_.find(v.id);
        if (it == entries_.end() || v.backend == nullptr || it->second.backend == v.backend) continue;
        if (!it->second.session->connected()) continue;
        if (v.backend->adoptSession(it->second.session)) it->second.backend = v.backend;
        else trace_->ws("station {}: GUI terminal refused; another client is attached", v.id);
    }
}

void LocalTerminals::reclaim()
{
    std::lock_guard<std::mutex> lock(gate_);
    for (auto& pair : entries_) {
        if (pair.second.backend != nullptr) pair.second.backend->releaseSession();
        pair.second.backend = nullptr;
    }
}

std::vector<TerminalSessionInfo> LocalTerminals::sessions(bool attached) const
{
    using State = TerminalSessionInfo::State;
    std::lock_guard<std::mutex> lock(gate_);
    std::vector<TerminalSessionInfo> list;
    for (const auto& pair : entries_)
        if (pair.second.session->connected()) {
            list.push_back(TerminalSessionInfo::of(*pair.second.session, pair.first, StationKind::Display,
                                                   attached ? State::Attached : State::Parked));
            list.back().local = true;
        }
    return list;
}

}  // namespace sim36::host
