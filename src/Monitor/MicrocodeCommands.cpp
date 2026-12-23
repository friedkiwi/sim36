// `microcode`: drive a microcode control storage processor by hand, for the
// cross-check against the research emulator (docs/hardware-csp.md, "Running
// the cross-check").
//
//   microcode power-on            the CSP's power-on: main storage reset,
//                                 control storage cleared, the IPL ROS
//                                 loaded, the CSP reset; nothing runs
//   microcode trace <file>|off    write one line per CSP instruction to
//                                 <file> (CspTrace.h has the format)
//   microcode run [count]         run the CSP (and the MSP when the CSP
//                                 starts it) until it stops or <count> CSP
//                                 instructions have run, then report
//   microcode status              instruction count, level, stop, SRC
//
// The command constructs the machine when there is none yet, without the
// IPL that `ipl` runs, so a trace can be in place before the first
// instruction.  It works only when the machine's CSP type is microcode.
#include "Monitor/MonitorCli.h"

#include <charconv>
#include <memory>

#include <fmt/format.h>

#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/CspTrace.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"

namespace sim36::monitor {

using processors::microcode::CspStop;
using processors::microcode::CspTraceFile;
using processors::microcode::MicrocodeControlProcessor;

namespace {

constexpr const char* kUsage = "usage: microcode power-on|trace <file>|trace off|run [count]|status";
// One `microcode run` without a count: far more than any IPL ROS takes to
// reach its first stop, small enough to come back on a ROS that loops.
constexpr uint64_t kDefaultRunCount = 50'000'000;
constexpr uint64_t kRunSlice = 100'000;

// The open trace file.  The monitor holds one machine at a time and the
// core only points at the sink, so the file lives here, outside both: it is
// replaced by the next `microcode trace` and closed at exit.
std::unique_ptr<CspTraceFile>& traceFile()
{
    static std::unique_ptr<CspTraceFile> file;
    return file;
}

const char* stopName(CspStop stop)
{
    switch (stop) {
    case CspStop::None: return "running";
    case CspStop::ProcessorCheckHalt: return "processor check halt";
    case CspStop::UndefinedOperation: return "undefined operation";
    case CspStop::NestedMachineCheck: return "machine check on the machine-check level";
    case CspStop::Wait: return "wait";
    case CspStop::PowerOff: return "power off";
    case CspStop::Breakpoint: return "breakpoint";
    case CspStop::ProgramCheckLight: return "program check light";
    case CspStop::ServiceRequest: return "service request not performed";
    }
    return "unknown";
}

// A count of CSP instructions: decimal, at least 1.
uint64_t instructionCount(const std::string& text)
{
    uint64_t n = 0;
    const char* end = text.data() + text.size();
    const auto [p, ec] = std::from_chars(text.data(), end, n);
    if (ec != std::errc() || p != end || n == 0)
        throw MonitorError("microcode run: the instruction count must be a decimal number of at least 1, not '" +
                           text + "'");
    return n;
}

std::string statusLine(MicrocodeControlProcessor& csp)
{
    const auto& s = csp.state();
    std::string line = fmt::format("microcode: {} instructions, level {}, SRC {:04X}", s.instructions,
                                   CspTraceFile::levelChar(s.level), s.lsr[0x0B]);
    if (s.stop == CspStop::None) return line + ", not stopped";
    line += fmt::format(", stopped: {} at {:04X}", stopName(s.stop), s.stopAddress);
    if (!s.stopDetail.empty()) line += " (" + s.stopDetail + ")";
    return line;
}

}  // namespace

void MonitorCli::microcodeCommand(const std::vector<std::string>& a)
{
    if (refuseWhileRunning("microcode")) return;
    if (a.size() < 2) throw MonitorError(kUsage);
    auto* csp = dynamic_cast<MicrocodeControlProcessor*>(&m_.controlProcessor());
    if (csp == nullptr)
        throw MonitorError(fmt::format("'microcode' needs a microcode CSP; this machine's is {} "
                                       "(set machine csp-type microcode, then reset)",
                                       m_.controlProcessor().modelName()));
    const std::string sub = toLower(a[1]);
    if (sub == "power-on" && a.size() == 2) {
        csp->mainStorage().reset();
        csp->bringUpControlProcessor();
        fmt::print("microcode: powered on; control storage loaded, CSP reset\n");
    } else if (sub == "trace" && a.size() == 3) {
        std::unique_ptr<CspTraceFile>& file = traceFile();
        if (equalsIgnoreCase(a[2], "off")) {
            csp->core().setTraceSink(nullptr);
            if (file) fmt::print("microcode trace off: {} lines in {}\n", file->lines(), file->path());
            file.reset();
            return;
        }
        std::unique_ptr<CspTraceFile> next;
        try {
            next = std::make_unique<CspTraceFile>(a[2]);
        } catch (const std::runtime_error& e) {
            throw MonitorError(e.what());
        }
        // The core moves to the new file before the old one closes.
        csp->core().setTraceSink(next.get());
        file = std::move(next);
        fmt::print("microcode trace to {}\n", file->path());
    } else if (sub == "run" && a.size() <= 3) {
        uint64_t left = a.size() == 3 ? instructionCount(a[2]) : kDefaultRunCount;
        while (left > 0 && csp->state().stop == CspStop::None) {
            const uint64_t slice = left < kRunSlice ? left : kRunSlice;
            const uint64_t ran = csp->run(slice);
            left -= ran < left ? ran : left;
            if (ran < slice) break;
        }
        if (traceFile()) traceFile()->flush();
        fmt::print("{}\n", statusLine(*csp));
    } else if (sub == "status" && a.size() == 2) {
        fmt::print("{}\n", statusLine(*csp));
        if (traceFile()) fmt::print("microcode trace: {} lines in {}\n", traceFile()->lines(), traceFile()->path());
    } else {
        throw MonitorError(kUsage);
    }
}

}  // namespace sim36::monitor
