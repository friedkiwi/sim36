// Tests of the microcode CSP: the IPL ROS cross-check (track D).  The trace
// format and its comparison run on synthetic records; the ROS run needs the
// user's 5362 ROS (SIM36_FIRMWARE_5362) and, for the comparison, a reference
// trace from the research emulator (SIM36_CSP_XCHECK_REF).  Neither is part
// of the repository; without them the ROS test says so and passes.
#include <doctest/doctest.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "Configuration/EmulatorConfig.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/CspTrace.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "TempPath.h"

using namespace sim36;
using namespace sim36::processors::microcode;

namespace {

CspTraceRecord record(uint64_t n, CspLevel level, uint16_t address, uint16_t word, uint16_t second, uint16_t src)
{
    CspTraceRecord r;
    r.instruction = n;
    r.level = level;
    r.address = address;
    r.word = word;
    r.secondWord = second;
    r.src = src;
    return r;
}

std::filesystem::path scratchFile(const char* name)
{
    return std::filesystem::temp_directory_path() / ("sim36-csp-ros-" + sim36::test::processTag() + "-" + name);
}

CspTraceComparison compareText(const std::string& a, const std::string& b, std::size_t context = 2)
{
    std::istringstream ia(a), ib(b);
    return compareCspTraces(ia, ib, context, "ref", "sim");
}

const char* env(const char* name)
{
    const char* v = std::getenv(name);
    return v != nullptr && *v != '\0' ? v : nullptr;
}

}  // namespace

TEST_CASE("csp ros: a trace line has fixed-width fields in a fixed order")
{
    CHECK(CspTraceFile::format(record(0, CspLevel::Main, 0x0000, 0x1234, 0, 0)) ==
          "0000000000 0 0000 1234 0000 0000");
    // Lowercase hex, the count in decimal.
    CHECK(CspTraceFile::format(record(1234567, CspLevel::L4, 0xABCD, 0xFEDC, 0, 0xBEEF)) ==
          "0001234567 4 abcd fedc 0000 beef");
    // The second word of a two-word instruction is its own field.
    CHECK(CspTraceFile::format(record(9, CspLevel::L1, 0x0FFF, 0x2F80, 0x1001, 0x0042)) ==
          "0000000009 1 0fff 2f80 1001 0042");
    // Every level has one character; the machine-check level is M.
    CHECK(CspTraceFile::format(record(7, CspLevel::MachineCheck, 1, 2, 3, 4)) ==
          "0000000007 M 0001 0002 0003 0004");
    for (int lv = 0; lv <= 5; ++lv)
        CHECK(CspTraceFile::levelChar(static_cast<CspLevel>(lv)) == static_cast<char>('0' + lv));
    // A count past ten digits widens the field rather than losing digits.
    CHECK(CspTraceFile::format(record(12345678901ULL, CspLevel::L5, 0, 0, 0, 0)) ==
          "12345678901 5 0000 0000 0000 0000");
}

TEST_CASE("csp ros: the trace file holds one line per instruction")
{
    const std::filesystem::path path = scratchFile("lines.trace");
    {
        CspTraceFile f(path.string());
        CspTraceSink& sink = f;
        sink.instruction(record(0, CspLevel::Main, 0x10, 0xA001, 0, 0));
        sink.instruction(record(1, CspLevel::L2, 0x11, 0xB0D0, 0x0123, 0x00E1));
        CHECK(f.lines() == 2);
        CHECK(f.path() == path.string());
    }
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    CHECK(text.str() == "0000000000 0 0010 a001 0000 0000\n0000000001 2 0011 b0d0 0123 00e1\n");
    in.close();
    std::filesystem::remove(path);
}

TEST_CASE("csp ros: a trace file that cannot be written is refused with its path")
{
    const std::string path = (scratchFile("no-such-folder") / "x.trace").string();
    CHECK_THROWS_WITH_AS(CspTraceFile{path}, doctest::Contains(path.c_str()), std::runtime_error);
}

