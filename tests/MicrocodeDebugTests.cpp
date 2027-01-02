// The monitor's debugging commands on the microcode CSP: the `cs` forms of
// dis, dump, poke, findmem, watch, break, save and load, `show csp`
// and `set csp`, the MSP's breakpoints on a microcode machine, and the
// refusals on the native CSP.  The programs are a few words of our own,
// written into a stand-in ROS file: no IBM code is involved.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define SIM36_DUP _dup
#define SIM36_DUP2 _dup2
#define SIM36_CLOSE _close
#define SIM36_FILENO _fileno
#else
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#define SIM36_DUP dup
#define SIM36_DUP2 dup2
#define SIM36_CLOSE close
#define SIM36_FILENO fileno
#endif

#include <fmt/format.h>
#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include "Configuration/EmulatorConfig.h"
#include "Machine/IdleWatch.h"
#include "Machine/Machine.h"
#include "Machine/TwinaxPrinterHost.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/MachineSnapshot.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/PanicDump.h"
#include "Monitor/SimulatorSession.h"
#include "Monitor/Tracer.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "TempPath.h"

using namespace sim36;
using namespace sim36::processors::microcode;
using sim36::monitor::MonitorCli;
using sim36::monitor::MonitorError;

namespace {

namespace fs = std::filesystem;

// Everything the monitor prints while `f` runs.  The monitor prints with
// fmt::print to stdout, so stdout's descriptor is pointed at a file for
// the call.
std::string output(const std::function<void()>& f)
{
    static int serial = 0;
    const fs::path path = fs::temp_directory_path() / ("sim36-csp-debug-out-" + sim36::test::processTag() + "-" + std::to_string(serial++) + ".txt");
    std::fflush(stdout);
    const int saved = SIM36_DUP(SIM36_FILENO(stdout));
    std::FILE* file = std::fopen(path.string().c_str(), "wb");
    REQUIRE(file != nullptr);
    SIM36_DUP2(SIM36_FILENO(file), SIM36_FILENO(stdout));
    std::fclose(file);
    struct Restore {
        int saved;
        ~Restore()
        {
            std::fflush(stdout);
            SIM36_DUP2(saved, SIM36_FILENO(stdout));
            SIM36_CLOSE(saved);
        }
    };
    {
        Restore restore{saved};
        f();
    }
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    fs::remove(path, ec);
    return text;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string refusal(const std::function<void()>& f)
{
    try {
        f();
    } catch (const MonitorError& e) {
        return e.what();
    }
    FAIL("expected a MonitorError");
    return {};
}

// The test programs.  Each word is checked against the decoder, so a test
// says what it runs.
constexpr uint16_t kLiHigh12 = 0xA812;   // LI r0.high,12
constexpr uint16_t kLiLow34 = 0xA034;    // LI r0.low,34
constexpr uint16_t kStore10 = 0xE810;    // ST r0,[10]: control storage word 0010
constexpr uint16_t kStartMsp = 0xBEAB;   // processor load E,B: start the MSP

uint16_t branchTo(uint16_t address) { return static_cast<uint16_t>(address & 0x0FFF); }   // B aaa

CspOperation operationOf(uint16_t word, uint16_t next = 0)
{
    return CspInstructionSet::decode(word, next, CspConvention::P3).operation;
}

// A 5362 with csp_type microcode, its ROS a file of our own words at the
// ROS's load address 0000, the rest the BEA3 fill; powered on, nothing run.
struct MicrocodeMachine {
    fs::path dir;
    configuration::EmulatorConfig cfg;
    std::unique_ptr<machine::Machine> machine;
    std::unique_ptr<MonitorCli> cli;

    explicit MicrocodeMachine(const std::vector<uint16_t>& program,
                              const std::function<void(MicrocodeMachine&)>& setUp = {})
    {
        dir = fs::temp_directory_path() /
              ("sim36-csp-debug-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir);
        const fs::path volume = dir / "volume.img";
        {
            std::ofstream out(volume, std::ios::binary);
            for (int i = 0; i < 64 * 256; i++) out.put('\0');
        }
        const fs::path ros = dir / "ros.bin";
        {
            std::ofstream out(ros, std::ios::binary);
            for (std::size_t i = 0; i < 4096; ++i) {
                const uint16_t w = i < program.size() ? program[i] : ControlStore::kFill;
                out.put(static_cast<char>(w >> 8));
                out.put(static_cast<char>(w & 0xFF));
            }
        }
        cfg.volumePath = volume.string();
        cfg.volumeOverlay = true;
        cfg.volumeReadOnly = true;
        cfg.stationMultiplex = false;
        cfg.model = "5362";
        cfg.cspType = "microcode";
        cfg.firmwarePaths["5362"] = ros.string();
        cfg.firmwarePaths["5362-panel"] = "none";   // the modelled panel, whatever files are around
        if (setUp) setUp(*this);
        machine = std::make_unique<machine::Machine>(cfg);
        machine->reset();
        cli = std::make_unique<MonitorCli>(*machine);
    }
    ~MicrocodeMachine()
    {
        cli.reset();
        machine.reset();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    MicrocodeMachine(const MicrocodeMachine&) = delete;
    MicrocodeMachine& operator=(const MicrocodeMachine&) = delete;

    MicrocodeControlProcessor& csp() { return *dynamic_cast<MicrocodeControlProcessor*>(&machine->controlProcessor()); }
    CspState& state() { return csp().state(); }
    uint16_t word(uint16_t at) { return csp().controlStore().word(at); }
    std::string run(const std::vector<std::string>& a)
    {
        return output([&] { cli->executeTokens(a); });
    }
};

// The straight-line program: two loads, a store into word 0010, a loop.
std::vector<uint16_t> storeProgram() { return {kLiHigh12, kLiLow34, kStore10, branchTo(0x003)}; }

}  // namespace

TEST_CASE("csp debug: the test programs decode as they say")
{
    CHECK(operationOf(kLiHigh12) == CspOperation::LoadImmediate);
    CHECK(operationOf(kLiLow34) == CspOperation::LoadImmediate);
    CHECK(operationOf(kStore10) == CspOperation::DirectStore);
    CHECK(operationOf(kStartMsp) == CspOperation::ProcessorLoad);
    CHECK(operationOf(branchTo(0x003)) == CspOperation::Branch);
    CHECK(operationOf(0x2F80, 0x0040) == CspOperation::BranchExtended);
}

TEST_CASE("csp debug: break cs stops before the instruction, and step goes on past it")
{
    MicrocodeMachine mm(storeProgram());
    CHECK(contains(mm.run({"break", "cs", "0002", "the", "store"}), "breakpoint set at cs 0002 (the store)"));

    const std::string first = mm.run({"step", "10"});
    CAPTURE(first);
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().stopAddress == 0x0002);
    CHECK(mm.state().instructions == 2);
    CHECK(mm.word(0x0010) == ControlStore::kFill);   // the store has not run
    CHECK(contains(first, "stopped: breakpoint at cs 0002 (the store)"));
    CHECK(contains(first, "stepped 2 CSP instructions"));

    // The first instruction after the stop does not stop again.
    const std::string second = mm.run({"step", "1"});
    CAPTURE(second);
    CHECK(mm.state().stop == CspStop::None);
    CHECK(mm.state().instructions == 3);
    CHECK(mm.word(0x0010) == 0x1234);
    CHECK(contains(second, "stepped 1 CSP instructions"));

    // The stop cost the CSP nothing: no second clock tick, the same state as
    // a run with no breakpoint.
    MicrocodeMachine plain(storeProgram());
    plain.run({"step", "3"});
    CHECK(plain.state().instructions == mm.state().instructions);
    CHECK(plain.state().clockTime == mm.state().clockTime);
    CHECK(plain.state().lsr == mm.state().lsr);
}

TEST_CASE("csp debug: a breakpoint in a loop stops again on the next pass")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"break", "cs", "3"});
    mm.run({"step", "100"});
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().instructions == 3);
    mm.run({"step", "100"});
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().stopAddress == 0x0003);
    CHECK(mm.state().instructions == 4);

    // A stop that is not a breakpoint's is not passed: BEA3 stays stopped.
    mm.run({"break", "clear"});
    mm.csp().controlStore().load(0x0003, {CspInstructionSet::kProcessorCheckHalt});
    mm.run({"step", "5"});
    CHECK(mm.state().stop == CspStop::ProcessorCheckHalt);
    const uint64_t at = mm.state().instructions;
    mm.run({"step", "5"});
    CHECK(mm.state().stop == CspStop::ProcessorCheckHalt);
    CHECK(mm.state().instructions == at);
}

TEST_CASE("csp debug: break list, break clear cs and break clear cover both kinds")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"break", "cs", "0002"});
    mm.run({"break", "cs", "0003", "loop"});
    mm.run({"break", "0100"});
    const std::string list = mm.run({"break", "list"});
    CAPTURE(list);
    CHECK(contains(list, "3 breakpoints:"));
    CHECK(contains(list, "  0100\n"));
    CHECK(contains(list, "  cs 0002\n"));
    CHECK(contains(list, "  cs 0003  loop\n"));

    CHECK(contains(mm.run({"break", "clear", "cs", "2"}), "cleared breakpoint at cs 0002"));
    CHECK(contains(mm.run({"break", "clear", "cs", "2"}), "no breakpoint at cs 0002"));
    CHECK(mm.csp().core().breakpoints().size() == 1);
    CHECK(contains(mm.run({"break", "clear"}), "all breakpoints cleared"));
    CHECK(mm.csp().core().breakpoints().empty());
    CHECK(mm.machine->msp().breakpoints().empty());
    CHECK(contains(mm.run({"break", "list"}), "no breakpoints"));

    mm.run({"break", "cs", "0002"});
    mm.run({"break", "0100"});
    CHECK(contains(mm.run({"break", "clear", "cs"}), "all control storage breakpoints cleared"));
    CHECK(mm.csp().core().breakpoints().empty());
    CHECK(mm.machine->msp().breakpoints().size() == 1);
}

