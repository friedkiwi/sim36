#include "Cli/Prompt.h"

#include <cstdio>
#include <exception>
#include <iostream>
#include <utility>

#include "Cli/Console.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"

namespace sim36::cli {

using monitor::CommandRegistry;

void TerminalIo::write(std::string_view text) { fmt::print(stdout, "{}", text); }

void TerminalIo::flush() { std::fflush(stdout); }

bool TerminalIo::interactive() const { return Console::isInteractive(); }

std::optional<std::string> TerminalIo::ask(const std::string& question)
{
    fmt::print("{} ", question);
    flush();
    std::string answer;
    if (!std::getline(std::cin, answer)) return std::nullopt;
    return answer;
}

bool TerminalIo::confirm(const std::string& question)
{
    const std::string answer = ask(question + " [y/N]").value_or("");
    return monitor::equalsIgnoreCase(answer, "y") || monitor::equalsIgnoreCase(answer, "yes");
}

void runPrompt(monitor::SimulatorSession& session)
{
    host::print("SIM/36 - System/36 emulator\n");
    host::print("type 'help' for commands, 'quit' to exit\n");
    Console console;
    console.setCompleter([](const std::vector<std::string>& preceding) {
        CommandRegistry::Completion c = CommandRegistry::complete(preceding);
        return Console::Completion{std::move(c.words), c.paths};
    });
    // A router credential typed at the prompt must not reach the history file.
    console.setHistoryFilter([](const std::string& line) { return !CommandRegistry::carriesSecret(line); });
    while (!session.quitRequested()) {
        std::optional<std::string> line = console.readLine(monitor::SimulatorSession::kPrompt);
        if (!line) break;
        try {
            session.execute(*line);
        } catch (const std::exception& e) {
            host::print("error: {}\n", e.what());
        }
    }
}

}  // namespace sim36::cli
