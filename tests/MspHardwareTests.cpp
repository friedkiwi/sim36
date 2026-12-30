// The MSP's hardware surfaces, each tested from the rule it implements with
// small synthetic programs on a bare machine.  The rule ids are those of the
// research notes MspHardwareControl.h cites.  No IBM bytes.
#include <doctest/doctest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/InstructionSet.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/MspHardwareControl.h"
#include "Processors/MspServiceHost.h"

using namespace sim36;
using namespace sim36::processors;
using HW = MspHardwareControl;

namespace {

// A control processor that counts what reaches it.  With the surfaces off it
// answers the bool forms; with them on it receives hardware stops.
class Host : public MspServiceHost {
public:
    std::string modelName() const override { return "test"; }
    controlstorage::DispatchClass classify(uint8_t) const override { return controlstorage::DispatchClass::Immediate; }
    bool svc(controlstorage::SvcRequest&) override { ++svcCalls; return acceptSvc; }
    std::string lastRefusal() const override { return "refused by the test"; }
    bool raiseStorageProtection(uint16_t, bool, StorageExceptionCause) override { ++protectionCalls; return false; }
    bool consumeInvalidOpcodeCheck(uint16_t) override { ++invalidCalls; return true; }
    bool extendedControlStore(uint8_t, uint8_t, uint16_t) override { ++xferCalls; return true; }
    MspEventOutcome onHardwareStop(MspStopCause cause) override
    {
        stops.push_back(cause);
        return hardwareOutcome;
    }
    bool acceptSvc = true;
    int svcCalls = 0, protectionCalls = 0, invalidCalls = 0, xferCalls = 0;
    std::vector<MspStopCause> stops;
    MspEventOutcome hardwareOutcome = MspEventOutcome::Level5Pending;
};

// A host that defers from a native-mode call, which the MSP cannot honour.
class DeferringHost : public Host {
public:
    MspEventOutcome onSupervisorCall(controlstorage::SvcRequest&) override { return MspEventOutcome::Level5Pending; }
};

struct Rig {
    machine::MachineState m{256 * 1024};
    monitor::Tracer t;
    Host host;
    MainStorageProcessor msp{m, host, t};
    MspHardwareControl* hw = nullptr;

    explicit Rig(bool hardware = true, MspCardGeneration g = MspCardGeneration::PreStage3)
    {
        msp.reset();
        if (hardware) hw = &msp.enableHardwareSurfaces(g);
    }
    void load(int at, const std::vector<uint8_t>& bytes)
    {
        for (std::size_t i = 0; i < bytes.size(); ++i) m.writeByte(at + static_cast<int>(i), bytes[i]);
    }
    // Start at an address with the hardware's start, or plainly.
    void startAt(uint16_t iar)
    {
        m.msp.iar = iar;
        if (hw != nullptr) hw->startMsp();
        else msp.start();
    }
    int run(int limit = 100)
    {
        int n = 0;
        while (n < limit && msp.step()) ++n;
        return n;
    }
};

constexpr uint8_t kSvc = 0xF4, kXfer = 0xF5, kLpmr = 0xF6, kJcForward = 0xF2, kBcDirect = 0xC0, kLaDirect = 0xC2,
                  kMviDirect = 0x3C, kTbnDirect = 0x38, kLDirect = 0x35;

}  // namespace

TEST_CASE("msp hardware: off by default, and the native path keeps its answers")
{
    Rig r(false);
    CHECK_FALSE(r.msp.hardwareSurfaces());
    CHECK(r.msp.hardware() == nullptr);
    CHECK(r.msp.taskAtrBase() == machine::MachineState::kAtrTaskGroup0);
    r.load(0x1000, {kSvc, 0x00, 0x00});
    r.startAt(0x1000);
    r.host.acceptSvc = false;
    CHECK_FALSE(r.msp.step());
    CHECK(r.host.svcCalls == 1);
    CHECK(r.msp.stopReason().find("refused by the test control storage processor") != std::string::npos);
    CHECK(r.host.stops.empty());
}

TEST_CASE("msp hardware: a native-mode deferral without the surfaces stops and says so")
{
    machine::MachineState m(256 * 1024);
    monitor::Tracer t;
    DeferringHost host;
    MainStorageProcessor msp(m, host, t);
    msp.reset();
    m.writeByte(0x1000, kSvc);
    m.msp.iar = 0x1000;
    msp.start();
    CHECK_FALSE(msp.step());
    CHECK(msp.stopReason().find("hardware surfaces are off") != std::string::npos);
}

TEST_CASE("msp hardware: reset values per card generation (C-01, SB0 10-554)")
{
    Rig pre(true, MspCardGeneration::PreStage3);
    pre.m.msp.loadPsr(0x02);
    pre.hw->writeRegister(HW::kRegSb4, 0x10);
    pre.hw->resetMsp();
    CHECK(pre.msp.stopped());
    CHECK(pre.hw->readRegister(HW::kRegSb0Sb1) == 0x2B);
    CHECK(pre.hw->readRegister(HW::kRegSb2) == 0x08);
    CHECK(pre.hw->readRegister(HW::kRegSb6) == 0x00);
    CHECK(pre.hw->readRegister(HW::kRegSb4) == 0x00);
    CHECK(pre.hw->readRegister(HW::kRegPsr) == 0x01);

    Rig s3(true, MspCardGeneration::Stage3);
    s3.hw->resetMsp();
    CHECK(s3.hw->readRegister(HW::kRegSb0Sb1) == 0x60);
    CHECK((s3.hw->readRegister(HW::kRegSb2) & 0xA2) == 0x00);
    CHECK(s3.hw->readRegister(HW::kRegSb6) == 0x14);
    CHECK(s3.hw->readRegister(HW::kRegOpLsr) == 0xFF);
    CHECK(s3.hw->readRegister(HW::kRegQLsr) == 0xFF);
    CHECK(s3.hw->readRegister(HW::kRegPsr) == 0x01);
}