TEST_CASE("csp debug: watch cs reports each store and runs on, as watch does")
{
    MicrocodeMachine mm(storeProgram());
    CHECK(contains(mm.run({"watch", "cs", "0010"}), "watching cs 0010..0010 (1 control storage watchpoints)"));
    const std::string first = mm.run({"step", "3"});
    CAPTURE(first);
    CHECK(mm.state().stop == CspStop::None);      // reported, not stopped
    CHECK(mm.state().instructions == 3);
    CHECK(mm.word(0x0010) == 0x1234);
    CHECK(contains(first, "watch cs 0010 <- 1234 (was BEA3)  at cs 0002, level 0"));
    CHECK(contains(first, "stepped 3 CSP instructions"));

    // The operator's own write is reported too, as `poke` is to `watch`.
    const std::string poked = mm.run({"poke", "cs", "0010", "abcd"});
    CAPTURE(poked);
    CHECK(contains(poked, "watch cs 0010 <- ABCD (was 1234)"));
    CHECK(contains(poked, "poked 1 words at cs 0010"));
    CHECK(mm.word(0x0010) == 0xABCD);

    const std::string list = mm.run({"watch", "list"});
    CAPTURE(list);
    CHECK(contains(list, "1 watchpoints:"));
    CHECK(contains(list, "  cs 0010..0010"));
    CHECK(contains(mm.run({"watch", "OFF"}), "watchpoints cleared"));
    CHECK(mm.csp().controlStore().watches().empty());
    mm.run({"poke", "cs", "0010", "1111"});
    CHECK(!mm.csp().core().onWatchStore);
    CHECK(contains(mm.run({"watch", "list"}), "no watchpoints"));
}

TEST_CASE("csp debug: dis cs shows words and instructions from the running level's MAR")
{
    std::vector<uint16_t> program = storeProgram();
    program.resize(0x20, ControlStore::kFill);
    program.push_back(0x2F80);   // BX 0040, two words
    program.push_back(0x0040);
    MicrocodeMachine mm(program);

    const std::string all = mm.run({"dis", "cs", "0", "4"});
    CAPTURE(all);
    for (uint16_t at = 0; at < 4; ++at) {
        const CspInstruction in = CspInstructionSet::decode(mm.word(at), mm.word(at + 1), CspConvention::P3);
        CHECK(contains(all, fmt::format("{:04x}  {:<14} {}\n", at, fmt::format("{:04x}", mm.word(at)),
                                        CspInstructionSet::disassemble(in, CspConvention::P3))));
    }
    const std::string two = mm.run({"dis", "cs", "20", "2"});
    CAPTURE(two);
    CHECK(contains(two, "0020  2f80 0040      BX 0040\n"));
    CHECK(contains(two, "0022  bea3"));

    mm.run({"step", "2"});
    const std::string here = mm.run({"dis", "cs"});
    CHECK(here.rfind("0002  e810", 0) == 0);
}

TEST_CASE("csp debug: dump cs shows eight words a line, and refuses beyond installed control storage")
{
    MicrocodeMachine mm(storeProgram());
    const std::string text = mm.run({"dump", "cs", "0", "a"});
    CAPTURE(text);
    CHECK(text == "0000  a812 a034 e810 0003 bea3 bea3 bea3 bea3\n0008  bea3 bea3\n");
    const std::string m = refusal([&] { mm.cli->executeTokens({"dump", "cs", "FFFF", "2"}); });
    CHECK(m == "control storage access FFFF+2 outside 10000 words of installed control storage");
}

TEST_CASE("csp debug: poke cs and findmem cs work in 16-bit words")
{
    MicrocodeMachine mm(storeProgram());
    CHECK(contains(mm.run({"poke", "cs", "100", "1234", "abcd5678"}), "poked 3 words at cs 0100"));
    CHECK(mm.word(0x100) == 0x1234);
    CHECK(mm.word(0x101) == 0xABCD);
    CHECK(mm.word(0x102) == 0x5678);
    CHECK(contains(mm.run({"poke", "cs", "100", "123"}), "hex words need four digits each"));
    CHECK(mm.word(0x100) == 0x1234);
    CHECK(refusal([&] { mm.cli->executeTokens({"poke", "cs", "100", "12g4"}); }) ==
          "word '12g4' is not a hexadecimal number from 0000 to FFFF");
    CHECK(contains(refusal([&] { mm.cli->executeTokens({"poke", "cs", "ffff", "1234", "5678"}); }),
                   "outside 10000 words of installed control storage"));

    const std::string found = mm.run({"findmem", "cs", "a034e810"});
    CAPTURE(found);
    CHECK(contains(found, "findmem cs 0001\n"));
    CHECK(contains(found, "findmem: 1 matches for 2 words"));
    CHECK(contains(mm.run({"findmem", "cs", "abcd"}), "findmem cs 0101\n"));
}

TEST_CASE("csp debug: save cs and load cs move big-endian words")
{
    MicrocodeMachine mm(storeProgram());
    const fs::path saved = mm.dir / "cs.bin";
    CHECK(contains(mm.run({"save", "cs", saved.string()}), "wrote 65536 words of installed control storage"));
    REQUIRE(fs::file_size(saved) == 0x10000 * 2);
    {
        std::ifstream in(saved, std::ios::binary);
        std::vector<char> head(4);
        in.read(head.data(), 4);
        CHECK(static_cast<uint8_t>(head[0]) == 0xA8);
        CHECK(static_cast<uint8_t>(head[1]) == 0x12);
        CHECK(static_cast<uint8_t>(head[2]) == 0xA0);
        CHECK(static_cast<uint8_t>(head[3]) == 0x34);
    }

    const fs::path words = mm.dir / "words.bin";
    {
        std::ofstream out(words, std::ios::binary);
        out.write("\x12\x34\xab\xcd", 4);
    }
    const uint16_t mar = mm.csp().core().registers().marValue();
    CHECK(contains(mm.run({"load", "cs", words.string(), "200"}), "loaded 2 words at cs 0200"));
    CHECK(mm.word(0x200) == 0x1234);
    CHECK(mm.word(0x201) == 0xABCD);
    CHECK(mm.csp().core().registers().marValue() == mar);   // sets nothing else

    const fs::path odd = mm.dir / "odd.bin";
    {
        std::ofstream out(odd, std::ios::binary);
        out.write("\x12\x34\x56", 3);
    }
    CHECK(contains(refusal([&] { mm.cli->executeTokens({"load", "cs", odd.string(), "200"}); }),
                   "holds 3 bytes, not whole 16-bit words"));
    CHECK(contains(refusal([&] { mm.cli->executeTokens({"load", "cs", words.string(), "ffff"}); }),
                   "outside 10000 words of installed control storage"));
}

TEST_CASE("csp debug: show csp shows the levels, registers, requests and error bytes")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"step", "2"});
    const std::string text = mm.run({"show", "csp"});
    CAPTURE(text);
    CHECK(contains(text, "csp type microcode, machine model 5362\n"));
    CHECK(contains(text, "CSP: 2 instructions, level 0"));
    CHECK(contains(text, "level 0  MAR 0002  MAB 0000  WR 1234"));
    CHECK(contains(text, "PCR flag="));
    CHECK(contains(text, "MAR/MAB  0 0002/0000"));
    CHECK(contains(text, "  M "));
    CHECK(contains(text, "LSR 00: 1234"));
    CHECK(contains(text, "LSR 38:"));
    CHECK(contains(text, "requests none"));
    CHECK(contains(text, "PEB 00  CEB 00"));
    CHECK(contains(text, "BAR 0"));
}

TEST_CASE("csp debug: show atr all lists every ATR group by system address and the PACT registers")
{
    MicrocodeMachine mm(storeProgram());
    auto& st = mm.machine->state;
    st.atr[0x28] = 0x0012;   // system address A8: I/O ATR 40, page 8 of group A0
    st.atr[0x48] = 0x0034;   // C8: task group 0, page 8
    st.atr[0x7F] = 0x0056;   // FF: I/O ATR 31
    st.msp.pactCsp = 0x80;
    st.msp.pactXr1 = 0x01;
    const std::string all = mm.run({"show", "atr", "all"});
    CAPTURE(all);
    CHECK(contains(all, "80 task 1:"));
    CHECK(contains(all, "A0 PACT  : dir 00 xr1 01 xr2 00 iar 00 reg 00 atr 00 csp 80\n"));
    CHECK(contains(all, "A8 I/O 1 : 0012 "));
    CHECK(contains(all, "C8 task 0: 0034 "));
    CHECK(contains(all, "F8 I/O 0 : 0000 0000 0000 0000 0000 0000 0000 0056\n"));
    // Without `all` it stays the task's 32, task group 0.
    const std::string task = mm.run({"show", "atr"});
    CHECK(contains(task, "ATR  8: 0034 "));
    CHECK(!contains(task, "PACT"));
    CHECK(contains(mm.run({"show", "atr", "io"}), "usage: show atr [all]"));
}

TEST_CASE("csp debug: set csp sets an LSR, the running level's MAR and the BAR")
{
    MicrocodeMachine mm(storeProgram());
    CHECK(contains(mm.run({"set", "csp", "lsr05", "beef"}), "csp lsr05 = BEEF"));
    CHECK(mm.state().lsr[5] == 0xBEEF);
    CHECK(contains(mm.run({"set", "csp", "LSR3F", "1"}), "csp LSR3F = 0001"));
    CHECK(mm.state().lsr[0x3F] == 0x0001);
    mm.run({"set", "csp", "mar", "3"});
    CHECK(mm.csp().core().registers().marValue() == 0x0003);
    mm.run({"step", "1"});
    CHECK(mm.word(0x0010) == ControlStore::kFill);   // ran B 003, not the program's start
    CHECK(mm.csp().core().registers().marValue() == 0x0003);
    mm.run({"set", "csp", "bar", "1"});
    CHECK(mm.state().bankAddress);
    CHECK(contains(mm.run({"set", "csp", "lsr40", "1"}), "unknown CSP register"));
    CHECK(contains(mm.run({"set", "csp", "iar", "1"}), "unknown CSP register"));
    CHECK(refusal([&] { mm.cli->executeTokens({"set", "csp", "bar", "2"}); }) ==
          "bar value '2' is not a hexadecimal number from 0 to 1");
}

TEST_CASE("csp debug: an MSP breakpoint on the microcode CSP stops the run loop, and step goes on past it")
{
    // Start the MSP, then loop.  The MSP runs from its IAR, 0000.
    MicrocodeMachine mm({kStartMsp, branchTo(0x001)});
    mm.run({"break", "0000"});
    const std::string first = mm.run({"step", "1000"});
    CAPTURE(first);
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(contains(first, "stopped: MSP breakpoint at 0000"));
    CHECK(mm.state().instructions < 10);
    CHECK(mm.machine->msp().stoppedAtBreakpoint());
    const long long mspBefore = mm.machine->msp().instructionsExecuted();

    // Resumed, the MSP runs its instruction there before anything else; it
    // does not stop at the breakpoint again.
    const std::string second = mm.run({"step", "100"});
    CAPTURE(second);
    CHECK_FALSE(mm.machine->msp().stoppedAtBreakpoint());
    CHECK(mm.state().stop == CspStop::None);
    CHECK(contains(second, "stepped 100 CSP instructions"));
    CHECK(mm.machine->msp().instructionsExecuted() >= mspBefore);
    CHECK(mm.machine->msp().stopReason().find("breakpoint") == std::string::npos);
}

