// The MSP over a bare machine state with a control storage processor that
// refuses everything: the manual's worked examples, breakpoints, patches and
// the refusal path, none of which need a volume.
#include <doctest/doctest.h>

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/IControlStorageProcessor.h"
#include "Processors/InstructionSet.h"
#include "Processors/MainStorageProcessor.h"

using namespace sim36;
using namespace sim36::processors;

namespace {

class RefusingCsp : public controlstorage::IControlStorageProcessor {
public:
    explicit RefusingCsp(machine::MachineState& m, monitor::Tracer& t) : m_(m), msp_(m, *this, t) {}
    std::string modelName() const override { return "test"; }
    MainStorageProcessor& mainStorage() override { return msp_; }
    void bringUpControlProcessor() override {}
    void iplMainProcessor() override {}
    void controlStorageTerminate() override {}
    controlstorage::DispatchClass classify(uint8_t) const override { return controlstorage::DispatchClass::Immediate; }
    bool isImplemented(uint8_t) const override { return false; }
    bool svc(controlstorage::SvcRequest& req) override
    {
        lastR = req.r;
        touch();
        return acceptSvc;
    }
    std::string lastRefusal() const override { return "refused by the test"; }
    bool raiseStorageProtection(uint16_t logical, bool, StorageExceptionCause cause) override
    {
        lastCause = cause;
        lastProtection = logical;
        return false;
    }
    bool consumeInvalidOpcodeCheck(uint16_t resumeIar) override
    {
        lastInvalidResume = resumeIar;
        bool v = invalidOpcodeCheck;
        invalidOpcodeCheck = false;
        return v;
    }
    bool extendedControlStore(uint8_t q, uint8_t r, uint16_t sourceIar) override
    {
        lastXferQ = q;
        lastXferR = r;
        lastXferIar = sourceIar;
        touch();
        return acceptXfer;
    }
    controlstorage::ITransientArea& transients() override { return transients_; }
    // A service that reads outside main storage, as a handler following a
    // bad guest pointer would.
    void touch()
    {
        if (faultDuringService) (void)m_.readByte(0x100000);
    }
        bool acceptSvc = false;
    bool faultDuringService = false;
    int lastR = -1;
    int lastProtection = -1;
    StorageExceptionCause lastCause = StorageExceptionCause::ProtectedPage;
    bool invalidOpcodeCheck = true;
    uint16_t lastInvalidResume = 0;
    bool acceptXfer = true;
    int lastXferQ = -1, lastXferR = -1;
    uint16_t lastXferIar = 0;

private:
    class T : public controlstorage::ITransientArea {
    public:
        bool busy() const override { return false; }
        int queueDepth() const override { return 0; }
        bool schedule(uint8_t, uint8_t, uint8_t, int, int, int, int) override { return true; }
        bool setNotBusy() override { return true; }
    } transients_;
    machine::MachineState& m_;
    MainStorageProcessor msp_;
};

}  // namespace

TEST_CASE("msp: every manual vector passes on a bare machine")
{
    machine::MachineState m(1024 * 1024, 16 * 1024 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    monitor::SelfTestResult r = monitor::runSelfTest(m, csp.mainStorage());
    CHECK(r.passed == 53);
    CHECK(r.failed == 0);
}

TEST_CASE("msp: decode lengths and text")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    const uint8_t bytes[] = {0xF4, 0x00, 0x0F, 0x31, 0x35, 0x00, 0xC2, 0x10, 0x17, 0x69, 0xF1, 0x81, 0x07, 0x5E, 0x03, 0x00, 0x10};
    m.write(0x1000, bytes, sizeof bytes);
    Instruction svc = csp.mainStorage().decode(0x1000);
    CHECK(svc.length == 6);
    CHECK(svc.toString() == "SVC    q=00 0F(ARR)");
    Instruction la = csp.mainStorage().decode(0x1006);
    CHECK(la.length == 4);
    CHECK(la.toString() == "LA     q=10 $1769");
    Instruction jc = csp.mainStorage().decode(0x100A);
    CHECK(jc.toString() == "JC     q=81 07(ARR)");
    CHECK(jc.opcode == InstructionSet::kJumpBackwardOpcode);
    Instruction alc = csp.mainStorage().decode(0x100D);
    CHECK(alc.toString() == "ALC    q=03 00(XR1), 10(XR1)");
    // Opcode 00 is an unassigned two-address form: six bytes of .byte.
    Instruction bad = csp.mainStorage().decode(0x1011);
    CHECK_FALSE(bad.valid());
    CHECK(bad.length == 6);
    CHECK(bad.toString() == ".byte   0x00 0x00 0x00 0x00 0x00 0x00");
    CHECK(InstructionSet::length(0xFC, 0x1E) == 4);   // the 5.1 SVC form, one inline byte
}

