#include "Gui/Model/TerminalRows.h"

#include <algorithm>

namespace sim36::gui {

std::vector<host::TerminalSessionInfo> networkSessions(std::vector<host::TerminalSessionInfo> sessions)
{
    sessions.erase(std::remove_if(sessions.begin(), sessions.end(),
                                  [](const host::TerminalSessionInfo& s) { return s.local; }),
                   sessions.end());
    return sessions;
}

std::string terminalKey(const host::TerminalSessionInfo& session)
{
    return session.peer + " " + std::to_string(session.connectedSince.time_since_epoch().count());
}

bool canReset(const host::TerminalSessionInfo& session, bool constructed, bool microcodeCsp)
{
    using State = host::TerminalSessionInfo::State;
    if (!constructed || session.station.empty() || session.state != State::Attached) return false;
    if (session.kind != host::StationKind::Display) return false;
    // The console is only repainted, which either CSP can do.
    return session.station == "0.0" || !microcodeCsp;
}

std::string disconnectCommand(const host::TerminalSessionInfo& session)
{
    return session.station.empty() ? "disconnect client " + session.peer : "disconnect station " + session.station;
}

std::string resetCommand(const host::TerminalSessionInfo& session) { return "reset station " + session.station; }

}  // namespace sim36::gui
