// Numeric monitor arguments are refused with SIM/36 messages that name the
// argument and its range, and `set psr` reports the hardware's PSR rules.
#include <doctest/doctest.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Machine/Machine.h"
#include "Machine/MspRegisters.h"
#include "Monitor/CommandLine.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/NumberArgument.h"
#include "Monitor/SimulatorSession.h"
#include "TempPath.h"

using sim36::machine::Machine;
using sim36::machine::MspRegisters;
using sim36::monitor::MonitorCli;
using sim36::monitor::MonitorError;
using sim36::monitor::parseDecimalArgument;
using sim36::monitor::parseHexArgument;

namespace {

// The wording the monitor used to borrow from another runtime.
void checkPlainMessage(const std::string& message)
{
    CHECK(message.find("recognizable digits") == std::string::npos);
    CHECK(message.find("too large or too small") == std::string::npos);
    CHECK(message.find("Parameter name") == std::string::npos);
    CHECK(message.find("Actual value was") == std::string::npos);
    CHECK(message.find('\n') == std::string::npos);
}

std::string refusal(const std::function<void()>& f)
{
    std::string message;
    bool refused = false;
    try {
        f();
    } catch (const MonitorError& e) {
        refused = true;
        message = e.what();
    }
    CHECK_MESSAGE(refused, "expected a MonitorError");
    checkPlainMessage(message);
    return message;
}

// A machine over a 64-sector overlay volume, with no listeners.
struct ScratchMachine {
    std::filesystem::path dir;
    std::unique_ptr<Machine> machine;
    std::unique_ptr<MonitorCli> cli;