TEST_CASE("msp: an instruction across a page boundary takes its tail from the next page's own frame")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    m.msp.setPactIarBit(true);
    m.atr[machine::MachineState::kAtrTaskGroup0 + 0] = 5;   // logical 0000 at 2800
    m.atr[machine::MachineState::kAtrTaskGroup0 + 1] = 9;   // logical 0800 at 4800, not 3000
    const uint8_t wrong[] = {0x22, 0x22, 0x22, 0x22};
    m.write(0x3000, wrong, sizeof wrong);

    // LA 1234,XR1 with 1, 2 and 3 of its 4 bytes before the boundary.
    const uint8_t la[] = {0xC2, 0x01, 0x12, 0x34};
    for (int before = 1; before <= 3; ++before) {
        CAPTURE(before);
        m.write(0x3000 - before, la, static_cast<std::size_t>(before));
        m.write(0x4800, la + before, sizeof la - static_cast<std::size_t>(before));
        m.msp.iar = static_cast<uint16_t>(0x0800 - before);
        m.msp.xr1 = 0;
        REQUIRE(csp.mainStorage().step());
        CHECK(m.msp.xr1 == 0x1234);
        CHECK(m.msp.iar == 0x0804 - before);
    }
}

TEST_CASE("msp: the next page is translated only when the instruction reaches it")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    m.msp.setPactIarBit(true);
    m.atr[machine::MachineState::kAtrTaskGroup0 + 0] = 5;
    m.atr[machine::MachineState::kAtrTaskGroup0 + 1] = 0xFFFF;   // protected
    const uint8_t la[] = {0xC2, 0x01, 0x12, 0x34};
    m.write(0x2FFC, la, sizeof la);
    m.msp.iar = 0x07FC;   // ends exactly at the boundary
    REQUIRE(csp.mainStorage().step());
    CHECK(m.msp.xr1 == 0x1234);

    m.write(0x2FFE, la, 2);
    m.msp.iar = 0x07FE;   // two bytes on the protected page
    m.msp.xr1 = 0x5555;
    CHECK_FALSE(csp.mainStorage().step());
    CHECK(csp.lastProtection == 0x0800);
    CHECK(m.msp.xr1 == 0x5555);
}

TEST_CASE("msp: a refused SVC stops the processor and names the reason")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    const uint8_t bytes[] = {0xF4, 0x00, 0x0F, 0x31, 0x35, 0x00};
    m.write(0x1000, bytes, sizeof bytes);
    m.msp.iar = 0x1000;
    MainStorageProcessor& msp = csp.mainStorage();
    CHECK_FALSE(msp.step());
    CHECK(msp.stopped());
    CHECK(m.checkStop() == machine::MachineState::CheckStop::Processor);
    CHECK(csp.lastR == 0x0F);
    CHECK(m.msp.iar == 0x1006);   // control returns after the last byte
    CHECK(msp.instructionsExecuted() == 1);
    CHECK(msp.stopReason().find("SVC 0F at 1000 refused by the test control storage processor") == 0);
    CHECK(msp.stopReason().find("refused by the test\n") == std::string::npos);
    CHECK(msp.stopReason().find(":\n  refused by the test") != std::string::npos);
}

TEST_CASE("msp: ZAZ preserves digit nibbles and ITC requires an F-zone digit")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();

    // Q=02 gives two three-byte fields.  V4R4's main-storage-processor emulation copies the low nibbles
    // verbatim; A and C must not be accumulated as decimal 10 and 12.
    const uint8_t code[] = {
        0x04, 0x02, 0x20, 0x12, 0x20, 0x22,
        0x0B, 0x02, 0x20, 0x30, 0x20, 0x40,
    };
    const uint8_t zoned[] = {0xF1, 0xFA, 0xDC};
    const uint8_t edit[] = {0xC1, 0xF0, 0xF2};
    m.write(0x1000, code, sizeof code);
    m.write(0x2020, zoned, sizeof zoned);
    m.write(0x2030, edit, sizeof edit);
    m.writeByte(0x2040, 0x40);
    m.msp.iar = 0x1000;

    REQUIRE(msp.step());
    CHECK(m.readByte(0x2010) == 0xF1);
    CHECK(m.readByte(0x2011) == 0xFA);
    CHECK(m.readByte(0x2012) == 0xDC);
    CHECK(m.msp.psr() == 0x02);       // negative, therefore Low

    REQUIRE(msp.step());
    CHECK(m.readByte(0x2030) == 0x40); // C1 is not a zoned decimal digit
    CHECK(m.readByte(0x2031) == 0x40); // F0 is not significant
    CHECK(m.readByte(0x2032) == 0xF2);
    CHECK(m.msp.arr == 0x2032);
}