TEST_CASE("msp hardware: a 2-byte write at the CMR's even address sets the CMR from the low byte (18.8)")
{
    Rig r;
    // The IOCH sets its mode with LI r0.low,3E; LI r1.low,01; WMPR2 r1,(r0)-1
    // while r1.high still holds a main storage address byte.  The low byte
    // must reach the CMR: translated, ATR group C0.
    r.hw->writeRegister(HW::kRegCmr, 0x00);
    r.hw->writeRegisterPair(HW::kRegCmr, 0x0C01);
    CHECK(r.hw->readRegister(HW::kRegCmr) == 0x01);
    CHECK((r.hw->readRegisterPair(HW::kRegCmr) & 0xFF) == 0x01);
}

TEST_CASE("msp hardware: a 2-byte write at the CMR or the PMR leaves the other one alone (18.4)")
{
    // DSKT01's I/O code sets the CMR with a WMPR2 whose high byte is a left
    // over address byte, and starts the MSP again without setting the PMR.
    // The MSP program's PDIR must still be 80: its LA q=A1 of a direct
    // operand takes the high address byte from there (SA21-9436 3-31).
    Rig r;
    r.hw->writeRegister(HW::kRegPmr, 0x1E);
    for (const uint16_t address : {uint16_t{0x3E}, uint16_t{0x13E}}) {
        for (const uint16_t value : {uint16_t{0x0C01}, uint16_t{0x0001}}) {
            r.hw->writeRegisterPair(address, value);
            CHECK(r.hw->readRegister(HW::kRegCmr) == 0x01);
            CHECK(r.hw->readRegister(HW::kRegPmr) == 0x1E);
            CHECK(r.hw->readRegister(0xA0) == 0x80);
        }
    }
    r.hw->writeRegisterPair(HW::kRegPmr, 0x0402);
    CHECK(r.hw->readRegister(HW::kRegPmr) == 0x02);
    CHECK(r.hw->readRegister(HW::kRegCmr) == 0x01);
}