// Where two records first differ, or -1: a short answer for a failed check.
long long firstDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return static_cast<long long>(i);
    return a.size() == b.size() ? -1 : static_cast<long long>(n);
}

// The MSP's own loop at main storage 0000: BC 87,0000, a branch to itself.
void mspLoop(MicrocodeMachine& mm) { mm.run({"poke", "0000", "C0870000"}); }

TEST_CASE("csp debug: step counts CSP instructions only, and steps add up while the MSP runs")
{
    // Start the MSP, then loop; the MSP loops on its own.
    MicrocodeMachine whole({kStartMsp, branchTo(0x001)});
    mspLoop(whole);
    const std::string once = whole.run({"step", "30"});
    CAPTURE(once);
    CHECK(contains(once, "stepped 30 CSP instructions"));
    CHECK(whole.state().instructions == 30);
    // The start, then quanta of four CSP instructions, each followed by one
    // MSP instruction: the MSP has run after instructions 5, 9, ... 29.
    CHECK(whole.machine->msp().instructionsExecuted() == 7);

    // The same 30 one at a time, and in uneven parts: the MSP has run exactly
    // as often, and the CSP is where the single run left it.
    for (const std::vector<int>& parts : {std::vector<int>(30, 1), std::vector<int>{4, 1, 7, 3, 15}}) {
        MicrocodeMachine split({kStartMsp, branchTo(0x001)});
        mspLoop(split);
        for (int n : parts) {
            const std::string out = split.run({"step", std::to_string(n)});
            CHECK(contains(out, "stepped " + std::to_string(n) + " CSP instructions"));
        }
        CHECK(split.state().instructions == 30);
        CHECK(split.machine->msp().instructionsExecuted() == whole.machine->msp().instructionsExecuted());
        CHECK(split.state().clockTime == whole.state().clockTime);
        CHECK(split.state().lsr == whole.state().lsr);
    }

    // The MSP instruction that follows the last quantum comes first in the
    // next step, not at the end of this one.
    whole.run({"step", "3"});   // instructions 31-33 finish the quantum
    CHECK(whole.machine->msp().instructionsExecuted() == 7);
    whole.run({"step", "1"});
    CHECK(whole.machine->msp().instructionsExecuted() == 8);
}

TEST_CASE("csp debug: step does not split a prefix from its instruction, and counts both")
{
    // A main storage prefix on LI, then a branch back: three instructions a
    // pass, of which the prefixed pair is one step.
    constexpr uint16_t kPrefixMain = 0x3000;   // prefix: main storage, no base, displacement 00
    REQUIRE(CspInstructionSet::decode(kPrefixMain, kLiHigh12, CspConvention::P3).operation == CspOperation::Prefix);
    REQUIRE(CspInstructionSet::decode(kLiHigh12, 0, CspConvention::P3, kPrefixMain, true).defined);
    MicrocodeMachine mm({kPrefixMain, kLiHigh12, branchTo(0x000)});
    const std::string three = mm.run({"step", "3"});
    CAPTURE(three);
    CHECK(contains(three, "stepped 3 CSP instructions"));
    CHECK(mm.state().instructions == 3);
    // Stopping inside the pair is not possible: one step runs both.
    const std::string one = mm.run({"step", "1"});
    CAPTURE(one);
    CHECK(contains(one, "stepped 2 CSP instructions"));
    CHECK(mm.state().instructions == 5);
}

TEST_CASE("csp debug: a run stopped at an MSP breakpoint and resumed ends where an uninterrupted run does")
{
    MicrocodeMachine plain({kStartMsp, branchTo(0x001)});
    mspLoop(plain);
    plain.run({"step", "41"});

    MicrocodeMachine mm({kStartMsp, branchTo(0x001)});
    mspLoop(mm);
    mm.run({"break", "0000"});
    mm.run({"step", "41"});
    REQUIRE(mm.state().stop == CspStop::Breakpoint);
    mm.run({"break", "clear"});
    const uint64_t first = mm.state().instructions;
    mm.run({"step", std::to_string(41 - first)});
    CHECK(mm.state().instructions == plain.state().instructions);
    CHECK(mm.machine->msp().instructionsExecuted() == plain.machine->msp().instructionsExecuted());
    CHECK(mm.state().clockTime == plain.state().clockTime);
}

TEST_CASE("snapshot: a running microcode CSP machine is saved and restored, and runs on as if never stopped")
{
    using sim36::monitor::MachineSnapshot;
    // The CSP starts the MSP and loops; the MSP loops on its own.  The
    // channel carries the standard cards: both data storage attachments'
    // worth of drives, the diskette, the coupler with its controller.
    MicrocodeMachine first({kStartMsp, branchTo(0x001)});
    mspLoop(first);
    first.run({"poke", "cs", "0200", "BEEF"});
    first.run({"step", "1001"});
    const fs::path checkpoint = first.dir / "machine.s36";
    MachineSnapshot::save(checkpoint.string(), first.cfg, first.machine.get(), 0);

    // The index names the sections without a machine.
    const MachineSnapshot::Index index = MachineSnapshot::readIndex(checkpoint.string());
    CHECK(index.version == MachineSnapshot::kVersion);
    std::vector<std::string> names;
    for (const auto& section : index.sections) names.push_back(section.name);
    CHECK(names == std::vector<std::string>{"definition", "machine", "disk0", "diskette0", "tape0", "runtime.microcode"});
    const std::vector<uint8_t> record = MachineSnapshot::readSection(checkpoint.string(), "runtime.microcode");
    CHECK(static_cast<long long>(record.size()) == index.sections.back().length);
    CHECK(firstDifference(record, first.csp().saveCheckpoint()) == -1);

    MachineSnapshot::Loaded loaded = MachineSnapshot::load(checkpoint.string());
    REQUIRE(loaded.runtime != nullptr);
    CHECK(loaded.runtime->microcode);
    MicrocodeMachine second({kLiHigh12, branchTo(0x000)});   // a different program: the record replaces it
    std::string failure;
    REQUIRE_MESSAGE(second.machine->restoreCheckpoint(*loaded.runtime, failure), failure);
    std::error_code ec;
    fs::remove_all(loaded.mediaDirectory, ec);
    CHECK(second.word(0x0200) == 0xBEEF);
    // The panel is lit before the machine runs.
    CHECK(second.machine->state.displayedSrc() == second.csp().core().registers().src());
    CHECK(second.state().instructions == first.state().instructions);
    CHECK(second.machine->msp().instructionsExecuted() == first.machine->msp().instructionsExecuted());
    CHECK(firstDifference(second.csp().saveCheckpoint(), first.csp().saveCheckpoint()) == -1);

    // Both run on alike.
    first.run({"step", "777"});
    second.run({"step", "777"});
    CHECK(second.state().instructions == first.state().instructions);
    CHECK(second.state().clockTime == first.state().clockTime);
    CHECK(second.state().lsr == first.state().lsr);
    CHECK(second.machine->msp().instructionsExecuted() == first.machine->msp().instructionsExecuted());
    CHECK(second.machine->state.msp.iar == first.machine->state.msp.iar);
    CHECK(firstDifference(second.csp().saveCheckpoint(), first.csp().saveCheckpoint()) == -1);
}

TEST_CASE("snapshot: a microcode CSP machine at a point it cannot be written down at is refused, nothing written")
{
    using sim36::monitor::MachineSnapshot;
    MicrocodeMachine mm({kStartMsp, branchTo(0x001)});
    mspLoop(mm);
    mm.run({"break", "0000"});
    mm.run({"step", "100"});
    REQUIRE(mm.machine->msp().stoppedAtBreakpoint());
    const fs::path checkpoint = mm.dir / "machine.s36";
    std::string message;
    try {
        MachineSnapshot::save(checkpoint.string(), mm.cfg, mm.machine.get(), 0);
    } catch (const std::runtime_error& e) {
        message = e.what();
    }
    CHECK(contains(message, "the MSP is stopped at a breakpoint; step past it and save again"));
    CHECK_FALSE(fs::exists(checkpoint));
}

