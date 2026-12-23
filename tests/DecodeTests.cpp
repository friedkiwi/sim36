// The instruction decoder over synthetic bytes: every one of the 256 op codes
// against the length model of SA21-9436 chapter 3, the assigned-operation
// table, and a hand-assembled stream walked instruction by instruction the way
// the disassembler walks storage.  No volume is needed: the bytes are built
// here from the manual's encoding rules.
#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/IControlStorageProcessor.h"
#include "Processors/ControlStorage/SvcTable.h"
#include "Processors/InstructionSet.h"
#include "Processors/MainStorageProcessor.h"

using namespace sim36;
using namespace sim36::processors;

namespace {

// A control storage processor that services nothing: decoding never calls it.
class InertCsp : public controlstorage::IControlStorageProcessor {
public:
    InertCsp(machine::MachineState& m, monitor::Tracer& t) : msp_(m, *this, t) {}
    std::string modelName() const override { return "decode-test"; }
    MainStorageProcessor& mainStorage() override { return msp_; }
    void bringUpControlProcessor() override {}
    void iplMainProcessor() override {}
    void controlStorageTerminate() override {}
    controlstorage::DispatchClass classify(uint8_t) const override { return controlstorage::DispatchClass::Immediate; }
    bool isImplemented(uint8_t) const override { return false; }
    bool svc(controlstorage::SvcRequest&) override { return false; }
    std::string lastRefusal() const override { return "decode test"; }
    bool raiseStorageProtection(uint16_t, bool, StorageExceptionCause) override { return false; }
    bool consumeInvalidOpcodeCheck(uint16_t) override { return false; }
    bool extendedControlStore(uint8_t, uint8_t, uint16_t) override { return false; }
    controlstorage::ITransientArea& transients() override { return transients_; }

private:
    class T : public controlstorage::ITransientArea {
    public:
        bool busy() const override { return false; }
        int queueDepth() const override { return 0; }
        bool schedule(uint8_t, uint8_t, uint8_t, int, int, int, int) override { return true; }
        bool setNotBusy() override { return true; }
    } transients_;
    MainStorageProcessor msp_;
};

// Operand bytes per addressing mode: direct is a two-byte address, the
// index-register forms a one-byte displacement, mode 3 is absent.
int width(int mode) { return mode == 0 ? 2 : mode == 3 ? 0 : 1; }

// The machine operations, by form, as SA21-9436 lists them.
const std::set<int> kTwoAddress = {0x4, 0x6, 0x7, 0x8, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF};
const std::set<int> kOneAddress = {0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF};
const std::set<int> kNoAddress = {0x0, 0x2};                       // C0/D0/E0 BC, C2/D2/E2 LA
const std::set<int> kControl = {0x0, 0x1, 0x2, 0x4, 0x5, 0x6, 0xC};  // F0 F1 F2 F4 F5 F6 FC

}  // namespace

TEST_CASE("decode: every op code's length follows from its high nibble")
{
    for (int op = 0; op < 256; ++op) {
        CAPTURE(op);
        const auto opcode = static_cast<uint8_t>(op);
        const int m1 = (op >> 6) & 3, m2 = (op >> 4) & 3;
        int want = (m1 == 3 && m2 == 3) ? 3 : 2 + width(m1) + width(m2);
        CHECK(InstructionSet::length(opcode) == want);
        int w1 = -1, w2 = -1;
        InstructionSet::operandWidths(opcode, w1, w2);
        CHECK(2 + w1 + w2 == want);
    }
}

TEST_CASE("decode: the assigned op codes are exactly the manual's table")
{
    int assigned = 0;
    for (int op = 0; op < 256; ++op) {
        CAPTURE(op);
        const auto opcode = static_cast<uint8_t>(op);
        const int m1 = (op >> 6) & 3, m2 = (op >> 4) & 3, low = op & 0xF;
        bool want;
        if (m1 == 3 && m2 == 3) want = kControl.count(low) != 0;
        else if (m1 != 3 && m2 != 3) want = kTwoAddress.count(low) != 0;
        else if (m1 != 3) want = kOneAddress.count(low) != 0;
        else want = kNoAddress.count(low) != 0;
        CHECK((InstructionSet::mnemonic(opcode) != nullptr) == want);
        if (want) ++assigned;
    }
    // 9 two-address mode pairs x 10, 3 one-address x 12, 3 BC/LA x 2, 7 control.
    CHECK(assigned == 90 + 36 + 6 + 7);
    CHECK(std::string(InstructionSet::mnemonic(0xF4)) == "SVC");
    CHECK(std::string(InstructionSet::mnemonic(0xFC)) == "SVC");
    CHECK(std::string(InstructionSet::mnemonic(0xF1)) == "JC");
    CHECK(std::string(InstructionSet::mnemonic(0xF2)) == "JC");
    CHECK(std::string(InstructionSet::mnemonic(0x3F)) == "SLI");
}