TEST_CASE("msp: Advanced/36 invalid-opcode escape obeys the request flag")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    const uint8_t bytes[] = {
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x3C, 0x5A, 0x20, 0x00,
    };
    m.write(0x1000, bytes, sizeof bytes);
    m.msp.iar = 0x1000;

    csp.invalidOpcodeCheck = false;
    CHECK(msp.step());
    CHECK_FALSE(msp.stopped());
    CHECK(m.msp.iar == 0x1006);       // high-nibble operand decoding precedes the escape to the A/36 host
    CHECK(msp.atPreemptionPoint());
    CHECK(msp.instructionsExecuted() == 1);
    CHECK(msp.step());
    CHECK(m.readByte(0x2000) == 0x5A);

    msp.start();
    m.msp.iar = 0x1000;
    csp.invalidOpcodeCheck = true;
    CHECK_FALSE(msp.step());
    CHECK(msp.stopped());
    CHECK(m.checkStop() == machine::MachineState::CheckStop::Program);
    msp.start();
    CHECK(m.checkStop() == machine::MachineState::CheckStop::None);
    CHECK(m.msp.iar == 0x1006);       // the emulation saves the decoded next IAR even on error 15
    CHECK_FALSE(csp.invalidOpcodeCheck);  // the dispatcher consumes rb+0x30 bit 0
    CHECK(csp.lastInvalidResume == 0x1006);
}

TEST_CASE("msp: XFER is a synchronous extended-control-store call")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    const uint8_t code[] = {0xF5, 0x02, 0x00, 0x3C, 0x5A, 0x20, 0x00};
    m.write(0x1000, code, sizeof code);
    m.msp.iar = 0x1000;

    REQUIRE(msp.step());
    CHECK_FALSE(msp.stopped());
    CHECK(m.msp.iar == 0x1003);
    CHECK(csp.lastXferQ == 0x02);
    CHECK(csp.lastXferR == 0x00);
    CHECK(csp.lastXferIar == 0x1000);
    REQUIRE(msp.step());
    CHECK(m.readByte(0x2000) == 0x5A);
}

TEST_CASE("msp: a refused XFER reports a check instead of silently halting")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    const uint8_t code[] = {0xF5, 0x02, 0x00};
    m.write(0x1000, code, sizeof code);
    m.msp.iar = 0x1000;
    csp.acceptXfer = false;

    CHECK_FALSE(msp.step());
    CHECK(msp.stopped());
    CHECK(m.msp.iar == 0x1003);
    CHECK(msp.atPreemptionPoint());
    CHECK(msp.instructionsExecuted() == 1);
    CHECK(msp.stopReason().find("XFER 02,00 at 1000 refused by the test control storage processor") == 0);
    const auto checks = m.copyCheckHistory();
    REQUIRE(checks.size() == 1);
    CHECK(checks.front().find("XFER not serviced") != std::string::npos);
}

TEST_CASE("msp: breakpoints halt before the fetch and step past once")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    // Three MVIs, then a jump back to the first.
    const uint8_t bytes[] = {0x3C, 0x01, 0x20, 0x00, 0x3C, 0x02, 0x20, 0x01, 0x3C, 0x03, 0x20, 0x02, 0xF1, 0x00, 0x0F};
    m.write(0x1000, bytes, sizeof bytes);
    m.msp.iar = 0x1000;
    msp.setBreakpoint(0x1004, "second");
    CHECK(msp.step());
    CHECK_FALSE(msp.step());
    CHECK(msp.stopReason() == "breakpoint at 1004 (second)");
    CHECK(m.checkStop() == machine::MachineState::CheckStop::None);
    msp.halt("nothing to run");   // the dispatcher's idle stop is no check
    CHECK(m.checkStop() == machine::MachineState::CheckStop::None);
    msp.haltAtCheck("a check");
    CHECK(m.checkStop() == machine::MachineState::CheckStop::Processor);
    msp.start();
    CHECK(m.readByte(0x2001) == 0);
    msp.start();
    CHECK(msp.step());          // steps past the breakpoint once
    CHECK(m.readByte(0x2001) == 2);
    CHECK(msp.step());
    CHECK(msp.step());          // the jump back
    CHECK(m.msp.iar == 0x1000);
    CHECK(msp.step());
    CHECK_FALSE(msp.step());    // and it breaks again on the loop
    CHECK(msp.instructionsExecuted() == 5);
    CHECK(msp.clearBreakpoint(0x1004));
    CHECK_FALSE(msp.clearBreakpoint(0x1004));
}