TEST_CASE("msp hardware: the register space (R-03, R-04, R-07, R-08, R-09, R-10, R-12)")
{
    Rig r;
    // R-03: a pair is (a, a-1), high byte at the odd address.
    r.m.msp.iar = 0x1234;
    CHECK(r.hw->readRegister(0x65) == 0x12);
    CHECK(r.hw->readRegister(0x64) == 0x34);
    CHECK(r.hw->readRegisterPair(0x65) == 0x1234);
    r.hw->writeRegisterPair(HW::kRegXr1, 0xBEEF);
    CHECK(r.m.msp.xr1 == 0xBEEF);
    r.hw->writeRegister(0x70, 0x55);
    CHECK(r.m.msp.wr[4] == 0x0055);
    // In 60-7F the even byte's address names the same pair (18.4).
    CHECK(r.hw->readRegisterPair(0x64) == 0x1234);
    r.hw->writeRegisterPair(0x6C, 0x5A3C);
    CHECK(r.m.msp.arr == 0x5A3C);
    CHECK(r.m.msp.xr2 == 0x0000);
    // A 2-byte access to a PACT register (A0-A7) is that one register: the
    // low byte is written, and it reads back with high byte 00 (18.4).
    r.hw->writeRegisterPair(0xA2, 0x1281);
    CHECK(r.m.msp.pactXr2 == 0x81);
    CHECK(r.hw->readRegisterPair(0xA2) == 0x0081);
    CHECK(r.m.msp.pactXr1 == 0x00);
    r.hw->writeRegisterPair(0xA2, 0x0000);
    // Outside 60-7F an odd address is still the pair (a, a-1).
    r.hw->writeRegisterPair(0x3B, 0x0102);
    CHECK(r.hw->readRegister(0x3B) == 0x01);
    CHECK(r.hw->readRegister(0x3A) == 0x02);
    CHECK(r.hw->readRegisterPair(0x3B) == 0x0102);
    // An even address names the aligned pair (a+1, a) everywhere (18.8):
    // the high byte goes to the odd address, the low byte to a itself.
    r.hw->writeRegisterPair(0x3A, 0x0304);
    CHECK(r.hw->readRegister(0x3B) == 0x03);
    CHECK(r.hw->readRegister(0x3A) == 0x04);
    CHECK(r.hw->readRegisterPair(0x3A) == 0x0304);
    CHECK(r.hw->readRegister(0x39) == 0x00);
    // R-04: a 2-byte access at an ATR address is the whole ATR.
    r.hw->writeRegisterPair(0xC3, 0x0123);
    CHECK(r.m.atr[0x43] == 0x0123);
    CHECK(r.hw->readRegister(0xC3) == 0x23);
    // A0-A7 are the PACT bytes, not ATRs.
    r.hw->writeRegister(0xA3, 0x80);
    CHECK(r.m.msp.pactIar == 0x80);
    // R-07: PMR 08 is PIAR bit 80.
    CHECK((r.hw->readRegister(HW::kRegPmr) & 0x08) != 0);
    // R-08: CMR 01 and PCSP 80 are one bit, written from either side.
    r.hw->writeRegister(0xA7, 0x80);
    CHECK((r.hw->readRegister(HW::kRegCmr) & 0x01) == 0x01);
    r.hw->writeRegister(HW::kRegCmr, 0x02);
    CHECK((r.hw->readRegister(0xA7) & 0x80) == 0x00);
    // 37 senses ACR1 without bits 07 (18.4).
    r.hw->writeRegister(0x3A, 0xC7);
    CHECK(r.hw->readRegister(0x37) == 0xC0);
    r.hw->writeRegister(0x3A, 0x00);
    // The CMR holds three bits (18.4).
    r.hw->writeRegister(HW::kRegCmr, 0xFF);
    CHECK(r.hw->readRegister(HW::kRegCmr) == 0x07);
    r.hw->writeRegister(HW::kRegCmr, 0x00);
    // R-09: 20/10/08 load as given; 01 on forces 04 and 02 off; 80/40 read 0.
    // Only the loaded 04 and 01 decide the condition: neither gives 02.
    r.hw->writeRegister(HW::kRegPsr, 0xFF);
    CHECK(r.hw->readRegister(HW::kRegPsr) == 0x39);
    r.hw->writeRegister(HW::kRegPsr, 0x10);
    CHECK(r.hw->readRegister(HW::kRegPsr) == 0x12);
    r.hw->writeRegister(HW::kRegPsr, 0x00);
    CHECK(r.hw->readRegister(HW::kRegPsr) == 0x02);
    r.hw->writeRegister(HW::kRegPsr, 0x06);
    CHECK(r.hw->readRegister(HW::kRegPsr) == 0x04);
    r.hw->writeRegister(HW::kRegPsr, 0x3C);
    CHECK(r.hw->readRegister(HW::kRegPsr) == 0x3C);
    r.hw->writeRegister(HW::kRegPsr, 0x43);
    CHECK(r.hw->readRegister(HW::kRegPsr) == 0x01);
    // The native model's own load is unchanged: 00 still loads as 04.
    CHECK(machine::MspRegisters::normalisedPsr(0x00) == 0x04);
    // BMR always reads 00; an undocumented address keeps what was written.
    r.hw->writeRegister(HW::kRegBmr, 0x77);
    CHECK(r.hw->readRegister(HW::kRegBmr) == 0x00);
    r.hw->writeRegister(0x30, 0x5A);
    CHECK(r.hw->readRegister(0x30) == 0x5A);
    // R-12: 100-1FF fold onto 00-FF while SB7 04 is off.
    r.hw->writeRegisterPair(0x165, 0x4321);
    CHECK(r.m.msp.iar == 0x4321);
    // With SB7 04, 100-17F are their own ATRs, and 180-1FF are undocumented.
    r.hw->writeRegister(HW::kRegSb7, HW::kSb7ExtendedRegisters);
    r.hw->writeRegisterPair(0x143, 0x0042);
    CHECK(r.hw->readRegisterPair(0x143) == 0x0042);
    CHECK(r.m.atr[0x43] == 0x0123);
    r.hw->writeRegister(0x1C3, 0x77);
    CHECK(r.hw->readRegister(0x1C3) == 0x77);
    CHECK(r.m.atr[0x43] == 0x0123);
    // SB2 02 reads on whenever SB4 or SB5 is not zero; SB6 20 resets them.
    r.hw->writeRegister(HW::kRegSb5, 0x01);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2MspCheck) != 0);
    r.hw->writeRegister(HW::kRegSb6, HW::kSb6CheckReset);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2MspCheck) == 0);
    // SB6 keeps neither the check reset bit nor 02 (18.4).
    r.hw->writeRegister(HW::kRegSb6, 0xFE);
    CHECK(r.hw->readRegister(HW::kRegSb6) == 0xDC);
    r.hw->writeRegister(HW::kRegSb6, 0x00);
    CHECK(r.hw->readRegister(HW::kRegSb6) == 0x00);
}

TEST_CASE("msp hardware: an SVC stops the MSP with OP/Q/R latched and level 5 requested (I-01, I-03)")
{
    Rig r;
    r.hw->setLevelFiveMicrosPerInstruction(4.0);
    std::vector<double> delays;
    r.hw->setLevelFiveListener([&](MspStopCause, double d) { delays.push_back(d); });
    // Two jumps that land on the next instruction, then SVC Q=12 R=00.
    r.load(0x1000, {kJcForward, 0x00, 0x00, kJcForward, 0x00, 0x00, kSvc, 0x12, 0x00});
    r.startAt(0x1000);
    CHECK(r.run() == 2);
    CHECK(r.msp.stopped());
    CHECK(r.host.svcCalls == 0);
    REQUIRE(r.host.stops.size() == 1);
    CHECK(r.host.stops[0] == MspStopCause::SupervisorCall);
    CHECK(r.m.msp.iar == 0x1009);   // past F4 Q R; the CSP steps over any inline bytes
    CHECK(r.hw->readRegister(HW::kRegOpLsr) == kSvc);
    CHECK(r.hw->readRegister(HW::kRegQLsr) == 0x12);
    CHECK(r.hw->readRegister(HW::kRegLcrr) == 0x00);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2Invalid) != 0);
    CHECK(r.hw->readRegister(HW::kRegSb0Sb1) == 0x3E);   // alternate mode, pre-Stage 3
    CHECK(r.hw->latch().instructionIar == 0x1006);
    CHECK(r.hw->levelFiveRequest());
    REQUIRE(delays.size() == 1);
    CHECK(delays[0] == doctest::Approx(12.0));           // three instructions since the start x 4 us
    CHECK(r.hw->levelFiveDelayMicros() == doctest::Approx(12.0));
    // SB1 20 resets the not-valid-instruction latch, SB1 10 the request.
    r.hw->writeRegister(HW::kRegSb0Sb1, HW::kSb1ResetInvalid | HW::kSb1ResetLevel5);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2Invalid) == 0);
    CHECK_FALSE(r.hw->levelFiveRequest());
}