TEST_CASE("snapshot: a microcode CSP machine's twinax printer goes on with its job")
{
    using sim36::monitor::MachineSnapshot;
    using sim36::machine::TwinaxPrinterHost;
    using sim36::processors::microcode::TwinaxPrinterStation;
    const auto withPrinters = [](MicrocodeMachine& mm) {
        mm.cfg.twx1[1].port = 1;   // given to a cable; nothing listens here
        for (const int port : {0, 1}) {
            configuration::StationConfig s;
            s.port = port;
            s.address = 1;
            s.role = "printer";
            s.deviceCode = "PB";
            s.printerOutput = "txtout";
            s.printerOutputPath = (mm.dir / "spool").string();
            mm.cfg.stations.push_back(s);
        }
    };
    MicrocodeMachine first({kLiHigh12, branchTo(0x000)}, withPrinters);
    // The printer on the TWX1 bus is not one of ours.
    CHECK(first.csp().twinaxCabling().at(1, 1) == nullptr);
    CHECK(first.machine->twinaxPrinter(*first.machine->findPrinter("1.1")) == nullptr);
    const auto stationOf = [](MicrocodeMachine& mm) {
        return dynamic_cast<TwinaxPrinterStation*>(mm.csp().twinaxCabling().at(0, 1));
    };
    TwinaxPrinterStation* station = stationOf(first);
    REQUIRE(station != nullptr);
    CHECK(station->present());
    const std::string stations = first.run({"show", "stations"});
    CAPTURE(stations);
    CHECK(contains(stations, "twinax printer station 1: on id 20 ready no mode"));

    station->receive({0x13, 0x00});
    station->receive({TwinaxPrinterStation::kWriteData});
    station->receive({0x01, 0xC1, 0xC2, 0x15});
    const std::string checkpoint = (first.dir / "machine.s36").string();
    MachineSnapshot::save(checkpoint, first.cfg, first.machine.get(), 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(checkpoint);
    REQUIRE(loaded.runtime != nullptr);
    MicrocodeMachine second({kLiHigh12, branchTo(0x000)}, withPrinters);
    std::string failure;
    REQUIRE_MESSAGE(second.machine->restoreCheckpoint(*loaded.runtime, failure), failure);
    std::error_code ec;
    fs::remove_all(loaded.mediaDirectory, ec);
    station = stationOf(second);
    CHECK(station->modeSet());
    CHECK(station->bytesPrinted() == 3);
    station->receive({TwinaxPrinterStation::kWriteData});
    station->receive({0x01, 0xC3, 0x15});
    station->receive({0x12});   // Clear ends the job
    std::ifstream in(second.dir / "spool" / "job-000001.txt", std::ios::binary);
    const std::string printed{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(printed.substr(0, 5) == "AB\nC\n");

    // A record from before the printers were stations ends without them.
    std::vector<uint8_t> old = first.csp().saveCheckpoint();
    const std::string tag = "twinax printers";
    const auto part = std::search(old.begin(), old.end(), tag.begin(), tag.end());
    REQUIRE(part != old.end());
    old.erase(part - 8, old.end());   // the tag's length goes before it
    MicrocodeMachine third({kLiHigh12, branchTo(0x000)}, withPrinters);
    third.csp().restoreCheckpoint(old);
    CHECK(stationOf(third)->present());
    CHECK_FALSE(stationOf(third)->modeSet());
}

TEST_CASE("snapshot: print data that waits for a TN5250 printer client is kept")
{
    using sim36::monitor::MachineSnapshot;
    using sim36::processors::microcode::TwinaxPrinterStation;
    const auto withPrinters = [](MicrocodeMachine& mm) {
        for (const int port : {0, 4}) {
            configuration::StationConfig s;
            s.port = port;
            s.address = 1;
            s.role = "printer";
            s.deviceCode = "PB";
            s.printerOutput = "tn5250";
            s.listenPort = 0;
            mm.cfg.stations.push_back(s);
        }
    };
    const auto stationOf = [](MicrocodeMachine& mm) {
        return dynamic_cast<TwinaxPrinterStation*>(mm.csp().twinaxCabling().at(0, 1));
    };
    MicrocodeMachine first({kLiHigh12, branchTo(0x000)}, withPrinters);
    // The controller never looks at port 4: that printer is not on the cable.
    CHECK(first.csp().twinaxCabling().at(4, 1) == nullptr);
    CHECK(contains(first.run({"show", "stations"}), "(not plugged in)"));

    TwinaxPrinterStation* station = stationOf(first);
    REQUIRE(station != nullptr);
    station->receive({0x13, 0x00});
    station->receive({TwinaxPrinterStation::kWriteData});
    station->receive({0x01, 0xC1, 0xC2, 0x15});
    CHECK(contains(station->statusText(), "1 blocks waiting"));
    const std::string checkpoint = (first.dir / "machine.s36").string();
    MachineSnapshot::save(checkpoint, first.cfg, first.machine.get(), 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(checkpoint);
    REQUIRE(loaded.runtime != nullptr);
    MicrocodeMachine second({kLiHigh12, branchTo(0x000)}, withPrinters);
    std::string failure;
    REQUIRE_MESSAGE(second.machine->restoreCheckpoint(*loaded.runtime, failure), failure);
    std::error_code ec;
    fs::remove_all(loaded.mediaDirectory, ec);
    CHECK(contains(stationOf(second)->statusText(), "0 blocks printed, 0 bytes, 1 blocks waiting"));
}

TEST_CASE("snapshot: whether a printer's job has printed anything is kept")
{
    using sim36::monitor::MachineSnapshot;
    const auto withPrinters = [](MicrocodeMachine& mm) {
        for (const int address : {1, 2}) {
            configuration::StationConfig s;
            s.address = address;
            s.role = "printer";
            s.deviceCode = "PB";
            s.printerOutput = "file";
            s.printerOutputPath = (mm.dir / ("out" + std::to_string(address))).string();
            mm.cfg.stations.push_back(s);
        }
    };
    MicrocodeMachine first({kLiHigh12, branchTo(0x000)}, withPrinters);
    const std::vector<uint8_t> line = {0xC1, 0x15};
    REQUIRE(first.machine->findPrinter("0.1")->outputData(line.data(), 0, 2));
    const std::string checkpoint = (first.dir / "machine.s36").string();
    MachineSnapshot::save(checkpoint, first.cfg, first.machine.get(), 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(checkpoint);
    REQUIRE(loaded.runtime != nullptr);
    MicrocodeMachine second({kLiHigh12, branchTo(0x000)}, withPrinters);
    std::string failure;
    REQUIRE_MESSAGE(second.machine->restoreCheckpoint(*loaded.runtime, failure), failure);
    std::error_code ec;
    fs::remove_all(loaded.mediaDirectory, ec);
    CHECK(second.machine->findPrinter("0.1")->backend().jobHasOutput());
    CHECK_FALSE(second.machine->findPrinter("0.2")->backend().jobHasOutput());
}

#ifndef _WIN32
TEST_CASE("twinax printer: a full disk stops a file output, and it goes on with what is missing")
{
    using sim36::processors::microcode::TwinaxPrinterStation;
    // The host's own limit on a file's size fails the write part way, as a
    // full disk does.  The file starts large, so that no other file this
    // process writes meets the limit.
    constexpr rlim_t kStart = rlim_t{1} << 30;
    MicrocodeMachine mm({kLiHigh12, branchTo(0x000)}, [](MicrocodeMachine& m) {
        configuration::StationConfig s;
        s.address = 1;
        s.role = "printer";
        s.deviceCode = "PB";
        s.printerOutput = "file";
        s.printerOutputPath = (m.dir / "out.scs").string();
        m.cfg.stations.push_back(s);
    });
    const fs::path path = mm.dir / "out.scs";
    std::ofstream(path, std::ios::binary).put('\0');
    fs::resize_file(path, kStart);
    struct Limit {
        rlimit old{};
        void (*handler)(int) = std::signal(SIGXFSZ, SIG_IGN);
        Limit() { REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0); }
        ~Limit()
        {
            clear();
            std::signal(SIGXFSZ, handler);
        }
        void set(rlim_t bytes) const
        {
            rlimit r = old;
            r.rlim_cur = bytes;
            REQUIRE(setrlimit(RLIMIT_FSIZE, &r) == 0);
        }
        void clear() const { setrlimit(RLIMIT_FSIZE, &old); }
    } limit;
    auto* station = dynamic_cast<TwinaxPrinterStation*>(mm.csp().twinaxCabling().at(0, 1));
    REQUIRE(station != nullptr);
    const auto block = [&](uint8_t c) {
        std::vector<uint8_t> frames(257, c);
        frames[0] = 0x01;
        station->receive({TwinaxPrinterStation::kWriteData});
        station->receive(frames);
        station->receive({0x10});
    };
    uint64_t now = 0;
    const auto seconds = [&](int n) {
        for (int i = 0; i < n; i++) station->lineTime(now += TwinaxPrinterStation::kRetryPeriod);
    };
    const auto written = [&] {
        std::ifstream in(path, std::ios::binary);
        in.seekg(static_cast<std::streamoff>(kStart));
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const std::string a(256, '\xC1'), b(256, '\xC2'), c(256, '\xC3');
    station->receive({0x13, 0x00});

    limit.set(kStart + 300);
    const std::string said = output([&] {
        block(0xC1);
        block(0xC2);
        seconds(3);
    });
    CAPTURE(said);
    CHECK(contains(said, "cannot write"));
    CHECK(std::count(said.begin(), said.end(), '\n') == 1);
    CHECK(written() == a + b.substr(0, 44));
    CHECK((station->pollStatus() & TwinaxPrinterStation::kStatusNotAvailable) != 0);
    std::string stations = mm.run({"show", "stations"});
    CAPTURE(stations);
    CHECK(contains(stations, "id 20 not ready"));
    CHECK(contains(stations, "cannot write"));

    limit.clear();
    seconds(1);
    CHECK(written() == a + b);
    CHECK((station->pollStatus() & TwinaxPrinterStation::kStatusNotAvailable) == 0);
    stations = mm.run({"show", "stations"});
    CHECK(contains(stations, "id 20 ready"));
    CHECK_FALSE(contains(stations, "cannot write"));

    // Clear drops the rest of a block: the same data after it is new.
    limit.set(kStart + 600);
    CHECK(contains(output([&] { block(0xC3); }), "cannot write"));
    station->receive({0x12});
    limit.clear();
    block(0xC3);
    CHECK(written() == a + b + c.substr(0, 88) + c);
}
#endif

TEST_CASE("snapshot: a restore keeps the fixed disk stores where the drives look for them")
{
    // The drives were built with pointers to their stores, so a restore may
    // change what the stores hold but not where they are.
    MicrocodeMachine mm({kStartMsp, branchTo(0x001)});
    std::vector<const sim36::processors::microcode::FixedDiskStore*> before;
    for (const auto& drive : mm.csp().fixedDiskStores()) before.push_back(&drive.second);
    REQUIRE_FALSE(before.empty());
    mm.csp().restoreCheckpoint(mm.csp().saveCheckpoint());
    std::vector<const sim36::processors::microcode::FixedDiskStore*> after;
    for (const auto& drive : mm.csp().fixedDiskStores()) after.push_back(&drive.second);
    CHECK(after == before);
}

TEST_CASE("snapshot: a record for another machine is refused and the reader names the part")
{
    MicrocodeMachine mm({kStartMsp, branchTo(0x001)});
    std::vector<uint8_t> record = mm.csp().saveCheckpoint();
    record.resize(record.size() / 2);
    std::string message;
    try {
        mm.csp().restoreCheckpoint(record);
    } catch (const std::runtime_error& e) {
        message = e.what();
    }
    CHECK(contains(message, "microcode CSP checkpoint:"));
}

TEST_CASE("csp debug: start leaves the MSP to the microcode and passes a breakpoint stop")
{
    // A loop that never starts the MSP.
    MicrocodeMachine mm({kLiHigh12, branchTo(0x001)});
    mm.run({"break", "cs", "1"});
    auto runToStop = [&] {
        mm.run({"start"});
        for (int i = 0; i < 2000 && mm.cli->executionActive(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE_FALSE(mm.cli->executionActive());
    };
    runToStop();
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().instructions == 1);
    CHECK(mm.machine->msp().stopped());   // `start` did not start it

    runToStop();   // one pass of the loop, then the breakpoint again
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().instructions == 2);
    CHECK(mm.machine->msp().stopped());

    mm.run({"break", "clear"});
    mm.run({"start"});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    mm.run({"stop"});
    CHECK(mm.state().stop == CspStop::None);
    CHECK(mm.state().instructions > 2);
    CHECK(mm.machine->msp().stopped());
}

TEST_CASE("load main says how much of a file fit below the end of main storage")
{
    MicrocodeMachine mm({branchTo(0x000)});
    const fs::path file = mm.dir / "sixteen.bin";
    {
        std::ofstream out(file, std::ios::binary);
        for (int i = 0; i < 16; i++) out.put(static_cast<char>(0xA0 + i));
    }
    const int end = mm.machine->state.backingBytes();
    const std::string whole = mm.run({"load", "main", file.string(), "100"});
    CHECK(contains(whole, "loaded 16 bytes at 0100"));
    const std::string cut = mm.run({"load", "main", file.string(), fmt::format("{:x}", end - 4)});
    CAPTURE(cut);
    CHECK(contains(cut, fmt::format("loaded 4 of 16 bytes at {:04X}; the last 12 did not fit below the end of main "
                                    "storage at {:06X}",
                                    end - 4, end)));
    CHECK(mm.machine->state.readByte(end - 1) == 0xA3);
}

TEST_CASE("csp debug: the native CSP refuses every cs form and set csp")
{
    const fs::path dir = fs::temp_directory_path() / ("sim36-csp-debug-native-" + sim36::test::processTag());
    fs::create_directories(dir);
    const fs::path volume = dir / "volume.img";
    {
        std::ofstream out(volume, std::ios::binary);
        for (int i = 0; i < 64 * 256; i++) out.put('\0');
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = volume.string();
    cfg.volumeOverlay = true;
    cfg.volumeReadOnly = true;
    cfg.stationMultiplex = false;
    {
        machine::Machine m(cfg);
        MonitorCli cli(m);
        const std::string expected = "control storage belongs to the microcode CSP; this machine's CSP is advanced36";
        const std::vector<std::vector<std::string>> forms = {
            {"dis", "cs"},
            {"dump", "cs", "0"},
            {"poke", "cs", "0", "0000"},
            {"findmem", "cs", "0000"},
            {"watch", "cs", "0"},
            {"break", "cs", "0"},
            {"break", "clear", "cs", "0"},
            {"save", "cs", (dir / "out.bin").string()},
            {"load", "cs", volume.string(), "0"},
        };
        for (const auto& form : forms) {
            CAPTURE(form[0]);
            CHECK(refusal([&] { cli.executeTokens(form); }) == expected);
        }
        CHECK_FALSE(fs::exists(dir / "out.bin"));
        CHECK(refusal([&] { cli.executeTokens({"set", "csp", "lsr00", "0"}); }) ==
              "the CSP registers belong to the microcode CSP; this machine's CSP is advanced36");
        // The forms without `cs` keep their meaning.
        CHECK(contains(output([&] { cli.executeTokens({"break", "list"}); }), "no breakpoints"));
        CHECK(contains(output([&] { cli.executeTokens({"watch", "list"}); }), "no watchpoints"));
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("csp debug: set csp before IPL asks for a constructed machine")
{
    monitor::SimulatorSession session;
    CHECK(refusal([&] { session.execute("set csp mar 0"); }) ==
          "'set csp' requires a constructed machine; use 'ipl pause' first");
}

TEST_CASE("csp debug: completion offers cs and the CSP registers")
{
    using monitor::CommandRegistry;
    auto has = [](const CommandRegistry::Completion& c, const std::string& w) {
        return std::find(c.words.begin(), c.words.end(), w) != c.words.end();
    };
    for (const char* verb : {"dis", "dump", "poke", "findmem", "watch", "break", "save", "load"}) {
        CAPTURE(verb);
        CHECK(has(CommandRegistry::complete({verb}), "cs"));
    }
    CHECK(CommandRegistry::complete({"save", "main"}).paths);
    CHECK(CommandRegistry::complete({"load", "cs"}).paths);
    CHECK(has(CommandRegistry::complete({"break", "clear"}), "cs"));
    CHECK(has(CommandRegistry::complete({"set"}), "csp"));
    const CommandRegistry::Completion regs = CommandRegistry::complete({"set", "csp"});
    CHECK(has(regs, "mar"));
    CHECK(has(regs, "bar"));
    CHECK(has(regs, "lsr0B"));
    CHECK(has(regs, "lsr3F"));
    const CommandRegistry::Completion types = CommandRegistry::complete({"set", "machine", "csp-type"});
    CHECK(has(types, "advanced36"));
    CHECK(has(types, "microcode"));
}

// ---- the controller processor (CSP/I) behind the bus coupler at C0 ------------
// The same verbs, with `cs:c0` for its control storage and `csp:c0` for its
// registers and trace.

namespace {

// The CSP/S's program: start the CSP/I at C0 (reset, then start) and loop.
std::vector<uint16_t> startControllerProgram()
{
    return {0xA0C0,                 // LI r0.low,C0
            0xA180, 0xB181,         // LI r1.low,80; IOCL 1: reset and hold
            0xA120, 0xB181,         // LI r1.low,20; IOCL 1: start
            branchTo(0x005)};
}

}  // namespace

TEST_CASE("csp debug: cs:c0 forms address the controller processor's control storage")
{
    MicrocodeMachine mm(storeProgram());
    ControllerProcessor& cspi = mm.csp().busCouplers().at(0)->controller();
    CHECK(contains(mm.run({"poke", "cs:c0", "10", "A812A034"}), "poked 2 words at cs:c0 0010"));
    CHECK(cspi.controlStore().word(0x0010) == 0xA812);
    CHECK(mm.word(0x0010) == ControlStore::kFill);   // the CSP/S's storage is untouched
    CHECK(contains(mm.run({"dump", "cs:c0", "10", "2"}), "0010  a812 a034"));
    CHECK(contains(mm.run({"dis", "cs:c0", "10", "1"}), "0010  a812"));
    CHECK(contains(mm.run({"findmem", "cs:c0", "a812a034"}), "findmem cs:c0 0010"));
    CHECK(contains(mm.run({"watch", "cs:c0", "20"}), "watching cs:c0 0020..0020"));
    CHECK(contains(mm.run({"watch", "list"}), "  cs:c0 0020..0020"));
    CHECK(contains(mm.run({"poke", "cs:c0", "20", "1234"}), "watch cs:c0 0020 <- 1234 (was BEA3)"));
    mm.run({"watch", "off"});
    CHECK(cspi.controlStore().watches().empty());

    const fs::path file = mm.dir / "cspi.bin";
    mm.run({"save", "cs:c0", file.string()});
    CHECK(fs::file_size(file) == 2 * 0x10000);
    CHECK(contains(mm.run({"load", "cs:c0", file.string(), "0"}), "loaded 65536 words at cs:c0 0000"));
}

TEST_CASE("csp debug: show csp:c0 and set csp:c0 show and set the controller processor's registers")
{
    MicrocodeMachine mm(storeProgram());
    ControllerProcessor& cspi = mm.csp().busCouplers().at(0)->controller();
    CHECK(contains(mm.run({"set", "csp:c0", "lsr14", "0123"}), "csp:c0 lsr14 = 0123"));
    CHECK(cspi.state().lsr[0x14] == 0x0123);
    CHECK(mm.state().lsr[0x14] == 0x0000);
    const std::string text = mm.run({"show", "csp:c0"});
    CAPTURE(text);
    CHECK(contains(text, "CSP/I C0: 0 instructions, level 0, MAR 0000, held"));
    CHECK(contains(text, "C0 bus coupler: DB1 00"));
    CHECK(contains(text, "LSR 10: 0000 0000 0000 0000 0123"));
    // show csp names the controller processor too.
    CHECK(contains(mm.run({"show", "csp"}), "CSP/I C0: 0 instructions"));
    CHECK(refusal([&] { mm.cli->executeTokens({"show", "csp:90"}); }) ==
          "no controller processor at 90 on this machine's channel; it has c0");
    CHECK(refusal([&] { mm.cli->executeTokens({"dump", "cs:90", "0"}); }) ==
          "no controller processor at 90 on this machine's channel; it has c0");
}

TEST_CASE("csp debug: break cs:c0 stops the run when the controller processor reaches it")
{
    MicrocodeMachine mm(startControllerProgram());
    ControllerProcessor& cspi = mm.csp().busCouplers().at(0)->controller();
    // The CSP/I's program: two loads and a loop.
    mm.run({"poke", "cs:c0", "0", "A812", "A034", "0002"});
    CHECK(contains(mm.run({"break", "cs:c0", "1", "second"}), "breakpoint set at cs:c0 0001 (second)"));
    CHECK(contains(mm.run({"break", "list"}), "  cs:c0 0001  second"));
    const std::string first = mm.run({"step", "100"});
    CAPTURE(first);
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(contains(first, "stopped: CSP/I C0 breakpoint at cs 0001 (second)"));
    CHECK(cspi.state().instructions == 1);
    CHECK((cspi.state().lsr[0] >> 8) == 0x12);
    // step goes on past it, on both processors.
    mm.run({"step", "10"});
    CHECK(mm.state().stop == CspStop::None);
    CHECK(cspi.state().lsr[0] == 0x1234);
    CHECK(contains(mm.run({"break", "clear", "cs:c0", "1"}), "cleared breakpoint at cs:c0 0001"));
    CHECK(cspi.core().breakpoints().empty());
}

TEST_CASE("csp debug: with no attachments on the channel there is no cs:c0")
{
    MicrocodeMachine mm(storeProgram());
    mm.cfg.cspAttachments = "none";
    mm.machine = std::make_unique<machine::Machine>(mm.cfg);
    mm.machine->reset();
    mm.cli = std::make_unique<MonitorCli>(*mm.machine);
    CHECK(mm.csp().busCouplers().empty());
    CHECK(refusal([&] { mm.cli->executeTokens({"dis", "cs:c0"}); }) ==
          "no controller processor at c0 on this machine's channel; it has none");
}

TEST_CASE("csp debug: csp-attachments and trace csp:c0 parse")
{
    std::string out;
    CHECK(configuration::EmulatorConfig::parseCspAttachments("Default", out));
    CHECK(out == "default");
    CHECK(configuration::EmulatorConfig::parseCspAttachments("none", out));
    CHECK(out == "none");
    CHECK_FALSE(configuration::EmulatorConfig::parseCspAttachments("c0", out));
    configuration::EmulatorConfig cfg;
    CHECK(cfg.standardCspAttachments());
    cfg.cspAttachments = "none";
    CHECK_FALSE(cfg.standardCspAttachments());
    CHECK(configuration::EmulatorConfig::parseCspAttachments("SLCA-E", cfg.cspAttachments));
    CHECK(cfg.standardCspAttachments());
    CHECK(cfg.cspLineCard());
    CHECK(monitor::parseTraceFlags("csp,csp:c0") == (monitor::TraceCsp | monitor::TraceCspC0));
    using monitor::CommandRegistry;
    const auto words = CommandRegistry::complete({"dis"}).words;
    CHECK(std::find(words.begin(), words.end(), "cs:c0") != words.end());
    const auto values = CommandRegistry::complete({"set", "machine", "csp-attachments"}).words;
    CHECK(values == std::vector<std::string>{"default", "none", "slca-e"});
}

// ---- section 17.6: event breakpoints, reports, history, the I/O log, symbols

namespace {

constexpr uint16_t kLi34 = 0xA034;       // LI r0.low,34
constexpr uint16_t kLi35 = 0xA035;       // LI r0.low,35
constexpr uint16_t kMvrSrc = 0xE08B;     // MVR r0->lsr0b: the SRC
constexpr uint16_t kLiDevice0 = 0xA000;  // LI r0.low,00: the channel
constexpr uint16_t kIolChannel = 0xB000; // IOL 0,r0.low: the channel register

// The SRC set to 0034, then to 0035, then a loop at 0004.
std::vector<uint16_t> srcProgram() { return {kLi34, kMvrSrc, kLi35, kMvrSrc, branchTo(0x004)}; }

std::string traceOutput(MicrocodeMachine& mm, const std::vector<std::string>& a)
{
    mm.machine->trace.to(stdout);
    return mm.run(a);
}

}  // namespace

TEST_CASE("csp debug: the section 17.6 test programs decode as they say")
{
    CHECK(operationOf(kLi34) == CspOperation::LoadImmediate);
    CHECK(operationOf(kMvrSrc) == CspOperation::MoveRegister);
    CHECK(operationOf(kLiDevice0) == CspOperation::LoadImmediate);
    CHECK(operationOf(kIolChannel) == CspOperation::IoLoad);
}

TEST_CASE("csp debug: break csp src change stops after each instruction that changes the SRC")
{
    MicrocodeMachine mm(srcProgram());
    CHECK(contains(mm.run({"break", "csp", "src", "change"}), "breakpoint set on csp src change"));
    const std::string first = mm.run({"step", "100"});
    CAPTURE(first);
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().instructions == 2);
    CHECK(mm.csp().core().registers().src() == 0x0034);
    CHECK(contains(first, "stopped: break csp src change after cs 0001"));
    CHECK(contains(first, "stepped 2 CSP instructions"));
    mm.run({"step", "100"});
    CHECK(mm.state().instructions == 4);
    CHECK(mm.csp().core().registers().src() == 0x0035);
    // No more changes: the loop runs out the count.
    const std::string last = mm.run({"step", "100"});
    CHECK(mm.state().stop == CspStop::None);
    CHECK(contains(last, "stepped 100 CSP instructions"));
}

TEST_CASE("csp debug: break csp src <value> stops only at that value, and report runs on")
{
    MicrocodeMachine mm(srcProgram());
    mm.run({"break", "csp", "src", "35"});
    mm.run({"step", "100"});
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().instructions == 4);

    MicrocodeMachine rp(srcProgram());
    CHECK(contains(rp.run({"break", "csp", "src", "change", "report"}), "breakpoint set on csp src change report"));
    const std::string out = rp.run({"step", "20"});
    CAPTURE(out);
    CHECK(rp.state().stop == CspStop::None);
    CHECK(rp.state().instructions == 20);
    CHECK(contains(out, "break csp src change report: 2 instructions, level 0, SRC 0034, MAR 0002, WR 0034"));
    CHECK(contains(out, "break csp src change report: 4 instructions, level 0, SRC 0035, MAR 0004"));
}

TEST_CASE("csp debug: break cs <a> report prints the registers and runs on")
{
    MicrocodeMachine mm(storeProgram());
    CHECK(contains(mm.run({"break", "cs", "3", "report", "loop"}), "reporting breakpoint set at cs 0003 (loop)"));
    const std::string out = mm.run({"step", "6"});
    CAPTURE(out);
    CHECK(mm.state().stop == CspStop::None);
    CHECK(mm.state().instructions == 6);
    CHECK(contains(out, "break cs 0003 (loop): 3 instructions, level 0, SRC 0000, MAR 0003, WR 1234"));
    CHECK(contains(out, "break cs 0003 (loop): 5 instructions"));
    CHECK(contains(mm.run({"break", "list"}), "  cs 0003 report  loop\n"));
}

TEST_CASE("csp debug: break csp io stops after an I/O instruction to the device, and trace io logs it")
{
    MicrocodeMachine mm({kLiDevice0, kIolChannel, branchTo(0x002)});
    mm.run({"break", "csp", "io", "00"});
    const std::string out = mm.run({"step", "10"});
    CAPTURE(out);
    CHECK(mm.state().stop == CspStop::Breakpoint);
    CHECK(mm.state().instructions == 2);
    CHECK(contains(out, "stopped: break csp io 00: IOL 00 m 0 value 00 after cs 0001"));

    // A range that leaves the device out does not stop.
    MicrocodeMachine other({kLiDevice0, kIolChannel, branchTo(0x002)});
    other.run({"break", "csp", "io", "b0-bf"});
    other.run({"step", "10"});
    CHECK(other.state().stop == CspStop::None);

    MicrocodeMachine traced({kLiDevice0, kIolChannel, branchTo(0x002)});
    traced.run({"trace", "io"});
    const std::string log = traceOutput(traced, {"step", "5"});
    CAPTURE(log);
    CHECK(contains(log, "io    csp 0000000001 0 0001 IOL   00 0 00"));
    traced.run({"trace", "off"});
}

TEST_CASE("csp debug: break list and break clear cover the event breakpoints; clear csp only those")
{
    MicrocodeMachine mm(srcProgram());
    mm.run({"break", "cs", "2"});
    mm.run({"break", "csp", "src", "change"});
    mm.run({"break", "csp", "level", "m"});
    mm.run({"break", "csp", "io", "b0-bf", "report"});
    const std::string list = mm.run({"break", "list"});
    CAPTURE(list);
    CHECK(contains(list, "4 breakpoints:"));
    CHECK(contains(list, "  csp src change\n"));
    CHECK(contains(list, "  csp level m\n"));
    CHECK(contains(list, "  csp io B0-BF report\n"));
    CHECK(contains(mm.run({"break", "clear", "csp"}), "cleared 3 event breakpoints on csp"));
    CHECK(mm.csp().core().breakpoints().size() == 1);
    mm.run({"break", "csp", "src", "change"});
    mm.run({"break", "clear"});
    CHECK(mm.csp().core().debug().conditions().empty());
    CHECK(mm.csp().core().breakpoints().empty());
    CHECK(contains(refusal([&] { mm.cli->executeTokens({"break", "csp", "level", "7"}); }), "from 0 to 5"));
}

TEST_CASE("csp debug: trace history keeps the last instructions; show csp history and hot show them")
{
    MicrocodeMachine mm(storeProgram());
    CHECK(contains(mm.run({"show", "csp", "history"}), "no cs history"));
    mm.run({"trace", "history"});
    mm.run({"step", "9"});
    const std::string h = mm.run({"show", "csp", "history", "4"});
    CAPTURE(h);
    CHECK(contains(h, "last 4 cs instructions"));
    CHECK(contains(h, "0000000008 0 0003 0003 0000 0000  B 003\n"));
    const std::string hot = mm.run({"show", "csp", "hot", "2"});
    CAPTURE(hot);
    CHECK(contains(hot, "  cs 0003       6   66.7%"));
    mm.run({"trace", "off"});
    mm.run({"step", "5"});
    // Off: nothing more is recorded.
    CHECK(mm.csp().core().debug().historyCount() == 9);
}

TEST_CASE("csp debug: show csp history decodes a prefix and the instruction it modifies as dis cs does")
{
    constexpr uint16_t kPrefixMain = 0x3000;   // prefix: main storage, no base, displacement 00
    MicrocodeMachine mm({kPrefixMain, kLiHigh12, branchTo(0x000)});
    mm.run({"trace", "history"});
    mm.run({"step", "3"});
    const std::string h = mm.run({"show", "csp", "history", "3"});
    const std::string dis = mm.run({"dis", "cs", "0", "2"});
    CAPTURE(h);
    CAPTURE(dis);
    CHECK_FALSE(contains(h, "undefined"));
    // The text after the words is the same as the disassembler's
    // (`dis cs` prints it from column 21).
    std::size_t at = 0;
    for (int line = 0; line < 2; ++line) {
        const std::size_t end = dis.find('\n', at);
        const std::string text = dis.substr(at + 21, end - at - 21);
        CHECK(contains(h, "  " + text + "\n"));
        at = end + 1;
    }
    mm.run({"trace", "off"});
}

TEST_CASE("csp debug: trace history records the MSP too; show cpu history and hot; break <a> report")
{
    MicrocodeMachine mm({kStartMsp, branchTo(0x001)});
    mm.run({"trace", "history"});
    CHECK(contains(mm.run({"break", "0000", "report"}), "reporting breakpoint set at 0000"));
    const std::string out = mm.run({"step", "200"});
    CAPTURE(out);
    CHECK(mm.state().stop == CspStop::None);
    CHECK(contains(out, "break 0000: "));
    CHECK(mm.machine->msp().historyCount() > 0);
    const std::string h = mm.run({"show", "cpu", "history", "2"});
    CAPTURE(h);
    CHECK(contains(h, "MSP instructions, oldest first"));
    CHECK(contains(mm.run({"show", "cpu", "hot", "1"}), "hottest IARs"));
    mm.run({"trace", "off"});
}

TEST_CASE("csp debug: set csp symbols names addresses in dis cs, break cs and history")
{
    MicrocodeMachine mm(storeProgram());
    const fs::path file = mm.dir / "names.sym";
    {
        std::ofstream out(file);
        out << "# our own names\n0002 store_it\n0003 spin\n";
    }
    CHECK(contains(mm.run({"set", "csp", "symbols", file.string()}), "cs symbols: 2 loaded"));
    const std::string dis = mm.run({"dis", "cs", "store_it", "2"});
    CAPTURE(dis);
    CHECK(contains(dis, "store_it:\n0002  e810"));
    CHECK(contains(dis, "spin:\n0003"));
    CHECK(contains(mm.run({"break", "cs", "spin"}), "breakpoint set at cs 0003"));
    mm.run({"trace", "history"});
    mm.run({"step", "10"});
    CHECK(contains(mm.run({"show", "csp", "history", "2"}), "store_it"));
    mm.run({"trace", "off"});
    CHECK(contains(mm.run({"set", "csp", "symbols", "off"}), "cs symbols cleared"));
    const fs::path bad = mm.dir / "bad.sym";
    {
        std::ofstream out(bad);
        out << "zz9 name\n";
    }
    CHECK(contains(refusal([&] { mm.cli->executeTokens({"set", "csp", "symbols", bad.string()}); }), "line 1"));
}

TEST_CASE("csp debug: trace src shows a reference code that stays up, once")
{
    MicrocodeMachine mm(srcProgram());
    const auto lines = [](const std::string& text) {
        std::size_t n = 0;
        for (std::size_t at = text.find("src   SRC "); at != std::string::npos; at = text.find("src   SRC ", at + 1)) n++;
        return n;
    };
    CHECK(contains(mm.run({"trace", "src"}), "trace = Src"));
    CHECK(lines(mm.run({"step", "20"})) == 0);
    // 0034 is gone after two instructions; 0035 stays.
    const std::string out = mm.run({"step", "100000"});
    CAPTURE(out);
    CHECK(contains(out, "src   SRC 0035 after 4 CSP instructions"));
    CHECK(lines(out) == 1);
    CHECK(lines(mm.run({"step", "100000"})) == 0);

    // The code the CSP stops with is shown at once.
    MicrocodeMachine halt(srcProgram());
    halt.run({"trace", "src"});
    halt.run({"break", "csp", "src", "34"});
    const std::string stopped = halt.run({"step", "20"});
    CAPTURE(stopped);
    CHECK(contains(stopped, "src   SRC 0034 after 2 CSP instructions"));
    CHECK(lines(stopped) == 1);

    // A change made while the class is off is not shown late.
    MicrocodeMachine off(srcProgram());
    CHECK(lines(off.run({"step", "100020"})) == 0);
    off.run({"trace", "src"});
    CHECK(lines(off.run({"step", "20"})) == 0);
}

TEST_CASE("csp debug: the microcode CSP starts with trace src, unless the operator chose")
{
    monitor::SimulatorSession session;
    const auto run = [&](const std::string& line) { return output([&] { session.execute(line); }); };
    CHECK(contains(run("trace"), "trace is None"));
    run("set machine model 5362");
    run("set machine csp-type microcode");
    CHECK(contains(run("trace"), "trace is Src"));
    run("trace off");
    CHECK(contains(run("trace"), "trace is None"));
}

TEST_CASE("csp debug: the event forms refuse on the native CSP, and complete")
{
    using monitor::CommandRegistry;
    const auto words = CommandRegistry::complete({"break"}).words;
    CHECK(std::find(words.begin(), words.end(), "csp") != words.end());
    const auto kinds = CommandRegistry::complete({"break", "csp"}).words;
    CHECK(kinds == std::vector<std::string>{"src", "level", "io"});
    const auto shows = CommandRegistry::complete({"show", "csp"}).words;
    CHECK(std::find(shows.begin(), shows.end(), "history") != shows.end());
    CHECK(monitor::parseTraceFlags("io,history") == (monitor::TraceIo | monitor::TraceHistory));

    const fs::path dir = fs::temp_directory_path() / ("sim36-csp-debug-native-events-" + sim36::test::processTag());
    fs::create_directories(dir);
    const fs::path volume = dir / "volume.img";
    {
        std::ofstream out(volume, std::ios::binary);
        for (int i = 0; i < 64 * 256; i++) out.put('\0');
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = volume.string();
    cfg.volumeOverlay = true;
    cfg.volumeReadOnly = true;
    cfg.stationMultiplex = false;
    machine::Machine native(cfg);
    native.reset();
    MonitorCli cli(native);
    CHECK(contains(refusal([&] { cli.executeTokens({"break", "csp", "src", "change"}); }), "belong to the microcode CSP"));
    CHECK(contains(refusal([&] { cli.executeTokens({"set", "csp", "symbols", "x"}); }), "belong to the microcode CSP"));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("csp debug: break cpu svc and stop watch the MSP's self-stops; list and clear cover them")
{
    MicrocodeMachine mm(srcProgram());
    CHECK(contains(mm.run({"break", "cpu", "svc", "40", "report"}), "breakpoint set on cpu svc 40 report"));
    CHECK(contains(mm.run({"break", "cpu", "stop"}), "breakpoint set on cpu stop"));
    const std::string list = mm.run({"break", "list"});
    CAPTURE(list);
    CHECK(contains(list, "  cpu svc 40 report\n"));
    CHECK(contains(list, "  cpu stop\n"));
    CHECK(contains(mm.run({"break", "clear", "cpu"}), "cleared 2 event breakpoints on cpu"));
    CHECK(mm.csp().mspConditions().empty());
}

// ---- the 5362 operator panel as the built-in debugger (section 18.9) -----
//
// The 5362 panel functions run on the panel card's own processor over the
// stopped CSP.  Each is checked against SIM/36's own show csp / set csp /
// dump cs / poke cs / break cs / step on the same machine: they must agree.

TEST_CASE("panel: Load in function 2 resets the machine in place and IPLs with Reload")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"step", "3"});
    REQUIRE(mm.state().instructions == 3);
    CHECK(mm.csp().panel().iplStatusByte() == 0x00);   // function 1 at power-on
    mm.run({"set", "panel", "function", "2"});
    const std::string out = mm.run({"press", "panel", "load"});
    CAPTURE(out);
    CHECK(contains(out, "function 2 (Reload): the machine is reset and IPLs in place"));
    mm.run({"stop"});
    // The CSP started again from its power-on state, and the ROS reads Reload.
    CHECK(mm.csp().panel().iplStatusByte() == 0x10);
    CHECK(mm.csp().operatorPanel().function() == 0x2);
    // Function 3 wants the key at Service; Load in a function that is no run
    // function still only reports.
    mm.run({"set", "panel", "function", "3"});
    CHECK(contains(refusal([&] { mm.cli->executeTokens({"press", "panel", "load"}); }), "needs the security key"));
    mm.run({"set", "panel", "function", "5"});
    CHECK(contains(mm.run({"press", "panel", "load"}), "not a run function"));
}

TEST_CASE("panel: digits keyed before Load are the IPL option the ROS reads; none keyed keeps the machine's")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "function", "1"});
    CHECK(contains(mm.run({"press", "panel", "load"}), "IPLs in place\n"));
    mm.run({"stop"});
    CHECK(mm.csp().panel().iplOption() == 0x0000);
    mm.run({"set", "panel", "data", "1234"});
    CHECK(contains(mm.run({"press", "panel", "load"}), "IPLs in place, option 1234"));
    mm.run({"stop"});
    CHECK(mm.csp().panel().iplOption() == 0x1234);
    CHECK(mm.csp().panel().displayHigh() == 0x12);
    CHECK(mm.csp().panel().displayLow() == 0x34);
    // Cleared, the next Load takes the machine's option again.
    mm.run({"clear", "panel"});
    mm.run({"press", "panel", "load"});
    mm.run({"stop"});
    CHECK(mm.csp().panel().iplOption() == 0x0000);
}

TEST_CASE("panel: the panel's own keys select the next function and raise a digit")
{
    MicrocodeMachine mm(storeProgram());
    // At Normal only function 1, and no digits.
    CHECK(contains(mm.run({"press", "panel", "select"}), "function 1"));
    CHECK_THROWS(mm.run({"press", "panel", "input", "1"}));
    CHECK(mm.csp().operatorPanel().shown().empty());
    mm.run({"set", "panel", "key", "service"});
    CHECK(mm.csp().operatorPanel().shown() == "0000");
    mm.run({"set", "panel", "function", "d"});
    CHECK(contains(mm.run({"press", "panel", "select"}), "function E"));
    CHECK(contains(mm.run({"press", "panel", "select"}), "function 1"));
    CHECK(contains(mm.run({"press", "panel", "input", "1"}), "entry 1000"));
    CHECK(contains(mm.run({"press", "panel", "input", "4"}), "entry 1001"));
    // A digit goes from F to 0 and carries nothing.
    mm.run({"clear", "panel"});
    mm.run({"set", "panel", "data", "00F0"});
    CHECK(contains(mm.run({"press", "panel", "input", "3"}), "entry 0000"));
    CHECK_THROWS_WITH(mm.run({"press", "panel", "input", "5"}), "press panel input <1-4>");
    CHECK_THROWS_WITH(mm.run({"press", "panel", "input"}), "press panel input <1-4>");
}

TEST_CASE("panel: with the panel card's program too, digits keyed before Load are the IPL option")
{
    const char* ros = std::getenv("SIM36_FIRMWARE_5362");
    const char* named = std::getenv("SIM36_FIRMWARE_5362_PANEL");
    fs::path program;
    if (named != nullptr && *named != '\0') program = named;
    else if (ros != nullptr && *ros != '\0') program = fs::path(ros).parent_path() / "2462239.bin";
    if (ros == nullptr || !fs::is_regular_file(ros) || !fs::is_regular_file(program)) {
        MESSAGE("skipped: set SIM36_FIRMWARE_5362 (and SIM36_FIRMWARE_5362_PANEL, or put 2462239.bin beside it)");
        return;
    }
    // The customer setup leaves a machine whose option is 1000.
    MicrocodeMachine mm(storeProgram(), [&](MicrocodeMachine& m) {
        m.cfg.iplOption = 0x1000;
        m.cfg.firmwarePaths["5362"] = ros;
        m.cfg.firmwarePaths["5362-panel"] = program.string();
    });
    REQUIRE(mm.csp().panelCard() != nullptr);
    CHECK(mm.csp().panel().displayHigh() == 0x10);
    // The IPL from the disk after it keys 0000.
    mm.run({"set", "panel", "function", "1"});
    mm.run({"set", "panel", "data", "0000"});
    CHECK(contains(mm.run({"press", "panel", "load"}), "IPLs in place, option 0000"));
    mm.run({"stop"});
    CHECK(mm.csp().panel().displayHigh() == 0x00);
    CHECK(mm.csp().panel().displayLow() == 0x00);
    mm.run({"set", "panel", "key", "service"});
    mm.run({"set", "panel", "data", "1234"});
    mm.run({"press", "panel", "load"});
    mm.run({"stop"});
    CHECK(mm.csp().panel().displayHigh() == 0x12);
    CHECK(mm.csp().panel().displayLow() == 0x34);
    // The same with the panel's own input keys.
    mm.run({"set", "panel", "function", "1"});
    mm.run({"set", "panel", "data", "0000"});
    mm.run({"press", "panel", "input", "1"});
    mm.run({"press", "panel", "input", "1"});
    mm.run({"press", "panel", "input", "4"});
    CHECK(mm.csp().panelCard()->display() == "2001");
    CHECK(contains(mm.run({"press", "panel", "load"}), "IPLs in place, option 2001"));
    mm.run({"stop"});
    CHECK(mm.csp().panel().displayHigh() == 0x20);
    CHECK(mm.csp().panel().displayLow() == 0x01);
    // No digits keyed after the function: the machine's option again.
    mm.run({"set", "panel", "function", "1"});
    mm.run({"press", "panel", "load"});
    mm.run({"stop"});
    CHECK(mm.csp().panel().displayHigh() == 0x10);
    // Nor when the switch was in Normal since, where the panel drops them.
    mm.run({"set", "panel", "data", "1234"});
    mm.run({"set", "panel", "key", "normal"});
    mm.run({"set", "panel", "key", "service"});
    CHECK(mm.csp().panelCard()->display() != "1234");
    CHECK(contains(mm.run({"press", "panel", "load"}), "IPLs in place\n"));
    mm.run({"stop"});
    CHECK(mm.csp().panel().displayHigh() == 0x10);
}

TEST_CASE("panel: function C displays and alters a local storage register, like set csp lsr")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "key", "service"});
    mm.run({"set", "csp", "lsr05", "1234"});
    mm.run({"set", "panel", "function", "C"});             // Display/Alter LSR
    mm.run({"set", "panel", "data", "05"});
    CHECK(contains(mm.run({"press", "panel", "enter"}), "LSR 05 = 1234"));
    mm.run({"set", "panel", "data", "BEEF"});
    CHECK(contains(mm.run({"press", "panel", "enter"}), "LSR 05 = BEEF"));
    CHECK(contains(mm.run({"show", "csp"}), "BEEF"));  // the same register, through show csp
}