TEST_CASE("decode: SVC length comes from the R-byte's inline parameters")
{
    for (int r = 0; r < 256; ++r) {
        CAPTURE(r);
        const int inl = controlstorage::SvcTable::inlineParameters(static_cast<uint8_t>(r));
        CHECK(InstructionSet::length(InstructionSet::kSvcOpcode, r) == 3 + inl);
        CHECK(InstructionSet::length(InstructionSet::kSvcOpcodeAlt, r) == 3 + inl);
    }
}

TEST_CASE("decode: a hand-assembled stream decodes instruction by instruction")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    InertCsp csp(m, t);
    struct Want { std::vector<uint8_t> bytes; std::string text; };
    // One instruction of every form, assembled from the encoding rules.
    const std::vector<Want> stream = {
        {{0x0C, 0x03, 0x20, 0x00, 0x30, 0x00}, "MVC    q=03 $2000, $3000"},     // direct, direct
        {{0x1C, 0x01, 0x10, 0x40, 0x00}, "MVC    q=01 $1040, 00(XR1)"},          // direct, XR1
        {{0xAD, 0x02, 0x05, 0x06}, "CLC    q=02 05(XR2), 06(XR2)"},              // XR2, XR2
        {{0x5E, 0x03, 0x00, 0x10}, "ALC    q=03 00(XR1), 10(XR1)"},              // XR1, XR1
        {{0x3C, 0x40, 0x12, 0x34}, "MVI    q=40 $1234"},                         // one-address direct
        {{0x75, 0x01, 0x08}, "L      q=01 08(XR1)"},                             // one-address XR1
        {{0xB4, 0x02, 0x0A}, "ST     q=02 0A(XR2)"},                             // one-address XR2
        {{0xC2, 0x10, 0x17, 0x69}, "LA     q=10 $1769"},                         // LA direct
        {{0xD0, 0x87, 0x20}, "BC     q=87 20(XR1)"},                             // BC XR1
        {{0xF2, 0x81, 0x07}, "JC     q=81 07(ARR)"},                             // JC forward
        {{0xF1, 0x81, 0x07}, "JC     q=81 07(ARR)"},                             // JC backward
        {{0xF4, 0x00, 0x0F, 0x20, 0x47, 0x00}, "SVC    q=00 0F(ARR)"},           // SVC, three inline bytes
        {{0xFC, 0x00, 0x05}, "SVC    q=00 05(ARR)"},                             // the 5.1 SVC form, none
        {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, ".byte   0x00 0x00 0x00 0x00 0x00 0x00"},  // unassigned
    };
    int at = 0x1000;
    for (const Want& w : stream) {
        m.write(at, w.bytes.data(), static_cast<int>(w.bytes.size()));
        at += static_cast<int>(w.bytes.size());
    }
    int pc = 0x1000;
    for (const Want& w : stream) {
        CAPTURE(w.text);
        Instruction insn = csp.mainStorage().decode(pc);
        CHECK(insn.address == pc);
        CHECK(insn.length == static_cast<int>(w.bytes.size()));
        CHECK(std::vector<uint8_t>(insn.raw.begin(), insn.raw.begin() + insn.rawLength()) == w.bytes);
        CHECK(insn.toString() == w.text);
        pc += insn.length;
    }
    CHECK(pc == at);
}

TEST_CASE("decode: operands are read big-endian and an invalid op code keeps its bytes")
{
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    InertCsp csp(m, t);
    const uint8_t bytes[] = {0x0C, 0xFF, 0xAB, 0xCD, 0x01, 0x02, 0x33, 0x00, 0x11, 0x22};
    m.write(0x2000, bytes, sizeof bytes);
    Instruction mvc = csp.mainStorage().decode(0x2000);
    REQUIRE(mvc.operand1.has_value());
    REQUIRE(mvc.operand2.has_value());
    CHECK(*mvc.operand1 == 0xABCD);
    CHECK(*mvc.operand2 == 0x0102);
    CHECK(mvc.q == 0xFF);
    // 33 is a one-address direct form with low nibble 3, which is unassigned.
    Instruction bad = csp.mainStorage().decode(0x2006);
    CHECK_FALSE(bad.valid());
    CHECK(bad.length == 4);
    CHECK(bad.toString() == ".byte   0x33 0x00 0x11 0x22");
}