TEST_CASE("msp hardware: F5 and an unassigned op code are instructions the MSP does not perform")
{
    Rig r;
    r.load(0x1000, {kXfer, 0x01, 0x02});
    r.startAt(0x1000);
    CHECK(r.run() == 0);
    CHECK(r.host.xferCalls == 0);
    CHECK(r.host.stops.back() == MspStopCause::ExtendedControlStore);
    CHECK(r.hw->readRegister(HW::kRegOpLsr) == kXfer);
    CHECK(r.hw->readRegister(HW::kRegLcrr) == 0x02);
    CHECK(r.m.msp.iar == 0x1003);

    Rig u;
    u.load(0x1000, {0x30, 0x00, 0x00, 0x00});
    u.startAt(0x1000);
    CHECK(u.run() == 0);
    CHECK(u.host.invalidCalls == 0);
    CHECK(u.host.stops.back() == MspStopCause::InvalidInstruction);
    CHECK(u.hw->readRegister(HW::kRegOpLsr) == 0x30);
    CHECK(u.m.msp.iar == 0x1000);
    CHECK((u.hw->readRegister(HW::kRegSb2) & HW::kSb2Invalid) != 0);
}

TEST_CASE("msp hardware: a storage exception is SB2 02, SB4 01 and SB5 01 with the instruction suppressed")
{
    Rig r;
    for (int i = 0; i < 32; ++i) r.m.atr[machine::MachineState::kAtrTaskGroup0 + i] = static_cast<uint16_t>(i);
    r.m.atr[machine::MachineState::kAtrTaskGroup0 + 4] = machine::MachineState::kAtrProtect;   // page 2000-27FF
    r.m.msp.pactIar = 0x80;
    r.m.msp.pactDir = 0x80;
    r.hw->writeRegisterPair(HW::kRegPsreg, 0x3027);   // would be the save area, if a check saved
    r.hw->writeRegister(HW::kRegSb0Sb1, HW::kSb1FastSave);
    r.load(0x1000, {kMviDirect, 0x5A, 0x20, 0x10});
    r.startAt(0x1000);
    CHECK(r.run() == 0);
    CHECK(r.host.protectionCalls == 0);
    CHECK(r.host.stops.back() == MspStopCause::StorageException);
    CHECK(r.m.msp.iar == 0x1000);
    CHECK(r.hw->readRegister(HW::kRegSb4) == 0x01);
    CHECK(r.hw->readRegister(HW::kRegSb5) == 0x01);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2MspCheck) != 0);
    CHECK(r.m.readByte(0x3019) == 0x00);   // a check is not followed by a fast save
}

TEST_CASE("msp hardware: unprivileged LPMR and PACT loads are storage exceptions; LPMR q 40 is not performed")
{
    Rig r;
    r.m.msp.setPmr(0x01);   // not privileged
    r.load(0x1000, {kLpmr, 0x00, 0x00});
    r.startAt(0x1000);
    CHECK(r.run() == 0);
    CHECK(r.host.stops.back() == MspStopCause::StorageException);
    CHECK(r.m.msp.iar == 0x1000);

    Rig p;
    p.m.msp.setPmr(0x01);
    p.load(0x1000, {kLDirect, 0xA1, 0x20, 0x02});
    p.startAt(0x1000);
    CHECK(p.run() == 0);
    CHECK(p.host.stops.back() == MspStopCause::StorageException);
    CHECK(p.m.msp.pactXr1 == 0x00);

    Rig q;
    q.load(0x1000, {kLpmr, 0x40, 0x00});
    q.startAt(0x1000);
    CHECK(q.run() == 0);
    CHECK(q.host.stops.back() == MspStopCause::InvalidInstruction);
}

TEST_CASE("msp hardware: SB1 40 selects task ATR group 1 for the MSP's own accesses")
{
    Rig r;
    for (int i = 0; i < 32; ++i) {
        r.m.atr[machine::MachineState::kAtrTaskGroup0 + i] = static_cast<uint16_t>(i);
        r.m.atr[machine::MachineState::kAtrTaskGroup1 + i] = static_cast<uint16_t>(i + 0x20);   // +64 KB
    }
    r.m.msp.pactIar = r.m.msp.pactDir = 0x80;
    r.load(0x1000, {kMviDirect, 0xA5, 0x20, 0x00});
    r.load(0x11000, {kMviDirect, 0x5A, 0x20, 0x00});
    r.hw->writeRegister(HW::kRegSb0Sb1, HW::kSb1TaskGroup1);
    CHECK(r.msp.taskAtrBase() == machine::MachineState::kAtrTaskGroup1);
    r.startAt(0x1000);
    r.msp.step();
    CHECK(r.m.readByte(0x12000) == 0x5A);
    CHECK(r.m.readByte(0x2000) == 0x00);
    r.hw->writeRegister(HW::kRegSb0Sb1, 0x00);
    r.startAt(0x1000);
    r.msp.step();
    CHECK(r.m.readByte(0x2000) == 0xA5);
}