TEST_CASE("panel: function D displays and alters control storage, like poke cs")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "key", "manual"});
    mm.run({"set", "panel", "function", "D"});             // Display/Alter control storage
    mm.run({"set", "panel", "data", "0005"});
    mm.run({"press", "panel", "enter"});            // latch cs 5, show, await
    mm.run({"set", "panel", "data", "BEEF"});
    mm.run({"press", "panel", "enter"});            // write cs 5, step on
    CHECK(mm.word(0x0005) == 0xBEEF);
    CHECK(contains(mm.run({"dump", "cs", "0005", "1"}), "beef"));
}

TEST_CASE("panel: function E sets an address-compare breakpoint, like break cs")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "key", "service"});
    mm.run({"set", "panel", "function", "E"});             // Address Compare and Stop
    mm.run({"set", "panel", "data", "0003"});
    CHECK(contains(mm.run({"press", "panel", "enter"}), "address compare set at control storage 0003"));
    const std::string list = mm.run({"break", "list"});
    CHECK(contains(list, "cs 0003"));
    CHECK(contains(list, "address-compare"));
}

TEST_CASE("panel: the Start key steps the CSP in a display function, like step")
{
    MicrocodeMachine panel(storeProgram());
    MicrocodeMachine plain(storeProgram());
    panel.run({"set", "panel", "key", "service"});
    panel.run({"set", "panel", "function", "B"});          // Display CSP status; Start steps
    panel.run({"press", "panel", "start"});
    plain.run({"step", "1"});
    CHECK(panel.csp().core().registers().marValue() == plain.csp().core().registers().marValue());
    panel.run({"press", "panel", "start"});
    plain.run({"step", "1"});
    CHECK(panel.csp().core().registers().marValue() == plain.csp().core().registers().marValue());
}