TEST_CASE("msp: a protected page is a level 5 interrupt, and an unmapped survivor stops the machine")
{
    machine::MachineState m(64 * 1024, 1024 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    // MVC of 4 bytes whose destination crosses into a protected page.
    const uint8_t bytes[] = {0x0C, 0x03, 0x08, 0x01, 0x30, 0x03};
    m.write(0x1000, bytes, sizeof bytes);
    m.msp.iar = 0x1000;
    m.msp.pactDir = 0x80;
    m.atr[machine::MachineState::kAtrTaskGroup0 + 0] = 0x0010;   // logical 0000-07FF -> real 8000
    m.atr[machine::MachineState::kAtrTaskGroup0 + 1] = machine::MachineState::kAtrProtect;
    m.atr[machine::MachineState::kAtrTaskGroup0 + 6] = 0x0020;   // source page mapped
    for (int i = 0; i < 4; ++i) m.writeByte((0x20 << 11) + 0x000 + i, static_cast<uint8_t>(0xA0 + i));
    CHECK_FALSE(msp.step());
    CHECK(msp.stopped());
    // The operand is resolved for read before the instruction runs, so the
    // violation is reported as a read of the rightmost byte.
    CHECK(msp.stopReason().find("storage protection violation at 0801 (read)") == 0);
    CHECK(m.checkStop() == machine::MachineState::CheckStop::Program);
    // The bytes before the fault were written, the rest were not.
    CHECK(m.readByte(0x8000 + 0x7FE) == 0);
    CHECK(m.readByte(0x8000 + 0x7FF) == 0);
}

TEST_CASE("msp: a privileged operation in an unprivileged program is suppressed and raises a storage exception")
{
    struct Row { const char* name; uint8_t bytes[4]; int length; };
    // L, ST, A and S address 0801 on a protected page: the refusal must come
    // before the operand is touched.
    const Row refused[] = {
        {"LA", {0xC2, 0xA1, 0x12, 0x34}, 4}, {"L", {0x35, 0xA1, 0x08, 0x01}, 4},
        {"ST", {0x34, 0xA2, 0x08, 0x01}, 4}, {"A", {0x36, 0xA0, 0x08, 0x01}, 4},
        {"S", {0x37, 0xA3, 0x08, 0x01}, 4},  {"LPMR", {0xF6, 0x80, 0x80, 0x00}, 3},
        {"LPMR", {0xF6, 0x40, 0x80, 0x00}, 3},   // the privilege check comes before the Q-byte's
    };
    for (const Row& row : refused) {
        CAPTURE(row.name);
        CAPTURE(static_cast<int>(row.bytes[1]));
        machine::MachineState m(64 * 1024);
        monitor::Tracer t;
        RefusingCsp csp(m, t);
        MainStorageProcessor& msp = csp.mainStorage();
        m.write(0x1000, row.bytes, row.length);
        m.msp.iar = 0x1000;
        m.msp.xr1 = 0x5555;
        m.msp.setPmr(machine::MspRegisters::kPmrPdir | 0x01);
        m.msp.setPactPdirBit(true);
        m.atr[machine::MachineState::kAtrTaskGroup0 + 1] = machine::MachineState::kAtrProtect;
        const Instruction insn = msp.decode(0x1000);
        REQUIRE(std::string(insn.mnemonic) == row.name);
        const uint8_t pmr = m.msp.pmr();
        CHECK_FALSE(msp.step());
        CHECK(msp.stopped());
        CHECK(csp.lastCause == StorageExceptionCause::UnprivilegedOperation);
        CHECK(csp.lastProtection == 0x1000);   // the instruction's own address
        CHECK(msp.stopReason().find("while not privileged; task terminated, no other task ready") != std::string::npos);
        CHECK(m.msp.iar == 0x1000);
        CHECK(m.msp.xr1 == 0x5555);
        CHECK(m.msp.pmr() == pmr);
        CHECK(msp.instructionsExecuted() == 0);
    }
}

TEST_CASE("msp: the two-byte register forms need no privilege, and a privileged program may use the PACT forms")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    const uint8_t code[] = {0xC2, 0x01, 0x12, 0x34, 0xC2, 0xA1, 0x56, 0x78};
    m.write(0x1000, code, sizeof code);
    m.msp.iar = 0x1000;
    m.msp.setPmr(0x01);
    REQUIRE(csp.mainStorage().step());
    CHECK(m.msp.xr1 == 0x1234);
    m.msp.setPmr(0x00);
    REQUIRE(csp.mainStorage().step());
    CHECK(m.msp.xr1 == 0x5678);
    CHECK(csp.lastProtection == -1);
}