TEST_CASE("msp hardware: soft stop only after an instruction that loaded the IAR, and not before an SVC (C-06)")
{
    Rig r;
    r.hw->writeRegister(HW::kRegSb0Sb1, HW::kSb1SoftStop);
    r.load(0x1000, {
        kJcForward, 0x80, 0x00,         // 1000 JC on nothing: not taken, no stop
        kTbnDirect, 0x00, 0x30, 0x00,   // 1003 TBN: a native preemption point, no stop
        kJcForward, 0x00, 0x00,         // 1007 JC always, to 100A: stop
        kLaDirect, 0x10, 0x10, 0x14,    // 100A LA into the IAR, to 1014: stop
    });
    r.load(0x1014, {kBcDirect, 0x00, 0x10, 0x20});               // 1014 BC always, to 1020: stop
    r.load(0x1020, {kJcForward, 0x00, 0x00, kSvc, 0x00, 0x00});  // 1020 JC onto an SVC: no soft stop
    r.startAt(0x1000);
    CHECK(r.run() == 2);
    REQUIRE(r.host.stops.size() == 1);
    CHECK(r.host.stops[0] == MspStopCause::SoftStop);
    CHECK(r.m.msp.iar == 0x100A);
    CHECK((r.hw->readRegister(HW::kRegSb2) & (HW::kSb2Invalid | HW::kSb2AddressCompare)) == 0);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2SoftStop) != 0);   // T2054 (18.4)
    r.hw->startMsp();
    CHECK(r.run() == 0);
    CHECK(r.m.msp.iar == 0x1014);
    r.hw->startMsp();
    r.run();
    CHECK(r.m.msp.iar == 0x1020);
    r.hw->startMsp();
    r.run();
    CHECK(r.host.stops.back() == MspStopCause::SupervisorCall);
    CHECK(r.host.stops.size() == 4);
}

TEST_CASE("msp hardware: step mode stops after every instruction")
{
    Rig r;
    r.hw->setStepMode(true);
    CHECK(r.hw->runControl() == HW::kRunControlStep);
    r.load(0x1000, {kMviDirect, 0x01, 0x30, 0x00, kMviDirect, 0x02, 0x30, 0x01});
    r.startAt(0x1000);
    CHECK(r.run() == 0);
    CHECK(r.host.stops.back() == MspStopCause::StepStop);
    CHECK(r.m.msp.iar == 0x1004);
    r.hw->startMsp();
    r.run();
    CHECK(r.m.msp.iar == 0x1008);
    CHECK(r.host.stops.size() == 2);
}

TEST_CASE("msp hardware: MS address compare, logical and real, per access kind")
{
    // Operand store, logical compare: stop with the IAR past the instruction.
    Rig r;
    r.hw->writeRegister(HW::kRegSb6, HW::kSb6CompareEnable);
    r.hw->writeRegister(HW::kRegCcr, HW::kCcrLogical | HW::kCcrInhibitFetch | HW::kCcrInhibitCsp);
    r.hw->writeRegister(0x3B, 0x00);
    r.hw->writeRegister(0x3A, 0x30);
    r.hw->writeRegister(0x39, 0x05);
    r.load(0x1000, {kMviDirect, 0x01, 0x30, 0x04, kMviDirect, 0x02, 0x30, 0x05, kMviDirect, 0x03, 0x30, 0x06});
    r.startAt(0x1000);
    CHECK(r.run() == 1);
    CHECK(r.host.stops.back() == MspStopCause::AddressCompare);
    CHECK(r.m.msp.iar == 0x1008);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2AddressCompare) != 0);
    // SB6 40 resets the address compare stop.
    r.hw->writeRegister(HW::kRegSb6, HW::kSb6CompareEnable | HW::kSb6CompareReset);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2AddressCompare) == 0);
    // The CSP's own access is inhibited here.
    CHECK_FALSE(r.hw->cspStorageAccess(0x3005, 0x3005));

    // Instruction fetch, real compare: the fetch of the byte at 1005 stops.
    Rig f;
    f.hw->writeRegister(HW::kRegSb6, HW::kSb6CompareEnable);
    f.hw->writeRegister(HW::kRegCcr, HW::kCcrInhibitOperand | HW::kCcrInhibitCsp);
    f.hw->writeRegister(0x3A, 0x10);
    f.hw->writeRegister(0x39, 0x05);
    f.load(0x1000, {kMviDirect, 0x01, 0x30, 0x04, kMviDirect, 0x02, 0x30, 0x05});
    f.startAt(0x1000);
    CHECK(f.run() == 1);
    CHECK(f.host.stops.back() == MspStopCause::AddressCompare);
    CHECK(f.m.msp.iar == 0x1008);

    // A CSP access, with operand and fetch compares inhibited.
    Rig c;
    c.hw->writeRegister(HW::kRegSb6, HW::kSb6CompareEnable);
    c.hw->writeRegister(HW::kRegCcr, HW::kCcrInhibitOperand | HW::kCcrInhibitFetch);
    c.hw->writeRegister(0x3A, 0x40);
    CHECK_FALSE(c.hw->cspStorageAccess(0x4001, 0x4001));
    CHECK(c.hw->cspStorageAccess(0x4000, 0x4000));
    CHECK(c.hw->levelFiveRequest());
    CHECK((c.hw->readRegister(HW::kRegSb2) & HW::kSb2AddressCompare) != 0);

    // SB6 80 off: no compare at all.
    Rig n;
    n.hw->writeRegister(HW::kRegCcr, HW::kCcrLogical);
    n.load(0x1000, {kMviDirect, 0x01, 0x00, 0x00});
    n.startAt(0x1000);
    CHECK(n.run(1) == 1);
    CHECK(n.host.stops.empty());
}

