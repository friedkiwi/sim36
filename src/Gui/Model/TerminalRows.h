// The rows of the Network Terminals window, and the commands for one.
#pragma once

#include <string>
#include <vector>

#include "Host/TerminalSession.h"

namespace sim36::gui {

// The sessions that came over the network, in the order given.
std::vector<host::TerminalSessionInfo> networkSessions(std::vector<host::TerminalSessionInfo> sessions);

// Names one connection for as long as it lasts, also when it moves from the
// menu to a station.
std::string terminalKey(const host::TerminalSessionInfo& session);

// Whether `reset station` works on the station of this session.
bool canReset(const host::TerminalSessionInfo& session, bool constructed, bool microcodeCsp);

std::string disconnectCommand(const host::TerminalSessionInfo& session);
std::string resetCommand(const host::TerminalSessionInfo& session);

}  // namespace sim36::gui