TEST_CASE("msp: LPMR with a Q-byte other than 00 or 80 is an invalid op code")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    const uint8_t lpmr[] = {0xF6, 0x40, 0x80};
    m.write(0x1000, lpmr, sizeof lpmr);

    m.msp.iar = 0x1000;
    csp.invalidOpcodeCheck = false;
    REQUIRE(msp.step());
    CHECK(csp.lastInvalidResume == 0x1003);
    CHECK(m.msp.iar == 0x1003);
    CHECK(m.msp.pmr() == 0x00);

    m.msp.iar = 0x1000;
    csp.invalidOpcodeCheck = true;
    CHECK_FALSE(msp.step());
    CHECK(msp.stopReason().find("LPMR q=40, treated as an invalid op code at 1000") == 0);
    CHECK(csp.lastProtection == -1);
}

namespace {

// Writes a zoned field whose rightmost byte is at `right`: digits F-zoned,
// the sign in the rightmost zone (D minus, F plus).
void putZoned(machine::MachineState& m, int right, const std::string& digits, bool negative)
{
    const int len = static_cast<int>(digits.size());
    for (int i = 0; i < len; ++i) {
        const uint8_t digit = static_cast<uint8_t>(digits[static_cast<std::size_t>(len - 1 - i)] - '0');
        const uint8_t zone = i == 0 && negative ? 0xD0 : 0xF0;
        m.writeByte(right - i, static_cast<uint8_t>(zone | digit));
    }
}

// The digits of a zoned field, and its sign zone.
std::string zonedDigits(machine::MachineState& m, int right, int len, uint8_t& signZone)
{
    std::string s;
    for (int i = len - 1; i >= 0; --i) s += static_cast<char>('0' + (m.readByte(right - i) & 0x0F));
    signZone = static_cast<uint8_t>(m.readByte(right) & 0xF0);
    return s;
}

struct DecimalCase {
    uint8_t opcode;   // 06 AZ, 07 SZ
    std::string op1;  // 31 digits
    bool neg1;
    std::string op2;  // 16 digits
    bool neg2;
    std::string result;
    uint8_t zone;
    uint8_t psr;      // the status bits AZ/SZ own: high, low, equal, decimal overflow
};

// AZ/SZ with L1 = 31 and L2 = 16, the largest the Q-byte encodes
// (SA21-9436 3-64): Q = FF.  Operand 1 ends at 201E, operand 2 at 210F.
void runDecimal(const DecimalCase& c)
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    const uint8_t code[] = {c.opcode, 0xFF, 0x20, 0x1E, 0x21, 0x0F};
    m.write(0x1000, code, sizeof code);
    putZoned(m, 0x201E, c.op1, c.neg1);
    putZoned(m, 0x210F, c.op2, c.neg2);
    m.msp.iar = 0x1000;
    m.msp.loadPsr(0x00);
    REQUIRE(msp.step());
    uint8_t zone = 0;
    CHECK(zonedDigits(m, 0x201E, 31, zone) == c.result);
    CHECK(zone == c.zone);
    CHECK((m.msp.psr() & 0x0F) == c.psr);
    CHECK(m.msp.arr == 0x201E);
    // Operand 2 is unchanged.
    uint8_t zone2 = 0;
    CHECK(zonedDigits(m, 0x210F, 16, zone2) == c.op2);
}

}  // namespace