TEST_CASE("msp hardware: fast task save on an SVC stop with SB1 08 (C-02a)")
{
    Rig r;
    const int rb = 0x3000;
    r.hw->writeRegister(0xA4, 0x00);
    r.hw->writeRegisterPair(HW::kRegPsreg, static_cast<uint16_t>(rb + 0x27));
    r.hw->writeRegisterPair(HW::kRegPsatr, 0x2222);
    r.hw->writeRegister(HW::kRegSb0Sb1, HW::kSb1FastSave);
    r.m.msp.xr1 = 0x1111;
    r.m.msp.arr = 0x0ABC;
    r.m.msp.wr[7] = 0x7777;
    r.m.msp.loadPsr(0x01);
    r.load(0x1000, {kSvc, 0x34, 0x00});
    r.startAt(0x1000);
    r.run();
    CHECK(r.m.readHalf(rb + 0x18) == 0x1003);   // IAR past F4 Q R
    CHECK(r.m.readHalf(rb + 0x1A) == 0x1111);
    CHECK(r.m.readHalf(rb + 0x1E) == 0x0ABC);
    CHECK(r.m.readHalf(rb + 0x26) == 0x7777);
    CHECK(r.m.readHalf(rb + 0x0E) == 0x2222);
    CHECK(r.m.readByte(rb + 0x17) == 0x01);
    CHECK(r.m.readByte(rb + 0x14) == kSvc);
    CHECK(r.m.readByte(rb + 0x15) == 0x34);
    CHECK(r.m.readByte(rb + 0x16) == 0x00);
    CHECK(r.hw->readRegister(HW::kRegSb0Sb1) == 0x3E);
}

TEST_CASE("msp hardware: fast task load of the registers and then the ATRs on a start with SB1 02 (C-02, C-02b)")
{
    Rig r;
    const int rb = 0x3000;
    r.m.writeByte(rb + 0x0D, 0x80);          // PIAR: translated
    r.m.writeHalf(rb + 0x0E, 0x403F);        // PSATR: the ATR image ends at 403F
    r.m.writeByte(rb + 0x13, 0x01);          // not privileged
    r.m.writeByte(rb + 0x17, 0x02);          // PSR
    r.m.writeHalf(rb + 0x18, 0x1000);        // IAR
    r.m.writeHalf(rb + 0x1C, 0x5555);        // XR2
    for (int i = 0; i < 32; ++i) r.m.writeHalf(0x4000 + 2 * i, static_cast<uint16_t>(0x0040 + i));
    r.m.writeByte(0x21000, kSvc);            // logical 1000 = page 2 = frame 42 = real 21000
    r.hw->writeRegisterPair(HW::kRegPsreg, static_cast<uint16_t>(rb + 0x27));
    r.hw->writeRegisterPair(HW::kRegDir, 0xDFDF);   // 7C names DF: task group 0
    r.hw->writeRegister(HW::kRegSb0Sb1, HW::kSb1FastLoad);
    r.hw->startMsp();
    CHECK(r.m.msp.iar == 0x1000);
    CHECK(r.m.msp.xr2 == 0x5555);
    CHECK(r.m.msp.pactIar == 0x80);
    CHECK_FALSE(r.m.msp.privileged());
    CHECK(r.m.msp.psr() == 0x02);
    CHECK(r.hw->readRegisterPair(HW::kRegPsatr) == 0x403F);
    CHECK(r.m.atr[machine::MachineState::kAtrTaskGroup0] == 0x0040);
    CHECK(r.m.atr[machine::MachineState::kAtrTaskGroup0 + 31] == 0x005F);
    r.run();
    CHECK(r.host.stops.back() == MspStopCause::SupervisorCall);

    // 7C = 9F loads task group 1.
    Rig g;
    for (int i = 0; i < 32; ++i) g.m.writeHalf(0x4000 + 2 * i, static_cast<uint16_t>(0x0100 + i));
    g.m.writeHalf(rb + 0x0E, 0x403F);
    g.hw->writeRegisterPair(HW::kRegPsreg, static_cast<uint16_t>(rb + 0x27));
    g.hw->writeRegisterPair(HW::kRegDir, 0x9F9F);
    g.hw->fastTaskLoad();
    CHECK(g.m.atr[machine::MachineState::kAtrTaskGroup1] == 0x0100);
    CHECK(g.m.atr[machine::MachineState::kAtrTaskGroup1 + 31] == 0x011F);
    CHECK(g.m.atr[machine::MachineState::kAtrTaskGroup0] == 0x0000);
}