TEST_CASE("csp ros: identical traces compare equal, comments skipped")
{
    const std::string a = "# reference\n0000000000 0 0000 1111 0000 0000\n0000000001 0 0001 2222 0000 0001\n";
    const std::string b = "0000000000 0 0000 1111 0000 0000\n# a note\n0000000001 0 0001 2222 0000 0001\n";
    const CspTraceComparison c = compareText(a, b);
    CHECK(c.identical);
    CHECK(c.matched == 2);
    CHECK(c.report.empty());
    CHECK(compareText("", "# only a comment\n").identical);
}

TEST_CASE("csp ros: the first differing instruction is reported with its fields and context")
{
    std::string a, b;
    for (int i = 0; i < 6; ++i) {
        const std::string line = CspTraceFile::format(record(i, CspLevel::Main, static_cast<uint16_t>(i), static_cast<uint16_t>(0x1000 + i), 0, 0));
        a += line + "\n";
        b += line + "\n";
    }
    a += "0000000006 0 0006 2e1d 0000 00e0\n0000000007 0 0007 0000 0000 00e0\n";
    b += "0000000006 3 0040 2e1d 0000 00e1\n0000000007 0 0007 0000 0000 00e0\n";
    const CspTraceComparison c = compareText(a, b, 2);
    CHECK_FALSE(c.identical);
    CHECK(c.matched == 6);
    CHECK(c.report.find("after 6 matching") != std::string::npos);
    CHECK(c.report.find("differing field(s): level, address, src") != std::string::npos);
    // Only the last two matching lines are kept as context.
    CHECK(c.report.find("0000000003 ") == std::string::npos);
    CHECK(c.report.find("0000000004 0 0004 1004") != std::string::npos);
    CHECK(c.report.find("0000000005 0 0005 1005") != std::string::npos);
    CHECK(c.report.find(">>> ref: 0000000006 0 0006 2e1d 0000 00e0") != std::string::npos);
    CHECK(c.report.find(">>> sim: 0000000006 3 0040 2e1d 0000 00e1") != std::string::npos);
}

TEST_CASE("csp ros: a trace that stops early or runs on is a difference")
{
    const std::string common = "0000000000 0 0000 1111 0000 0000\n";
    const std::string longer = common + "0000000001 0 0001 bea3 0000 0042\n";
    CspTraceComparison c = compareText(common, longer);
    CHECK_FALSE(c.identical);
    CHECK(c.matched == 1);
    CHECK(c.report.find("ref ends here; sim goes on with: 0000000001 0 0001 bea3") != std::string::npos);
    c = compareText(longer, common);
    CHECK_FALSE(c.identical);
    CHECK(c.report.find("sim ends here; ref goes on with:") != std::string::npos);
    CHECK(c.report.find(">>> sim: (end)") != std::string::npos);
}