TEST_CASE("panel: function B displays CSP status with the running MAR, like show csp")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "key", "service"});
    mm.run({"set", "panel", "function", "B"});
    CHECK(contains(mm.run({"press", "panel", "enter"}), "MAR"));
}

TEST_CASE("panel: function 7 points to the microcode utility and the monitor, not an emulation")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "key", "service"});
    mm.run({"set", "panel", "function", "7"});             // Console Alter/Display
    const std::string out = mm.run({"press", "panel", "enter"});
    CHECK(contains(out, "microcode utility on the disk"));
    CHECK(contains(out, "show|write disk0 sector"));
}

TEST_CASE("panel: the security key gates the service functions")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "key", "normal"});
    mm.run({"set", "panel", "function", "C"});
    mm.run({"set", "panel", "data", "05"});
    CHECK(contains(mm.run({"press", "panel", "enter"}), "Service or Manual"));
    mm.run({"set", "panel", "key", "service"});
    CHECK(contains(mm.run({"press", "panel", "enter"}), "LSR 05"));
}

TEST_CASE("panel: Load in a run function resets in place, the way ipl does")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"set", "panel", "function", "1"});             // IPL
    CHECK(contains(mm.run({"show", "panel"}), "press load resets the machine and IPLs"));
    CHECK(contains(mm.run({"press", "panel", "load"}), "the machine is reset and IPLs in place"));
    mm.run({"stop"});
}