TEST_CASE("msp hardware: the ATR format is a machine property, today's by default (W3, OPEN)")
{
    machine::MachineState m(1024 * 1024);
    int real = 0;
    CHECK(m.atrFormat() == machine::MachineState::AtrFormat::Extended);
    m.atr[64] = 0x01FF;
    CHECK(m.translate(0x0123, 64, false, real));
    CHECK(real == ((0x1FF << 11) | 0x123));
    m.atr[64] = 0x8005;
    CHECK_FALSE(m.translate(0x0123, 64, false, real));
    m.atr[64] = 0xFFFF;
    CHECK_FALSE(m.translate(0x0123, 64, false, real));

    m.setAtrFormat(machine::MachineState::AtrFormat::Nine);
    m.atr[64] = 0x01FF;
    CHECK_FALSE(m.translate(0x0123, 64, false, real));
    m.atr[64] = 0x8005;
    CHECK(m.translate(0x0123, 64, false, real));
    CHECK(real == ((0x005 << 11) | 0x123));
    m.atr[64] = 0xFFFF;
    CHECK_FALSE(m.translate(0x0123, 64, false, real));
    m.atr[64] = 0x0012;
    CHECK(m.translate(0x0001, 64, false, real));
    CHECK(real == 0x9001);
}

TEST_CASE("msp hardware: the stop latch, and a start that drops an old level 5 request")
{
    Rig r;
    r.load(0x1000, {kSvc, 0x00, 0x00, kMviDirect, 0x01, 0x30, 0x00});
    r.startAt(0x1000);
    r.run();
    CHECK(r.hw->levelFiveRequest());
    r.hw->setStopLatch(true);
    CHECK(r.hw->runControl() == HW::kRunControlStopLatch);
    r.hw->startMsp();
    CHECK_FALSE(r.hw->mspRunning());
    CHECK(r.hw->levelFiveRequest());
    r.hw->setStopLatch(false);
    r.hw->startMsp();
    CHECK(r.hw->mspRunning());
    CHECK_FALSE(r.hw->levelFiveRequest());
    // Setting the latch stops a running MSP without a level 5 request.
    r.hw->setStopLatch(true);
    CHECK_FALSE(r.hw->mspRunning());
    CHECK_FALSE(r.hw->levelFiveRequest());
}

TEST_CASE("msp hardware: a control processor may resume from a hardware stop or stop the machine")
{
    Rig r;
    r.host.hardwareOutcome = MspEventOutcome::Resume;
    r.hw->setStepMode(true);
    r.load(0x1000, {kMviDirect, 0x01, 0x30, 0x00, kMviDirect, 0x02, 0x30, 0x01});
    r.startAt(0x1000);
    CHECK(r.run(2) == 2);
    CHECK(r.host.stops.size() == 2);
    CHECK(r.hw->mspRunning());

    Rig s;
    s.host.hardwareOutcome = MspEventOutcome::MachineStop;
    s.load(0x1000, {kSvc, 0x00, 0x00});
    s.startAt(0x1000);
    CHECK(s.run() == 0);
    CHECK(s.msp.stopReason().find("stopped the machine") != std::string::npos);
}

TEST_CASE("msp hardware: ST of the IAR stores the next instruction's address and ST Q=00 stores nothing, in both models (18.4)")
{
    for (bool hardware : {true, false}) {
        CAPTURE(hardware);
        Rig r(hardware);
        r.load(0x2000, {0xFE, 0xFE, 0xFE, 0xFE, 0xFE, 0xFE});
        // ST Q=10 $2001; ST Q=00 $2003; ST Q=40 $2005
        r.load(0x1000, {0x34, 0x10, 0x20, 0x01, 0x34, 0x00, 0x20, 0x03, 0x34, 0x40, 0x20, 0x05});
        r.m.msp.xr1 = 0x1234;
        r.startAt(0x1000);
        CHECK(r.run(3) == 3);
        const auto word = [&](int rightmost) { return (r.m.readByte(rightmost - 1) << 8) | r.m.readByte(rightmost); };
        CHECK(word(0x2001) == 0x1004);
        CHECK(word(0x2003) == 0xFEFE);
        CHECK(word(0x2005) == 0x100C);
    }
}

TEST_CASE("msp hardware: A to the IAR adds to the next instruction's address, in both models (18.4)")
{
    for (bool hardware : {true, false}) {
        CAPTURE(hardware);
        Rig r(hardware);
        r.load(0x2000, {0x00, 0x03});
        r.load(0x1000, {0x36, 0x10, 0x20, 0x01});   // A Q=10 $2001
        r.startAt(0x1000);
        CHECK(r.run(1) == 1);
        CHECK(r.m.msp.iar == 0x1007);
    }
}

TEST_CASE("msp hardware: A and S with Q 00 leave the PSR alone, in both models (18.4)")
{
    for (bool hardware : {true, false}) {
        CAPTURE(hardware);
        Rig r(hardware);
        r.load(0x2000, {0x00, 0x02});
        r.load(0x1000, {0x36, 0x00, 0x20, 0x01, 0x37, 0x00, 0x20, 0x01});   // A Q=00 $2001; S Q=00 $2001
        r.m.msp.xr1 = 0x0002;
        r.m.msp.loadPsr(0x02);
        const uint8_t before = r.m.msp.psr();
        r.startAt(0x1000);
        CHECK(r.run(1) == 1);
        CHECK(r.m.msp.psr() == before);
        CHECK(r.run(1) == 1);
        CHECK(r.m.msp.psr() == before);
    }
}

