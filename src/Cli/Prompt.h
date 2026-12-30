// The command line's side of the core: standard output, questions asked on
// standard input, and the interactive prompt.
#pragma once

#include "Host/OperatorIo.h"

namespace sim36::monitor { class SimulatorSession; }

namespace sim36::cli {

class TerminalIo final : public host::OperatorIo {
public:
    void write(std::string_view text) override;
    void flush() override;
    bool interactive() const override;
    std::optional<std::string> ask(const std::string& question) override;
    bool confirm(const std::string& question) override;
};

// Reads and runs commands until `quit` or the end of input.
void runPrompt(monitor::SimulatorSession& session);

}  // namespace sim36::cli