// Milestone 2's acceptance run, in process: the 5362 ROS from reset with the
// MSP attached and no channel attachments, traced, to the CSP's stop.  With
// a reference trace the two must agree instruction for instruction.
TEST_CASE("csp ros: the 5362 ROS runs from reset to its stop (needs the user's ROS)")
{
    const char* ros = env("SIM36_FIRMWARE_5362");
    if (ros == nullptr || !std::filesystem::is_regular_file(ros)) {
        MESSAGE("skipped: set SIM36_FIRMWARE_5362 to the 5362 IPL ROS file (docs/firmware.md)");
        return;
    }
    configuration::EmulatorConfig cfg;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.firmwarePaths["5362"] = ros;
    // The reference is the ROS with nothing on the channel.
    cfg.cspAttachments = "none";
    machine::MachineState m(cfg.maxMainStorageKb() * 1024);
    monitor::Tracer tracer;
    MicrocodeControlProcessor csp(m, cfg, tracer);
    csp.mainStorage().reset();
    csp.bringUpControlProcessor();

    const std::filesystem::path path = scratchFile("5362.trace");
    {
        CspTraceFile trace(path.string());
        csp.core().setTraceSink(&trace);
        constexpr uint64_t kLimit = 20'000'000;
        uint64_t ran = 0;
        while (ran < kLimit && csp.state().stop == CspStop::None) {
            const uint64_t n = csp.run(100'000);
            ran += n;
            if (n == 0) break;
        }
        csp.core().setTraceSink(nullptr);
        MESSAGE("5362 ROS: " << csp.state().instructions << " instructions, stop "
                             << static_cast<int>(csp.state().stop) << " at " << csp.state().stopAddress
                             << ", LSR 0B " << csp.state().lsr[0x0B]);
        CHECK(csp.state().stop != CspStop::None);
        CHECK(trace.lines() >= csp.state().instructions);
    }

    if (const char* ref = env("SIM36_CSP_XCHECK_REF")) {
        std::ifstream a(ref), b(path);
        REQUIRE_MESSAGE(a.good(), "cannot read the reference trace " << ref);
        const CspTraceComparison c = compareCspTraces(a, b, 20, "research", "sim36");
        INFO(c.report);
        CHECK(c.identical);
        MESSAGE("compared with " << ref << ": " << c.matched << " instructions agree");
    } else {
        MESSAGE("no comparison: set SIM36_CSP_XCHECK_REF to a trace from the research emulator");
    }
    std::filesystem::remove(path);
}

TEST_CASE("csp panel: the configured IPL option reaches the ROS as senses 9 and 5")
{
    configuration::EmulatorConfig cfg;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.cspAttachments = "none";
    cfg.iplOption = 0x1234;
    machine::MachineState m(cfg.maxMainStorageKb() * 1024);
    monitor::Tracer tracer;
    MicrocodeControlProcessor csp(m, cfg, tracer);
    CHECK(csp.panel().iplOption() == 0x1234);
    CHECK(csp.panel().displayHigh() == 0x12);
    CHECK(csp.panel().displayLow() == 0x34);
}

TEST_CASE("csp panel: ipl-source sets the run function the machine is built with; the panel's function decides at a Load")
{
    configuration::EmulatorConfig cfg;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.cspAttachments = "none";
    cfg.iplSourceName = "diskette";
    // A ROS of our own, all fill words: the power-on reset only needs one
    // to load.
    const std::filesystem::path ros = std::filesystem::temp_directory_path() / "sim36-panel-function-ros.bin";
    {
        std::ofstream out(ros, std::ios::binary);
        for (int i = 0; i < 8192; ++i) out.put(static_cast<char>(0xBE));
    }
    cfg.firmwarePaths["5362"] = ros.string();
    machine::MachineState m(cfg.maxMainStorageKb() * 1024);
    monitor::Tracer tracer;
    MicrocodeControlProcessor csp(m, cfg, tracer);
    CHECK(csp.operatorPanel().function() == 0x3);
    CHECK(csp.panel().iplStatusByte() == 0x20);
    // The operator selects Reload and presses Load: the power-on reset reads
    // the panel's function, not the configuration.
    csp.operatorPanel().setFunction(0x2);
    csp.powerOnReset([] {});
    CHECK(csp.panel().iplStatusByte() == 0x10);

    cfg.iplSourceName = "disk";
    machine::MachineState m2(cfg.maxMainStorageKb() * 1024);
    MicrocodeControlProcessor fromDisk(m2, cfg, tracer);
    CHECK(fromDisk.operatorPanel().function() == 0x1);
    CHECK(fromDisk.panel().iplStatusByte() == 0x00);
    std::filesystem::remove(ros);
}

TEST_CASE("csp panel: the IPL status byte follows the run function: 00 IPL, 10 Reload, 20 diagnostic diskette")
{
    CHECK(MicrocodeControlProcessor::iplStatusFor(0x1) == 0x00);
    CHECK(MicrocodeControlProcessor::iplStatusFor(0x2) == 0x10);
    CHECK(MicrocodeControlProcessor::iplStatusFor(0x3) == 0x20);
    // A function that is not an IPL leaves the byte at 00.
    CHECK(MicrocodeControlProcessor::iplStatusFor(0x4) == 0x00);
}