TEST_CASE("msp hardware: AZ adds A-F digit nibbles in an excess-6 adder; native unchanged (18.4)")
{
    for (bool hardware : {true, false}) {
        CAPTURE(hardware);
        Rig r(hardware);
        // Operand 1 digits 3 B 8 2, operand 2 digits D 2 0 E, both plus.
        r.load(0x2000, {0xF3, 0xFB, 0xF8, 0xF2, 0xFD, 0xF2, 0xF0, 0xFE});
        r.load(0x1000, {0x06, 0x03, 0x20, 0x03, 0x20, 0x07});   // AZ Q=03 $2003, $2007
        r.startAt(0x1000);
        CHECK(r.run(1) == 1);
        const uint8_t want[4] = {0xF1, 0xF3, 0xF8, 0xF0};        // hardware: digits 1 3 8 0, no overflow
        if (hardware) {
            for (int i = 0; i < 4; ++i) CHECK(r.m.readByte(0x2000 + i) == want[i]);
            CHECK((r.m.msp.psr() & 0x08) == 0);
        } else {
            CHECK(r.m.readByte(0x2003) != 0xF0);
        }
    }
}

TEST_CASE("msp hardware: AZ of decimal digits is ordinary decimal addition in both modes")
{
    for (bool hardware : {true, false}) {
        CAPTURE(hardware);
        Rig r(hardware);
        r.load(0x2000, {0xF4, 0xF5, 0xF6, 0xF7, 0xF0, 0xF6, 0xF4, 0xF5});   // 4567 + 0645
        r.load(0x1000, {0x06, 0x03, 0x20, 0x03, 0x20, 0x07});
        r.startAt(0x1000);
        CHECK(r.run(1) == 1);
        CHECK(r.m.readByte(0x2000) == 0xF5);
        CHECK(r.m.readByte(0x2001) == 0xF2);
        CHECK(r.m.readByte(0x2002) == 0xF1);
        CHECK(r.m.readByte(0x2003) == 0xF2);
    }
}

TEST_CASE("msp hardware: SZ subtracts through the same adder, complementing back a negative result (18.4)")
{
    Rig r;
    // Operand 1 digits 0 9 4 E, operand 2 digits C E 3, both plus: SZ Q=12.
    r.load(0x2000, {0xF0, 0xF9, 0xF4, 0xFE, 0xFC, 0xFE, 0xF3});
    r.load(0x1000, {0x07, 0x12, 0x20, 0x03, 0x20, 0x06});   // SZ Q=12 $2003, $2006
    r.startAt(0x1000);
    CHECK(r.run(1) == 1);
    // No carry out: complemented back to digits 0 3 9 F, minus.
    CHECK(r.m.readByte(0x2000) == 0xF0);
    CHECK(r.m.readByte(0x2001) == 0xF3);
    CHECK(r.m.readByte(0x2002) == 0xF9);
    CHECK(r.m.readByte(0x2003) == 0xDF);
}

TEST_CASE("msp hardware: SZ of decimal digits is ordinary subtraction")
{
    Rig r;
    r.load(0x2000, {0xF1, 0xF4, 0xF8, 0xF2, 0xF3, 0xF9});   // 148 - 239
    r.load(0x1000, {0x07, 0x02, 0x20, 0x02, 0x20, 0x05});
    r.startAt(0x1000);
    CHECK(r.run(1) == 1);
    CHECK(r.m.readByte(0x2000) == 0xF0);
    CHECK(r.m.readByte(0x2001) == 0xF9);
    CHECK(r.m.readByte(0x2002) == 0xD1);
}

TEST_CASE("msp hardware: indexing through XR1 with a bad-parity byte is an MSP check (SB5 82); a rewrite clears it (18.4)")
{
    Rig r;
    r.m.msp.xr1 = 0x2000;
    r.hw->markBadParity(HW::kRegXr1);
    CHECK(r.hw->indexRegisterBadParity(1));
    CHECK_FALSE(r.hw->indexRegisterBadParity(2));
    r.load(0x1000, {0x75, 0x44, 0x00});   // L Q=44 00(XR1)
    r.startAt(0x1000);
    CHECK(r.run() == 0);
    CHECK(r.msp.stopped());
    REQUIRE_FALSE(r.host.stops.empty());
    CHECK(r.host.stops.back() == MspStopCause::RegisterParity);
    CHECK(r.m.msp.iar == 0x1000);
    CHECK(r.hw->readRegister(HW::kRegSb5) == HW::kSb5RegisterParity);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2MspCheck) != 0);
    CHECK((r.hw->readRegister(HW::kRegSb2) & HW::kSb2Invalid) == 0);
    r.hw->writeRegister(HW::kRegXr1, 0x20);
    CHECK_FALSE(r.hw->indexRegisterBadParity(1));
}

TEST_CASE("msp hardware: ST of a register with a bad-parity byte is an MSP check (SB5 42) (18.4)")
{
    Rig r;
    r.m.msp.xr1 = 0x1234;
    r.hw->markBadParity(HW::kRegXr1 - 1);   // the low byte
    r.load(0x1000, {0x34, 0x01, 0x20, 0x01});   // ST Q=01 $2001
    r.startAt(0x1000);
    CHECK(r.run() == 0);
    REQUIRE_FALSE(r.host.stops.empty());
    CHECK(r.host.stops.back() == MspStopCause::RegisterDataParity);
    CHECK(r.hw->readRegister(HW::kRegSb5) == HW::kSb5RegisterDataParity);
    CHECK(r.m.readByte(0x2001) == 0x00);   // suppressed
}