TEST_CASE("panel: the native CSP has no control panel")
{
    const fs::path dir = fs::temp_directory_path() / ("sim36-panel-native-" + sim36::test::processTag());
    fs::create_directories(dir);
    const fs::path volume = dir / "volume.img";
    {
        std::ofstream out(volume, std::ios::binary);
        for (int i = 0; i < 64 * 256; i++) out.put('\0');
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = volume.string();
    cfg.volumeOverlay = true;
    cfg.volumeReadOnly = true;
    cfg.stationMultiplex = false;
    {
        machine::Machine m(cfg);
        MonitorCli cli(m);
        CHECK(refusal([&] { cli.executeTokens({"set", "panel", "function", "C"}); }) ==
              "the control panel belongs to the microcode CSP; this machine's CSP is advanced36");
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("panel: completion offers the panel subcommands")
{
    using monitor::CommandRegistry;
    auto has = [](const CommandRegistry::Completion& c, const std::string& w) {
        return std::find(c.words.begin(), c.words.end(), w) != c.words.end();
    };
    CHECK(has(CommandRegistry::complete({"set", "panel"}), "function"));
    CHECK(has(CommandRegistry::complete({"press"}), "panel"));
    CHECK(has(CommandRegistry::complete({"set", "panel", "key"}), "service"));
    CHECK(has(CommandRegistry::complete({"press", "panel"}), "enter"));
}

TEST_CASE("panic: a dump of the microcode CSP holds its state, control storage and history")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"trace", "history"});
    mm.run({"step", "8"});
    const std::string shown = mm.run({"show", "csp"});
    const std::string path = monitor::PanicDump::create("what", "how", mm.cfg, mm.machine.get(), 0, {});
    void* zip = mz_zip_reader_create();
    REQUIRE(mz_zip_reader_open_file(zip, path.c_str()) == MZ_OK);
    const auto entry = [&](const char* name) {
        std::string data;
        if (mz_zip_reader_locate_entry(zip, name, 0) != MZ_OK) return data;
        data.resize(static_cast<std::size_t>(mz_zip_reader_entry_save_buffer_length(zip)));
        if (mz_zip_reader_entry_save_buffer(zip, data.data(), static_cast<int32_t>(data.size())) != MZ_OK) data.clear();
        return data;
    };
    CHECK(contains(entry("runtime/csp-state.txt"), "LSR 38:"));
    CHECK(contains(shown, entry("runtime/csp-state.txt")));
    CHECK(contains(entry("runtime/csp-state-c0.txt"), "CSP/I C0"));
    CHECK(contains(entry("runtime/csp-history.txt"), " 0 0000 "));
    const std::string words = entry("runtime/control-storage.bin");
    CHECK(words.size() == 2 * static_cast<std::size_t>(mm.csp().controlStore().installedWords()));
    CHECK(entry("capture-errors.txt").empty());
    mz_zip_reader_close(zip);
    mz_zip_reader_delete(&zip);
    std::error_code ec;
    fs::remove(path, ec);
}

