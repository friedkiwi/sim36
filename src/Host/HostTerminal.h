// What the command line asks the host about its terminal and its user.
#pragma once

#include <filesystem>

namespace sim36::host {

class HostTerminal {
public:
    // True when standard input is a terminal.
    static bool inputIsTerminal();

    // The per-user folder for state that outlives a run, such as the command
    // history: %LOCALAPPDATA% on Windows, ~/Library/Application Support on
    // macOS, $XDG_STATE_HOME (~/.local/state) elsewhere.  Not created; empty
    // when the host names no home or profile folder.
    static std::filesystem::path userStateDirectory();
};

}  // namespace sim36::host
