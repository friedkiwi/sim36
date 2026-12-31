#include "Host/OperatorIo.h"

#include <atomic>
#include <cstdio>

namespace sim36::host {

namespace {

class StandardOutput final : public OperatorIo {
public:
    void write(std::string_view text) override { fmt::print(stdout, "{}", text); }
    void flush() override { std::fflush(stdout); }
    std::optional<std::string> ask(const std::string&) override { return std::nullopt; }
    bool confirm(const std::string&) override { return false; }
};

std::atomic<OperatorIo*> installed{nullptr};

}  // namespace

OperatorIo& OperatorIo::current()
{
    static StandardOutput standard;
    OperatorIo* io = installed.load();
    return io != nullptr ? *io : standard;
}

void OperatorIo::writeError(std::string_view text) noexcept { std::fwrite(text.data(), 1, text.size(), stderr); }

std::optional<FaultReport> OperatorIo::askFault()
{
    FaultReport report;
    report.happened = ask("What happened?").value_or("");
    report.reproduction = ask("How can it be reproduced?").value_or("");
    return report;
}

void OperatorIo::use(OperatorIo* io) { installed.store(io); }

}  // namespace sim36::host