    ScratchMachine()
    {
        dir = std::filesystem::temp_directory_path() /
              ("sim36-monitor-args-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(dir);
        const auto volume = dir / "volume.img";
        {
            std::ofstream out(volume, std::ios::binary);
            for (int i = 0; i < 64 * 256; i++) out.put('\0');
        }
        sim36::configuration::EmulatorConfig c;
        c.volumePath = volume.string();
        c.volumeOverlay = true;
        c.volumeReadOnly = true;
        c.stationMultiplex = false;
        machine = std::make_unique<Machine>(c);
        cli = std::make_unique<MonitorCli>(*machine);
    }
    ~ScratchMachine()
    {
        cli.reset();
        machine.reset();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void run(const std::vector<std::string>& a) { cli->executeTokens(a); }
    std::string refused(const std::vector<std::string>& a)
    {
        return refusal([&] { run(a); });
    }
};

}  // namespace

TEST_CASE("monitor arguments: hexadecimal parsing")
{
    CHECK(parseHexArgument("7f", "x") == 0x7F);
    CHECK(parseHexArgument("0x7F", "x") == 0x7F);
    CHECK(parseHexArgument("0X10", "x") == 0x10);
    CHECK(parseHexArgument("FFFF", "x", 0xFFFF) == 0xFFFF);
    CHECK(parseHexArgument("7FFFFFFFFFFFFFFF", "x", 0x7FFFFFFFFFFFFFFFLL) == 0x7FFFFFFFFFFFFFFFLL);

    auto r = [](const char* text, long long max) { return refusal([&] { parseHexArgument(text, "dump address", max); }); };
    CHECK(r("zz", 0x7FFFFFFF) == "dump address 'zz' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(r("", 0x7FFFFFFF) == "dump address '' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(r("0x", 0x7FFFFFFF) == "dump address '0x' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(r("-1", 0x7FFFFFFF) == "dump address '-1' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(r("80000000", 0x7FFFFFFF) == "dump address '80000000' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(r("123456789ABCDEF01", 0x7FFFFFFF).find("from 0 to 7FFFFFFF") != std::string::npos);
    CHECK(r("10000", 0xFFFF) == "dump address '10000' is not a hexadecimal number from 0 to FFFF");
    CHECK(r("100", 0xFF) == "dump address '100' is not a hexadecimal number from 0 to FF");
    CHECK(r("F", 0x9).find("from 0 to 9") != std::string::npos);
    CHECK(r("FFFFFFFFFFFFFFFFF", 0x7FFFFFFFFFFFFFFFLL).find("from 0 to 7FFFFFFFFFFFFFFF") != std::string::npos);
}

TEST_CASE("monitor arguments: decimal parsing")
{
    CHECK(parseDecimalArgument("42", "n") == 42);
    CHECK(parseDecimalArgument("+42", "n") == 42);
    CHECK(parseDecimalArgument("-2147483648", "n") == -2147483648LL);
    CHECK(parseDecimalArgument("2147483647", "n") == 2147483647LL);
    CHECK(parseDecimalArgument("-0", "n", 0, 10) == 0);

    auto r = [](const char* text, long long min, long long max) {
        return refusal([&] { parseDecimalArgument(text, "sector count", min, max); });
    };
    CHECK(r("x", 0, 2147483647) == "sector count 'x' is not a decimal number from 0 to 2147483647");
    CHECK(r("", 0, 9) == "sector count '' is not a decimal number from 0 to 9");
    CHECK(r("-", 0, 9) == "sector count '-' is not a decimal number from 0 to 9");
    CHECK(r("1x", 0, 9) == "sector count '1x' is not a decimal number from 0 to 9");
    CHECK(r("0x10", 0, 99) == "sector count '0x10' is not a decimal number from 0 to 99");
    CHECK(r("10", 0, 9) == "sector count '10' is not a decimal number from 0 to 9");
    CHECK(r("-1", 0, 9) == "sector count '-1' is not a decimal number from 0 to 9");
    CHECK(r("0", 1, 9) == "sector count '0' is not a decimal number from 1 to 9");
    CHECK(r("2147483648", -2147483648LL, 2147483647) ==
          "sector count '2147483648' is not a decimal number from -2147483648 to 2147483647");
    CHECK(r("-2147483649", -2147483648LL, 2147483647).find("from -2147483648 to 2147483647") != std::string::npos);
    CHECK(r("99999999999999999999999", 1, 0x7FFFFFFFFFFFFFFFLL).find("from 1 to 9223372036854775807") !=
          std::string::npos);
}

TEST_CASE("monitor arguments: commands name the bad argument and its range")
{
    ScratchMachine s;
    CHECK(s.refused({"dump", "zz"}) == "dump address 'zz' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(s.refused({"dump", "0", "x"}) == "dump length 'x' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(s.refused({"set", "iar", "10000"}) == "iar value '10000' is not a hexadecimal number from 0 to FFFF");
    CHECK(s.refused({"set", "xr1", "g"}) == "xr1 value 'g' is not a hexadecimal number from 0 to FFFF");
    CHECK(s.refused({"set", "psr", "100"}) == "psr value '100' is not a hexadecimal number from 0 to FF");
    CHECK(s.refused({"set", "pxr1", "1FF"}) == "pxr1 value '1FF' is not a hexadecimal number from 0 to FF");
    CHECK(s.refused({"show", "disk0", "sector", "x"}) == "sector 'x' is not a decimal number from 0 to 2147483647");
    CHECK(s.refused({"show", "disk0", "sector", "-1"}) == "sector '-1' is not a decimal number from 0 to 2147483647");
    CHECK(s.refused({"show", "disk0", "sector", "64"}) == "sector 64 is outside the volume: sectors run from 0 to 63");
    CHECK(s.refused({"show", "disk0", "sector", "62", "3"}) == "sector 64 is outside the volume: sectors run from 0 to 63");
    CHECK(s.refused({"show", "disk0", "sector", "0", "many"}) == "sector count 'many' is not a decimal number from 0 to 2147483647");
    CHECK(s.refused({"read", "disk0", "16777215"}) == "sector '16777215' is not a decimal number from 0 to 16777214");
    CHECK(s.refused({"read", "disk0", "0", "0"}) == "sector count '0' is not a decimal number from 1 to 16777216");
    CHECK(s.refused({"poke", "1000", "1G"}) == "byte '1G' is not a hexadecimal number from 00 to FF");
    CHECK(s.refused({"poke", "q", "00"}) == "poke address 'q' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(s.refused({"step", "x"}) == "step count 'x' is not a decimal number from 1 to 9223372036854775807");
    CHECK(s.refused({"step", "0"}) == "step count '0' is not a decimal number from 1 to 9223372036854775807");
    CHECK(s.refused({"step", "0xZ"}) ==
          "step count '0xZ' is not a hexadecimal number from 0 to 7FFFFFFFFFFFFFFF");
    CHECK(s.refused({"call", "svc", "04", "100"}) == "transfer id '100' is not a hexadecimal number from 0 to FF");
    CHECK(s.refused({"show", "ace", "queue", "100"}) == "queue header '100' is not a hexadecimal number from 0 to FF");
    CHECK(s.refused({"show", "iob", "-5"}) == "IOB address '-5' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(s.refused({"patch", "1000", "mem", "20"}) == "patch mem: missing value");
    CHECK(s.refused({"patch", "1000", "mem", "zz", "1"}) ==
          "patch address 'zz' is not a hexadecimal number from 0 to 7FFFFFFF");
    CHECK(s.refused({"post", "event", "1000", "10000"}) == "event type '10000' is not a hexadecimal number from 0 to FFFF");
}

TEST_CASE("sector: the alter form writes disk storage, like poke for main storage")
{
    ScratchMachine s;
    // `write disk0 sector <n> <offset> <hex>` alters; the display form still works.
    s.run({"write", "disk0", "sector", "5", "2", "DE", "AD", "BE", "EF"});
    uint8_t b[256] = {0};
    REQUIRE(s.machine->diskBackend().readSector(5, b));
    CHECK(b[2] == 0xDE);
    CHECK(b[3] == 0xAD);
    CHECK(b[4] == 0xBE);
    CHECK(b[5] == 0xEF);
    // The volume is an overlay, so the change is held in memory, not the file.
    CHECK(s.machine->diskBackend().isOverlay());
    // Past the sector end is refused and writes nothing.
    CHECK(s.refused({"write", "disk0", "sector", "5", "254", "DE", "AD", "BE", "EF"}) ==
          "sector write 254+4 outside the 256-byte sector");
    CHECK(s.refused({"write", "disk0", "sector", "5", "0", "1G"}) == "byte '1G' is not a hexadecimal number from 00 to FF");
}

TEST_CASE("psr: loads keep exactly one of the high, low and equal bits")
{
    // SA21-9436 1-26..1-32: bit 7 on forces 5 and 6 off; 6 and 7 off force
    // 5 on; 6 on with 7 off forces 5 off.
    CHECK(MspRegisters::normalisedPsr(0x03) == 0x01);
    CHECK(MspRegisters::normalisedPsr(0x07) == 0x01);
    CHECK(MspRegisters::normalisedPsr(0x00) == 0x04);
    CHECK(MspRegisters::normalisedPsr(0x06) == 0x02);
    CHECK(MspRegisters::normalisedPsr(0x39) == 0x39);
    CHECK(MspRegisters::psrLoadRule(0x01) == nullptr);
    CHECK(MspRegisters::psrLoadRule(0x02) == nullptr);
    CHECK(MspRegisters::psrLoadRule(0x04) == nullptr);
    CHECK(std::string(MspRegisters::psrLoadRule(0x03)) == "bit 7 (equal) on forces bits 5 (high) and 6 (low) off");
    CHECK(std::string(MspRegisters::psrLoadRule(0x00)) == "bits 6 (low) and 7 (equal) off force bit 5 (high) on");
    CHECK(std::string(MspRegisters::psrLoadRule(0x06)) == "bit 6 (low) on with bit 7 off forces bit 5 (high) off");

    MspRegisters r;
    r.loadPsr(0x03);
    CHECK(r.psr() == 0x01);

    // The monitor's `set psr` goes through the same load.
    ScratchMachine s;
    s.run({"set", "psr", "03"});
    CHECK(s.machine->state.msp.psr() == 0x01);
    s.run({"set", "psr", "22"});
    CHECK(s.machine->state.msp.psr() == 0x22);
}

TEST_CASE("put console types the text the monitor's lexer leaves, quotes inside it included")
{
    using sim36::monitor::CommandLine;
    auto typed = [](const std::string& line) { return MonitorCli::consolePutText(CommandLine::tokenize(line)); };
    // One outer pair of quotes goes; the closing quote of a BASIC string
    // literal stays.
    CHECK(typed(R"(put console 23 2 '0080 PRINT "X"')") == R"(0080 PRINT "X")");
    CHECK(typed(R"(put console 23 2 "PRINT 'X'")") == "PRINT 'X'");
    CHECK(typed(R"(put console 23 2 '"QUOTED"')") == R"("QUOTED")");
    // A quote at either end needs no outer pair when escaped.
    // MSVC's preprocessor misreads a raw string holding \" inside a macro
    // argument (C2017), so these inputs are built outside CHECK.
    const std::string escapedEnds = R"(put console 23 2 \"X\")";
    const std::string escapedInner = R"(put console 23 2 "say \"hi\"")";
    CHECK(typed(escapedEnds) == R"("X")");
    CHECK(typed(escapedInner) == R"(say "hi")");
    // Unquoted words are joined by one blank; quoting keeps the spacing and
    // a `;`, which otherwise starts a comment.
    CHECK(typed("put console 22 3 ENABLE  APPCSUBS,#CNFGLIB,1") == "ENABLE APPCSUBS,#CNFGLIB,1");
    CHECK(typed("put console 22 3 'A  B;'") == "A  B;");
    CHECK(typed("put console 22 3 A B; comment") == "A B");
    CHECK(typed("put console 6 56 'QSECOFR'") == "QSECOFR");
}
