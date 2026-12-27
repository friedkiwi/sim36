// The debug forms added after the attachments' bring-up
// (docs/hardware-csp.md section 17.6): the processor event breakpoints
// (`break csp[:c0] src|level|io`), reporting breakpoints (`report`), the
// history ring (`show cpu|csp history|hot`) and the run-time symbol file
// (`set csp symbols`).
//
// The naming rule: `cs` is control storage, an address space (`break cs
// 6495`, `dis cs`); `csp` is the processor (`break csp src change`, `show
// csp`); `cpu` is the MSP (`show cpu history`).
#include "Monitor/MonitorCli.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>

#include <fmt/format.h>

#include "Monitor/CommandRegistry.h"
#include "Monitor/NumberArgument.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/CspDebug.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspTrace.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"

namespace sim36::monitor {

using processors::microcode::CspCondition;
using processors::microcode::CspDebug;
using processors::microcode::CspInstruction;
using processors::microcode::CspInstructionSet;
using processors::microcode::CspLevel;
using processors::microcode::CspProcessorView;
using processors::microcode::CspTraceFile;
using processors::microcode::CspTraceRecord;

namespace {

constexpr std::size_t kDefaultHistoryLines = 32;
constexpr std::size_t kDefaultHotLines = 16;

std::size_t countArgument(const std::vector<std::string>& a, std::size_t at, std::size_t fallback, const char* what)
{
    if (a.size() <= at) return fallback;
    return static_cast<std::size_t>(intArgument(a[at], what, 1, 0x10000));
}

uint16_t deviceArgument(const std::string& text)
{
    return static_cast<uint16_t>(hexArgument(text, "device address", 0xFF));
}

}  // namespace

bool MonitorCli::processorWord(const std::string& w)
{
    const std::string l = toLower(w);
    return l == "csp" || l.rfind("csp:", 0) == 0;
}

// `report` as the word at `at`: the breakpoint reports and runs on.
bool MonitorCli::takeReportWord(const std::vector<std::string>& a, std::size_t at)
{
    return a.size() > at && equalsIgnoreCase(a[at], "report");
}

// A control storage address: hex, or a name from the processor's symbol file.
int MonitorCli::controlStorageAddress(const CspProcessorView& cp, const std::string& text, const std::string& what)
{
    uint16_t at = 0;
    if (const CspDebug* d = cp.core->debugState(); d != nullptr && d->lookup(text, at)) return at;
    return hexArgument(text, what, 0xFFFF);
}

// `break csp[:c0] src <hex>|change [report]`, `level <0-5|m> [report]`,
// `io <device>[-<device>] [report]`.
void MonitorCli::breakProcessorEvent(const std::vector<std::string>& a)
{
    const CspProcessorView cp = cspProcessor(a[1]);
    const std::string usage = fmt::format(
        "break {0} src <hex>|change [report] | break {0} level <0-5|m> [report] | break {0} io <device>[-<device>] [report]",
        toLower(a[1]));
    if (a.size() < 4) { fmt::print("{}\n", usage); return; }
    const std::string kind = toLower(a[2]);
    CspCondition c;
    if (kind == "src") {
        if (equalsIgnoreCase(a[3], "change")) {
            c.kind = CspCondition::Kind::SrcChange;
        } else {
            c.kind = CspCondition::Kind::Src;
            c.first = static_cast<uint16_t>(hexArgument(a[3], "SRC value", 0xFFFF));
        }
    } else if (kind == "level") {
        c.kind = CspCondition::Kind::Level;
        const std::string l = toLower(a[3]);
        if (l == "m") c.first = static_cast<uint16_t>(CspLevel::MachineCheck);
        else c.first = static_cast<uint16_t>(intArgument(l, "level", 0, 5));
    } else if (kind == "io") {
        c.kind = CspCondition::Kind::Io;
        const std::string& range = a[3];
        const auto dash = range.find('-');
        c.first = deviceArgument(range.substr(0, dash));
        c.last = dash == std::string::npos ? c.first : deviceArgument(range.substr(dash + 1));
        if (c.last < c.first) throw MonitorError("io: the last device is below the first");
    } else {
        fmt::print("{}\n", usage);
        return;
    }
    c.report = takeReportWord(a, 4);
    if (a.size() > (c.report ? 5u : 4u)) { fmt::print("{}\n", usage); return; }
    cp.core->debug().addCondition(c);
    cp.core->debugChanged();
    fmt::print("breakpoint set on {} {}\n", cp.selector.empty() ? "csp" : "csp:" + cp.selector, c.text());
}

// `break clear csp[:c0]`: that processor's event breakpoints.
void MonitorCli::breakClearProcessor(const std::vector<std::string>& a)
{
    const CspProcessorView cp = cspProcessor(a[2]);
    std::size_t n = 0;
    if (cp.core->debugState() != nullptr) {
        n = cp.core->debug().clearConditions();
        cp.core->debugChanged();
    }
    fmt::print("cleared {} event breakpoint(s) on {}\n", n, toLower(a[2]));
}

// `break cpu svc [<r>] [report]`, `break cpu stop [report]`: the MSP's
// self-stops, which request level 5 of the microcode CSP.
void MonitorCli::breakMspEvent(const std::vector<std::string>& a)
{
    auto* microcode = microcodeCsp();
    if (microcode == nullptr)
        throw MonitorError("break cpu watches the MSP's requests to the microcode CSP; this machine's CSP is " +
                           m_.config.cspType + " (use `trace svc`)");
    const char* usage = "break cpu svc [<hex R>] [report] | break cpu stop [report]";
    if (a.size() < 3) { fmt::print("{}\n", usage); return; }
    processors::microcode::MicrocodeControlProcessor::MspCondition c;
    std::size_t next = 3;
    if (equalsIgnoreCase(a[2], "svc")) {
        c.svcOnly = true;
        if (a.size() > 3 && !equalsIgnoreCase(a[3], "report")) {
            c.r = hexArgument(a[3], "SVC R byte", 0xFF);
            next = 4;
        }
    } else if (!equalsIgnoreCase(a[2], "stop")) {
        fmt::print("{}\n", usage);
        return;
    }
    c.report = takeReportWord(a, next);
    if (a.size() > next + (c.report ? 1 : 0)) { fmt::print("{}\n", usage); return; }
    microcode->addMspCondition(c);
    fmt::print("breakpoint set on cpu {}\n", c.text());
}

void MonitorCli::breakClearMsp()
{
    auto* microcode = microcodeCsp();
    const std::size_t n = microcode != nullptr ? microcode->clearMspConditions() : 0;
    fmt::print("cleared {} event breakpoint(s) on cpu\n", n);
}

// The event breakpoints of every processor, for `break list`.
std::vector<std::string> MonitorCli::processorEventLines()
{
    std::vector<std::string> lines;
    auto* microcode = microcodeCsp();
    if (microcode == nullptr) return lines;
    for (const auto& c : microcode->mspConditions()) lines.push_back("  cpu " + c.text());
    for (const auto& p : microcode->processors()) {
        const CspDebug* d = p.core->debugState();
        if (d == nullptr) continue;
        for (const CspCondition& c : d->conditions())
            lines.push_back(fmt::format("  {} {}", p.selector.empty() ? "csp" : "csp:" + p.selector, c.text()));
    }
    return lines;
}

void MonitorCli::clearProcessorEvents()
{
    auto* microcode = microcodeCsp();
    if (microcode == nullptr) return;
    microcode->clearMspConditions();
    for (const auto& p : microcode->processors())
        if (p.core->debugState() != nullptr) {
            p.core->debug().clearConditions();
            p.core->debugChanged();
        }
}

// The MSP's reporting breakpoints print the registers and run on.
void MonitorCli::installMspBreakReporter()
{
    m_.msp().onBreakpointReport = [this](uint16_t iar, const std::string& description) {
        const machine::MspRegisters& r = m_.state.msp;
        fmt::print("break {:04X}{}: {} instructions, IAR {:04X}, XR1 {:04X}, XR2 {:04X}, ARR {:04X}, PSR {:02X}\n", iar,
                   description.empty() ? "" : " (" + description + ")", m_.msp().instructionsExecuted(), r.iar, r.xr1,
                   r.xr2, r.arr, r.psr());
    };
}

// `show csp[:c0] history [n]` and `show csp[:c0] hot [n]`.
void MonitorCli::showCspHistory(const CspProcessorView& cp, const std::vector<std::string>& a)
{
    const std::string what = toLower(a[2]);
    const CspDebug* d = cp.core->debugState();
    if (d == nullptr || d->historyCount() == 0) {
        fmt::print("no {} history: `trace history` keeps it from the next instruction on\n", cp.space);
        return;
    }
    if (what == "hot") {
        const std::size_t n = countArgument(a, 3, kDefaultHotLines, "address count");
        const auto total = static_cast<double>(d->historyCount());
        fmt::print("{} hottest {} addresses of the last {} instructions:\n", n, cp.space, d->historyCount());
        for (const auto& [address, count] : d->hot(n)) {
            const std::string name = d->name(address);
            fmt::print("  {} {:04X}  {:>6}  {:5.1f}%{}\n", cp.space, address, count, 100.0 * static_cast<double>(count) / total,
                       name.empty() ? "" : "  " + name);
        }
        return;
    }
    const std::size_t n = countArgument(a, 3, kDefaultHistoryLines, "instruction count");
    const std::vector<CspTraceRecord> records = d->history(n);
    fmt::print("last {} {} instruction(s), oldest first (count level address word word2 src):\n", records.size(),
               cp.space);
    for (std::size_t i = 0; i < records.size(); ++i) {
        const CspTraceRecord& r = records[i];
        if (i != 0 && records[i - 1].level != r.level) fmt::print("-- level {}\n", CspTraceFile::levelChar(r.level));
        // The words around it as they ran: the record before and after when
        // they are the neighbouring words, else control storage as it is
        // now.  An op 3 needs both: the word before decides JIO, the word
        // after is the instruction a prefix modifies.
        const auto wordBefore = [&](std::size_t k) {
            const CspTraceRecord& x = records[k];
            return (k != 0 && records[k - 1].address == x.address - 1)
                       ? records[k - 1].word
                       : cp.controlStore->word(static_cast<uint16_t>(x.address - 1));
        };
        const uint16_t next = r.secondWord != 0 ? r.secondWord
                              : (i + 1 < records.size() && records[i + 1].address == r.address + 1)
                                  ? records[i + 1].word
                                  : cp.controlStore->word(static_cast<uint16_t>(r.address + 1));
        const bool prefixed = i != 0 && records[i - 1].address == r.address - 1 &&
                              CspInstructionSet::decode(records[i - 1].word, r.word, cp.family->convention,
                                                        wordBefore(i - 1))
                                      .operation == processors::microcode::CspOperation::Prefix;
        const CspInstruction insn =
            CspInstructionSet::decode(r.word, next, cp.family->convention, wordBefore(i), prefixed);
        const std::string name = d->name(r.address);
        const std::string text = CspInstructionSet::disassemble(insn, cp.family->convention);
        if (name.empty()) fmt::print("{}  {}\n", CspTraceFile::format(r), text);
        else fmt::print("{}  {:<28} {}\n", CspTraceFile::format(r), text, name);
    }
}

// `show cpu history [n]` and `show cpu hot [n]`.
void MonitorCli::showMspHistory(const std::vector<std::string>& a)
{
    const std::string what = toLower(a[2]);
    const processors::MainStorageProcessor& msp = m_.msp();
    if (msp.historyCount() == 0) {
        fmt::print("no MSP history: `trace history` keeps it from the next instruction on\n");
        return;
    }
    if (what == "hot") {
        const std::size_t n = countArgument(a, 3, kDefaultHotLines, "address count");
        std::unordered_map<uint16_t, uint64_t> counts;
        const auto all = msp.history(msp.historyCount());
        for (const auto& e : all) ++counts[e.iar];
        std::vector<std::pair<uint16_t, uint64_t>> v(counts.begin(), counts.end());
        std::sort(v.begin(), v.end(), [](const auto& x, const auto& y) {
            return x.second != y.second ? x.second > y.second : x.first < y.first;
        });
        if (v.size() > n) v.resize(n);
        fmt::print("{} hottest IARs of the last {} MSP instructions:\n", n, all.size());
        for (const auto& [iar, count] : v)
            fmt::print("  {:04X}  {:>6}  {:5.1f}%\n", iar, count,
                       100.0 * static_cast<double>(count) / static_cast<double>(all.size()));
        return;
    }
    const std::size_t n = countArgument(a, 3, kDefaultHistoryLines, "instruction count");
    const auto entries = msp.history(n);
    fmt::print("last {} MSP instruction(s), oldest first (count IAR bytes):\n", entries.size());
    for (const auto& e : entries) {
        const processors::Instruction insn = processors::MainStorageProcessor::decodeHistory(e);
        std::string hex;
        for (std::size_t k = 0; k < e.length && k < e.raw.size(); ++k) hex += fmt::format("{:02x}", e.raw[k]);
        fmt::print("{:010} {:04X}  {:<14} {}\n", e.count, e.iar, hex, insn.toString());
    }
}

// `set csp[:c0] symbols <file>|off`.
void MonitorCli::setCspSymbols(const CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() != 4) { fmt::print("set {} symbols <file>|off\n", toLower(a[1])); return; }
    CspDebug& d = cp.core->debug();
    if (equalsIgnoreCase(a[3], "off")) {
        d.clearSymbols();
        cp.core->debugChanged();
        fmt::print("{} symbols cleared\n", cp.space);
        return;
    }
    std::string error;
    if (!d.loadSymbols(a[3], error)) throw MonitorError("symbols: " + error);
    cp.core->debugChanged();
    fmt::print("{} symbols: {} loaded from {}\n", cp.space, d.symbolCount(), a[3]);
}

}  // namespace sim36::monitor