TEST_CASE("msp: AZ and SZ are exact over 31-digit operands")
{
    const std::string a = "1234567890123456789012345678901";
    const std::string b = "9876543210987654";
    const std::string bPadded = std::string(15, '0') + b;
    const std::string nines(31, '9');
    const std::string zeros(31, '0');
    const std::string one = std::string(15, '0') + "1";

    SUBCASE("31-digit sum, positive")
    {
        runDecimal({0x06, a, false, b, false, "1234567890123466665555556666555", 0xF0, 0x04});
    }
    SUBCASE("31-digit difference of unlike signs is a larger negative")
    {
        runDecimal({0x07, a, true, b, false, "1234567890123466665555556666555", 0xD0, 0x02});
    }
    SUBCASE("unlike signs take the sign of the larger magnitude")
    {
        runDecimal({0x06, std::string(30, '0') + "5", false, b, true, std::string(15, '0') + "9876543210987649", 0xD0,
                    0x02});
    }
    SUBCASE("a carry out of the 31st digit is decimal overflow; the status follows the stored result")
    {
        runDecimal({0x06, nines, false, one, false, zeros, 0xF0, 0x08 | 0x01});
    }
    SUBCASE("a negative sum that is zero as stored is plus zero")
    {
        runDecimal({0x06, nines, true, one, true, zeros, 0xF0, 0x08 | 0x01});
    }
    SUBCASE("overflow that leaves digits keeps the sign")
    {
        runDecimal({0x06, nines, true, std::string(15, '0') + "2", true, std::string(30, '0') + "1", 0xD0, 0x08 | 0x02});
    }
    SUBCASE("a zero result is positive and Equal, even from two minus operands")
    {
        runDecimal({0x07, bPadded, true, b, true, zeros, 0xF0, 0x01});
    }
    SUBCASE("minus zero plus minus zero is plus zero")
    {
        runDecimal({0x06, zeros, true, std::string(16, '0'), true, zeros, 0xF0, 0x01});
    }
}

TEST_CASE("msp: decimal overflow stays on until it is tested")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    // AZ, SZ and ZAZ on one-digit fields that do not overflow, then JC on
    // decimal overflow (condition true) over nothing.
    const uint8_t code[] = {
        0x06, 0x00, 0x20, 0x00, 0x20, 0x01,
        0x07, 0x00, 0x20, 0x00, 0x20, 0x01,
        0x04, 0x00, 0x20, 0x00, 0x20, 0x01,
        0xF2, 0x88, 0x00,
    };
    m.write(0x1000, code, sizeof code);
    m.writeByte(0x2000, 0xF1);
    m.writeByte(0x2001, 0xF2);
    m.msp.iar = 0x1000;
    m.msp.loadPsr(0x09);                    // decimal overflow and Equal
    for (int i = 0; i < 3; ++i) {
        CAPTURE(i);
        REQUIRE(msp.step());
        CHECK(m.msp.psr() == 0x0C);         // the result is positive; overflow is still on
    }
    REQUIRE(msp.step());
    CHECK(m.msp.psr() == 0x04);             // the test turned it off
}

TEST_CASE("msp: a B zone is minus, as a D zone is, and a zero moved by ZAZ is plus")
{
    struct Case { uint8_t opcode, op1, op2, result, psr; };
    const Case cases[] = {
        {0x04, 0xF0, 0xB5, 0xD5, 0x02},   // ZAZ -5
        {0x04, 0xF0, 0xD5, 0xD5, 0x02},
        {0x04, 0xF9, 0xD0, 0xF0, 0x01},   // ZAZ -0 = +0
        {0x04, 0xF9, 0xB0, 0xF0, 0x01},
        {0x04, 0xF0, 0xA5, 0xF5, 0x04},   // any other zone is plus
        {0x06, 0xF7, 0xB5, 0xF2, 0x04},   // AZ 7 + -5
        {0x06, 0xB7, 0xF5, 0xD2, 0x02},   // AZ -7 + 5
        {0x07, 0xF2, 0xB5, 0xF7, 0x04},   // SZ 2 - -5
    };
    for (const Case& c : cases) {
        CAPTURE(c.opcode); CAPTURE(c.op1); CAPTURE(c.op2);
        machine::MachineState m(64 * 1024);
        monitor::Tracer t;
        RefusingCsp csp(m, t);
        const uint8_t code[] = {c.opcode, 0x00, 0x20, 0x00, 0x21, 0x00};
        m.write(0x1000, code, sizeof code);
        m.writeByte(0x2000, c.op1);
        m.writeByte(0x2100, c.op2);
        m.msp.iar = 0x1000;
        REQUIRE(csp.mainStorage().step());
        CHECK(m.readByte(0x2000) == c.result);
        CHECK(m.msp.psr() == c.psr);
    }
}

