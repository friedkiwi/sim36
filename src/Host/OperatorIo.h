// The core's way to its operator, whichever program it runs in.
//
// The command line writes to standard output and asks at its prompt; a GUI
// has neither.  Everything the core prints for the operator goes through
// `host::print`, and every question through `ask` and `confirm`.
//
// There is one per process: stations, the tracer and the guest thread print
// with no session at hand.  Any thread may call `write`; an implementation
// keeps one call's text together.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <fmt/format.h>

namespace sim36::host {

class OperatorIo {
public:
    virtual ~OperatorIo() = default;

    // Text for the operator, with its newlines.  May throw std::system_error
    // when it cannot be written.
    virtual void write(std::string_view text) = 0;
    // Show now what was written.
    virtual void flush() {}

    // An operator is there to answer.  Without one, a command that needs a
    // yes is refused and a listener that cannot bind is an error.
    virtual bool interactive() const { return false; }
    // A line of text in answer to `question`; nullopt when there is none.
    virtual std::optional<std::string> ask(const std::string& question) = 0;
    // Yes or no.  Called only when interactive.
    virtual bool confirm(const std::string& question) = 0;

    // Standard output and no operator, until a program installs its own.
    static OperatorIo& current();
    // Install `io`, or the default with nullptr.  It is borrowed: install it
    // before the first session and remove it after the last.
    static void use(OperatorIo* io);
};

template <typename... Args>
void print(fmt::format_string<Args...> format, Args&&... args)
{
    OperatorIo::current().write(fmt::format(format, std::forward<Args>(args)...));
}

}  // namespace sim36::host
