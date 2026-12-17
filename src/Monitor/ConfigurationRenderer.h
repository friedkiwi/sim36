// The two deliberate representations of an emulator definition.
//
// Human output describes the effective values without pretending to be a
// command file.  Replay output contains only monitor commands and can be
// used as a startup file for a fresh session.
#pragma once

#include <string>

#include "Configuration/EmulatorConfig.h"

namespace sim36::monitor {

class ConfigurationRenderer {
public:
    static std::string renderHuman(const configuration::EmulatorConfig& config, bool latched);
    // Only the commands whose values differ from a fresh session's: replayed
    // as a startup file, or into a fresh interactive session, they rebuild
    // the same definition.  A definition entirely at its defaults renders as
    // the single line kAllDefaultsComment.
    static std::string renderReplay(const configuration::EmulatorConfig& config);
    static constexpr const char* kAllDefaultsComment = "# all settings are at their defaults";
    // The machine's devices only: media and communications lines.
    static std::string renderDevices(const configuration::EmulatorConfig& config);

    // `show machine`: the selected model's identity, field by field, and the
    // models that can be selected.
    static std::string renderMachine(const configuration::EmulatorConfig& config);

    // Quote one argument for CommandLine::tokenize, including the empty
    // string, apostrophe and backslash cases.
    static std::string quoteArgument(const std::string& value);
};

}  // namespace sim36::monitor