TEST_CASE("msp: ED finds a zero operand 2 only when Equal was on or the rightmost mask byte is 20")
{
    struct Case { std::vector<uint8_t> mask, digits; uint8_t before; std::vector<uint8_t> result; uint8_t psr; };
    const Case cases[] = {
        // The manual's three conditions (3-24): the status is operand 2's.
        {{0x20, 0x6B, 0x20}, {0xF0, 0xD0}, 0x04, {0xF0, 0x6B, 0xF0}, 0x01},   // rightmost 20
        {{0x20, 0x6B}, {0xF0}, 0x01, {0xF0, 0x6B}, 0x01},                     // Equal was on
        {{0x20, 0x6B}, {0xF3}, 0x02, {0xF3, 0x6B}, 0x04},                     // not zero
        {{0x20, 0x20}, {0xF1, 0xD0}, 0x01, {0xF1, 0xF0}, 0x02},
        {{0x20, 0x20}, {0xF1, 0xB0}, 0x01, {0xF1, 0xF0}, 0x02},               // a B zone is minus too
        // Outside them: Equal stays off, and the sign decides.
        {{0x20, 0x6B}, {0xF0}, 0x02, {0xF0, 0x6B}, 0x04},
        // No hex 20 at all.
        {{0x6B, 0x6B}, {0xF0}, 0x01, {0x6B, 0x6B}, 0x01},
        {{0x6B, 0x6B}, {0xF0}, 0x02, {0x6B, 0x6B}, 0x04},
        // The other indicators are not affected.
        {{0x20}, {0xF0}, 0x38 | 0x04, {0xF0}, 0x38 | 0x01},
    };
    for (std::size_t n = 0; n < std::size(cases); ++n) {
        CAPTURE(n);
        const Case& c = cases[n];
        machine::MachineState m(64 * 1024);
        monitor::Tracer t;
        RefusingCsp csp(m, t);
        const uint8_t last1 = static_cast<uint8_t>(c.mask.size() - 1), last2 = static_cast<uint8_t>(c.digits.size() - 1);
        const uint8_t code[] = {0x0A, last1, 0x20, last1, 0x21, last2};
        m.write(0x1000, code, sizeof code);
        m.write(0x2000, c.mask.data(), static_cast<int>(c.mask.size()));
        m.write(0x2100, c.digits.data(), static_cast<int>(c.digits.size()));
        m.msp.iar = 0x1000;
        m.msp.loadPsr(c.before);
        REQUIRE(csp.mainStorage().step());
        for (std::size_t i = 0; i < c.result.size(); ++i)
            CHECK(m.readByte(static_cast<int>(0x2000 + i)) == c.result[i]);
        CHECK(m.msp.psr() == c.psr);
    }
}

TEST_CASE("msp: LA with Q=00 loads XR2, and L with Q=00 loads nothing")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();
    const uint8_t code[] = {
        0xC2, 0x00, 0x12, 0x34,             // LA 1234
        0xD2, 0x00, 0x05,                   // LA 05(XR1)
        0x35, 0x00, 0x20, 0x01,             // L  2001
    };
    m.write(0x1000, code, sizeof code);
    m.writeHalf(0x2000, 0xBEEF);
    m.msp.iar = 0x1000;
    m.msp.xr1 = 0x4000;
    m.msp.xr2 = 0x5555;
    REQUIRE(msp.step());
    CHECK(m.msp.xr2 == 0x1234);
    REQUIRE(msp.step());
    CHECK(m.msp.xr2 == 0x4005);
    REQUIRE(msp.step());
    CHECK(m.msp.xr2 == 0x4005);
    CHECK(m.msp.xr1 == 0x4000);
}

TEST_CASE("msp: ST, A and S with Q=00 change neither storage, registers nor the PSR")
{
    for (const uint8_t opcode : {uint8_t{0x34}, uint8_t{0x36}, uint8_t{0x37}}) {
        CAPTURE(static_cast<int>(opcode));
        for (const uint8_t before : {uint8_t{0x01}, uint8_t{0x02}, uint8_t{0x04}}) {
            machine::MachineState m(64 * 1024);
            monitor::Tracer t;
            RefusingCsp csp(m, t);
            const uint8_t code[] = {opcode, 0x00, 0x20, 0x01};
            m.write(0x1000, code, sizeof code);
            m.writeHalf(0x2000, 0x0002);
            m.msp.iar = 0x1000;
            m.msp.xr1 = 0x1234;
            m.msp.loadPsr(before);
            const uint8_t psr = m.msp.psr();
            REQUIRE(csp.mainStorage().step());
            CHECK(m.readHalf(0x2000) == 0x0002);
            CHECK(m.msp.xr1 == 0x1234);
            CHECK(m.msp.psr() == psr);
            CHECK(m.msp.iar == 0x1004);
        }
    }
}