// ---- an idle machine rests (docs/hardware-csp.md section 22) ------------------

TEST_CASE("csp idle: only a long wait is idle, and an event breaks it for a second")
{
    using machine::IdleWatch;
    constexpr uint64_t kSecond = IdleWatch::kSecond;
    IdleWatch w(5 * kSecond);
    for (uint64_t t = 5; t < 35; ++t) {
        w.ran(true, t * kSecond);
        CHECK_FALSE(w.idle(t * kSecond));
    }
    w.ran(true, 35 * kSecond);
    CHECK(w.idle(35 * kSecond));
    w.event(35 * kSecond);
    CHECK_FALSE(w.idle(35 * kSecond));
    w.ran(true, 36 * kSecond);
    CHECK(w.idle(36 * kSecond));
    // The guest does something: the whole wait again.
    w.ran(false, 37 * kSecond);
    w.ran(true, 66 * kSecond);
    CHECK_FALSE(w.idle(66 * kSecond));
    w.ran(true, 67 * kSecond);
    CHECK(w.idle(67 * kSecond));
    // Guest time begins again.
    w.ran(true, kSecond);
    CHECK_FALSE(w.idle(kSecond));
}

TEST_CASE("csp idle: the CSP's short housekeeping is no work, a longer run of it is")
{
    using machine::IdleWatch;
    constexpr uint64_t kSecond = IdleWatch::kSecond;
    constexpr uint64_t kRun = kSecond / 80;
    IdleWatch w(0);
    for (uint64_t t = 1; t <= 45; ++t) {
        if (t % 15 == 0) {
            w.chore(t * kSecond);
            w.chore(t * kSecond + kRun);
        }
        w.ran(true, t * kSecond + 2 * kRun);
    }
    CHECK(w.idle(46 * kSecond));
    for (uint64_t n = 0; n <= IdleWatch::kChores; ++n) w.chore(60 * kSecond + n * kRun);
    CHECK_FALSE(w.idle(61 * kSecond));
    CHECK(w.idle(91 * kSecond));
}

TEST_CASE("csp idle: an idle machine runs in real time, and what comes from outside is taken at once")
{
    using clock = std::chrono::steady_clock;
    MicrocodeMachine mm(storeProgram());
    const auto guestTime = [&mm] {
        uint64_t t = 0;
        mm.cli->runOnGuestThread([&] { t = mm.state().clockTime; });
        return std::chrono::nanoseconds(t / 10);
    };
    mm.run({"start"});
    CHECK(contains(mm.run({"wait", "idle", "60"}), "guest is idle"));
    CHECK(guestTime() >= std::chrono::seconds(30));

    // The question itself lets a second of guest time pass at full speed.
    auto guest = guestTime();
    auto host = clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const auto rested = guestTime() - guest;
    const auto passed = clock::now() - host;
    CHECK(rested <= passed + std::chrono::milliseconds(1200));
    CHECK(rested >= std::chrono::milliseconds(1000));

    // An installation's machine runs on at full speed.
    mm.cli->setRestsWhenIdle(false);
    guest = guestTime();
    host = clock::now();
    while (guestTime() - guest < std::chrono::seconds(60) && clock::now() - host < std::chrono::seconds(50))
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(clock::now() - host < std::chrono::seconds(50));
    CHECK(contains(mm.run({"stop"}), "stopped after"));
}

TEST_CASE("csp idle: a step runs at full speed however idle the guest is")
{
    MicrocodeMachine mm(storeProgram());
    const auto begun = std::chrono::steady_clock::now();
    mm.run({"step", "200000000"});   // 150 seconds of guest time
    CHECK(mm.state().instructions == 200000000);
    CHECK(std::chrono::steady_clock::now() - begun < std::chrono::seconds(100));
}

TEST_CASE("csp idle: a machine with every instruction running is never found idle")
{
    MicrocodeMachine mm(storeProgram());
    mm.run({"step", "100000"});
    CHECK(mm.csp().lastRunWaited());
    mm.csp().setSkipWaiting(false);
    mm.run({"step", "100000"});
    CHECK_FALSE(mm.csp().lastRunWaited());
}