TEST_CASE("msp: the IAR as an operand of ST, A and S is the next instruction's address")
{
    for (const uint8_t q : {uint8_t{0x10}, uint8_t{0x20}, uint8_t{0x40}, uint8_t{0xA3}}) {
        CAPTURE(static_cast<int>(q));
        machine::MachineState m(64 * 1024);
        monitor::Tracer t;
        RefusingCsp csp(m, t);
        MainStorageProcessor& msp = csp.mainStorage();
        // A four-byte and a three-byte ST, so the length matters.
        const uint8_t store[] = {0x34, q, 0x20, 0x01, 0x74, q, 0x05};
        const uint8_t add[] = {0x36, q, 0x20, 0x11};
        const uint8_t subtract[] = {0x37, q, 0x20, 0x11};
        m.write(0x1000, store, sizeof store);
        m.write(0x1100, add, sizeof add);
        m.write(0x1200, subtract, sizeof subtract);
        m.writeHalf(0x2010, 0x0003);
        m.msp.xr1 = 0x2000;
        m.msp.iar = 0x1000;
        REQUIRE(msp.step());
        REQUIRE(msp.step());
        CHECK(m.readHalf(0x2000) == 0x1004);
        CHECK(m.readHalf(0x2004) == 0x1007);
        m.msp.iar = 0x1100;
        REQUIRE(msp.step());
        CHECK(m.msp.iar == 0x1107);
        m.msp.iar = 0x1200;
        REQUIRE(msp.step());
        CHECK(m.msp.iar == 0x1201);
    }
}

TEST_CASE("msp: a storage fault inside an SVC or XFER stops the processor and names the call")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    MainStorageProcessor& msp = csp.mainStorage();

    SUBCASE("SVC")
    {
        csp.acceptSvc = true;
        csp.faultDuringService = true;
        const uint8_t bytes[] = {0xF4, 0x00, 0x0F, 0x31, 0x35, 0x00};
        m.write(0x1000, bytes, sizeof bytes);
        m.msp.iar = 0x1000;
        CHECK_FALSE(msp.step());
        CHECK(msp.stopped());
        CHECK(msp.stopReason().find("SVC 0F at 1000: the test control storage processor faulted while servicing it: "
                                    "guest access 100000+1 outside") == 0);
        CHECK_FALSE(m.faulted());
    }
    SUBCASE("XFER")
    {
        csp.faultDuringService = true;
        const uint8_t bytes[] = {0xF5, 0x01, 0x02};
        m.write(0x1000, bytes, sizeof bytes);
        m.msp.iar = 0x1000;
        CHECK_FALSE(msp.step());
        CHECK(msp.stopped());
        CHECK(msp.stopReason().find("XFER 01,02 at 1000: the test control storage processor faulted while servicing "
                                    "it") == 0);
    }
    SUBCASE("a clean service continues")
    {
        csp.acceptSvc = true;
        const uint8_t bytes[] = {0xF4, 0x00, 0x0F, 0x31, 0x35, 0x00};
        m.write(0x1000, bytes, sizeof bytes);
        m.msp.iar = 0x1000;
        CHECK(msp.step());
        CHECK_FALSE(msp.stopped());
    }
}

TEST_CASE("msp: decode keeps every encoded byte and the operation without allocating")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    RefusingCsp csp(m, t);
    const uint8_t bytes[] = {0xF4, 0x00, 0x50, 0x0A, 0x40, 0x00, 0x06, 0xFF, 0x20, 0x1E, 0x21, 0x0F};
    m.write(0x1000, bytes, sizeof bytes);
    Instruction svc = csp.mainStorage().decode(0x1000);
    CHECK(svc.operation == Operation::SVC);
    CHECK(svc.rawLength() == 6);
    CHECK(svc.raw[2] == 0x50);
    CHECK(svc.raw[5] == 0x00);
    Instruction az = csp.mainStorage().decode(0x1006);
    CHECK(az.operation == Operation::AZ);
    CHECK(std::string(az.mnemonic) == "AZ");
    for (int op = 0; op < 256; ++op) {
        const Operation o = InstructionSet::operation(static_cast<uint8_t>(op));
        CHECK((InstructionSet::mnemonic(static_cast<uint8_t>(op)) == nullptr) == (o == Operation::Invalid));
        CHECK(InstructionSet::length(static_cast<uint8_t>(op), 0x50) <= InstructionSet::kMaxLength);
    }
}
