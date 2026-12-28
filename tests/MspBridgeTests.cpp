// Tests of the microcode CSP: the MSP bridge (track B) and the machine
// wiring of `csp_type microcode`.
//
// The bridge vectors MB-01..26 of the research notes, at the port level:
// each test makes the calls on the CSP's MSP port that the vector's
// instruction makes, on the real MainStorageProcessor with its hardware
// surfaces on, and checks what the vector expects.  The instruction's own
// register updates (the byte select, R2 - 1) are applied here by a small
// helper, so the tests do not depend on the CSP core.  Everything is
// synthetic, from the rules the ids name; no IBM bytes.
#include <set>
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Configuration/ModelTable.h"
#include "Firmware/FirmwareExtract.h"
#include "Machine/Machine.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Processors/Microcode/MspBridge.h"
#include "Processors/MspHardwareControl.h"
#include "Processors/MspServiceHost.h"
#include "TempPath.h"

using namespace sim36;
using namespace sim36::processors;
using namespace sim36::processors::microcode;
using HW = MspHardwareControl;

namespace {

// The MSP's control processor, as the microcode CSP answers it: every event
// is a hardware stop and level 5.
class Level5Host : public MspServiceHost {
public:
    std::string modelName() const override { return "bridge test"; }
    controlstorage::DispatchClass classify(uint8_t) const override { return controlstorage::DispatchClass::Immediate; }
    bool svc(controlstorage::SvcRequest&) override { return false; }
    std::string lastRefusal() const override { return {}; }
    bool raiseStorageProtection(uint16_t, bool, StorageExceptionCause) override { return false; }
    bool consumeInvalidOpcodeCheck(uint16_t) override { return true; }
    bool extendedControlStore(uint8_t, uint8_t, uint16_t) override { return false; }
    MspEventOutcome onHardwareStop(MspStopCause cause) override
    {
        stops.push_back(cause);
        return MspEventOutcome::Level5Pending;
    }
    std::vector<MspStopCause> stops;
};

// A bare machine: 256 KB of main storage, the MSP, the bridge, and the CSP's
// eight work registers of the running level.
struct Rig {
    machine::MachineState m;
    monitor::Tracer t;
    Level5Host host;
    MainStorageProcessor msp{m, host, t};
    CspState s;
    CspFamily family = CspFamily::forModel("5362");
    std::unique_ptr<MspBridge> bridge;
    std::array<uint16_t, 8> wr{};
    bool storeOk = true;

    explicit Rig(int storageBytes = 256 * 1024) : m(storageBytes)
    {
        msp.reset();
        bridge = std::make_unique<MspBridge>(s, family, msp, m);
        bridge->resetMsp();
    }
    MspBridge& b() { return *bridge; }

    uint8_t byteOf(int r, bool high) const { return static_cast<uint8_t>(high ? wr[r] >> 8 : wr[r]); }
    void setByte(int r, bool high, uint8_t v)
    {
        wr[r] = high ? static_cast<uint16_t>((wr[r] & 0x00FF) | (v << 8)) : static_cast<uint16_t>((wr[r] & 0xFF00) | v);
    }

    // Op 7 `7 1 R X s nn` (R-01): s = 0 reads register nn into the X byte of
    // WR0 or WR1, s = 1 writes that byte.
    void immediate(uint16_t word)
    {
        REQUIRE((word >> 11) == 0x0F);
        const int r = (word >> 10) & 1;
        const bool high = ((word >> 9) & 1) != 0;
        const bool write = ((word >> 8) & 1) != 0;
        const uint8_t nn = static_cast<uint8_t>(word);
        if (write) b().writeMspRegister(nn, byteOf(r, high));
        else setByte(r, high, b().readMspRegister(nn));
    }

    // Op 4 with C = 0, `4 X R1 f 0 R2` (R-02): f = 9 / B read one byte /
    // two bytes of register (R2) into R1, D / F write them; then R2 - 1,
    // applied to R2 as it is after a load into it (R-13).  f = C stores R1's
    // X byte at main storage (R2) (M-01).
    void op4(uint16_t word)
    {
        REQUIRE((word >> 12) == 4);
        const bool high = ((word >> 11) & 1) != 0;
        const int r1 = (word >> 8) & 7;
        const int f = (word >> 4) & 0xF;
        const int r2 = word & 7;
        const uint16_t at = wr[r2];
        switch (f) {
            case 0x9: setByte(r1, high, b().readMspRegister(at)); break;
            case 0xB: wr[r1] = b().readMspRegisterPair(at); break;
            case 0xD: b().writeMspRegister(at, byteOf(r1, high)); break;
            case 0xF: b().writeMspRegisterPair(at, wr[r1]); break;
            case 0xC: storeOk = b().writeMain(at, byteOf(r1, high)); return;
            default: FAIL("op 4 function not in the bridge vectors"); return;
        }
        wr[r2] = static_cast<uint16_t>(wr[r2] - 1);
    }

    // An MSP that stops itself on an SVC at real 0100 and raises level 5.
    void mspSupervisorCall(uint8_t r = 0x00)
    {
        m.writeByte(0x100, 0xF4);
        m.writeByte(0x101, 0x00);
        m.writeByte(0x102, r);
        b().writeMspRegisterPair(HW::kRegIar, 0x0100);
        b().startMsp();
        REQUIRE(b().mspRunning());
        CHECK_FALSE(msp.step());
        REQUIRE(host.stops.size() == 1);
        CHECK(host.stops[0] == MspStopCause::SupervisorCall);
    }
};

}  // namespace

// ---- R-01 the immediate forms -------------------------------------------------

TEST_CASE("csp bridge: MB-01..03 the immediate forms reach one byte of WR0 or WR1")
{
    SUBCASE("MB-01 write WR1 high to 65")
    {
        Rig r;
        r.wr[1] = 0xAB00;
        r.immediate(0x7F65);
        CHECK(r.b().readMspRegister(0x65) == 0xAB);
        CHECK(r.wr[1] == 0xAB00);
    }
    SUBCASE("MB-02 read 67 into WR1 high, the low byte kept")
    {
        Rig r;
        r.b().writeMspRegister(0x67, 0xF4);
        r.wr[1] = 0x0055;
        r.immediate(0x7E67);
        CHECK(r.wr[1] == 0xF455);
    }
    SUBCASE("MB-03 write WR0 low to the PACT CSP register")
    {
        Rig r;
        r.wr[0] = 0x0042;
        r.immediate(0x79A7);
        CHECK(r.b().readMspRegister(0xA7) == 0x42);
        CHECK(r.m.msp.pactCsp == 0x42);
    }
}

TEST_CASE("csp bridge: MB-04 register 41 reads SB0, and a write there is SB1")
{
    // The vector presets SB0 80; the surfaces have no way to preset a
    // sense-only byte, so this checks the same rule from the reset value:
    // reading 41 gives SB0, and writing 41 sets SB1 without changing it.
    Rig r;
    const uint8_t sb0 = r.b().hardware().statusBytes().sb0;
    r.wr[0] = 0x0000;
    r.immediate(0x7841);
    CHECK(r.wr[0] == sb0);
    r.b().writeMspRegister(0x41, 0x02);
    CHECK(r.b().hardware().statusBytes().sb1 == 0x02);
    CHECK(r.b().readMspRegister(0x41) == sb0);
}

// ---- R-02 .. R-04 the op-4 forms -----------------------------------------------

TEST_CASE("csp bridge: MB-05..08 the op-4 forms, high byte at the odd address, R2 - 1")
{
    SUBCASE("MB-05 2-byte read at 65 is the IAR")
    {
        Rig r;
        r.wr[1] = 0x0065;
        r.b().writeMspRegister(0x65, 0x12);
        r.b().writeMspRegister(0x64, 0x34);
        r.op4(0x45B1);
        CHECK(r.wr[5] == 0x1234);
        CHECK(r.wr[1] == 0x0064);
        CHECK(r.m.msp.iar == 0x1234);
    }
    SUBCASE("MB-06 2-byte write at 65")
    {
        Rig r;
        r.wr[1] = 0x0065;
        r.wr[5] = 0xABCD;
        r.op4(0x45F1);
        CHECK(r.b().readMspRegister(0x65) == 0xAB);
        CHECK(r.b().readMspRegister(0x64) == 0xCD);
        CHECK(r.wr[1] == 0x0064);
    }
    SUBCASE("MB-07 1-byte read into the low byte")
    {
        Rig r;
        r.wr[2] = 0x003F;
        r.b().writeMspRegister(0x3F, 0x09);
        r.op4(0x4592);
        CHECK(r.wr[5] == 0x0009);
        CHECK(r.wr[2] == 0x003E);
    }
    SUBCASE("MB-08 1-byte write of the high byte to 41 is SB1")
    {
        Rig r;
        r.wr[2] = 0x0041;
        r.wr[5] = 0x8200;
        r.op4(0x4DD2);
        CHECK(r.b().hardware().statusBytes().sb1 == 0x82);
        CHECK(r.wr[2] == 0x0040);
    }
}

TEST_CASE("csp bridge: MB-09/10 a 2-byte access at an ATR address is one whole ATR")
{
    SUBCASE("MB-09 write")
    {
        Rig r;
        r.wr[0] = 0x00DF;
        r.wr[5] = 0x001F;
        r.op4(0x45F0);
        CHECK(r.m.atr[0xDF - 0x80] == 0x001F);
        CHECK(r.wr[0] == 0x00DE);
    }
    SUBCASE("MB-10 read")
    {
        Rig r;
        r.m.atr[0xC4 - 0x80] = 0x0123;
        r.wr[1] = 0x00C4;
        r.op4(0x45B1);
        CHECK(r.wr[5] == 0x0123);
        CHECK(r.wr[1] == 0x00C3);
    }
}

// ---- R-07 .. R-09 shared bits and the PSR load -------------------------------------

TEST_CASE("csp bridge: MB-11..13 the PMR and CMR share bits with the PACT registers")
{
    SUBCASE("MB-11 PIAR bit 80 is PMR 08")
    {
        Rig r;
        r.wr[0] = 0x8000;
        r.immediate(0x7BA3);
        CHECK(r.b().readMspRegister(0x3F) == 0x08);
        CHECK(r.b().readMspRegister(0xA3) == 0x80);
    }
    SUBCASE("MB-12 PMR 10/08/04/02 are bit 80 of PXR1, PIAR, PXR2, PDIR")
    {
        Rig r;
        r.wr[1] = 0x1E00;
        r.immediate(0x7F3F);
        for (uint16_t a : std::initializer_list<uint16_t>{0xA0, 0xA1, 0xA2, 0xA3}) {
            CAPTURE(a);
            CHECK(r.b().readMspRegister(a) == 0x80);
        }
        CHECK(r.b().readMspRegister(0x3F) == 0x1E);
    }
    SUBCASE("MB-13 CMR 01 is PCSP bit 80")
    {
        Rig r;
        r.wr[1] = 0x0100;
        r.immediate(0x7F3E);
        CHECK(r.b().readMspRegister(0xA7) == 0x80);
        CHECK(r.b().readMspRegister(0x3E) == 0x01);
    }
}

TEST_CASE("csp bridge: MB-14..16 a PSR load makes the condition from high and equal only")
{
    struct Case {
        uint16_t wr1;
        uint8_t psr;
    };
    for (const Case c : {Case{0x0000, 0x02}, Case{0x0007, 0x01}, Case{0x003A, 0x3A}}) {
        CAPTURE(c.wr1);
        Rig r;
        r.wr[1] = c.wr1;
        r.immediate(0x7D40);
        CHECK(r.b().readMspRegister(0x40) == c.psr);
    }
}

// ---- C-01, C-02 reset and start --------------------------------------------------

TEST_CASE("csp bridge: MB-17 reset MSP sets the PSR to 01 and clears SB4 and SB5")
{
    Rig r;
    r.b().writeMspRegister(0x40, 0x3C);
    r.b().writeMspRegister(0x44, 0x80);
    r.b().writeMspRegister(0x45, 0x40);
    r.b().writeMspRegisterPair(HW::kRegIar, 0x0200);
    r.b().startMsp();
    REQUIRE(r.b().mspRunning());
    r.b().resetMsp();
    CHECK(r.b().readMspRegister(0x40) == 0x01);
    CHECK(r.b().readMspRegister(0x44) == 0x00);
    CHECK(r.b().readMspRegister(0x45) == 0x00);
    CHECK_FALSE(r.b().mspRunning());
    // The registers are not reset (C-01).
    CHECK(r.b().readMspRegisterPair(HW::kRegIar) == 0x0200);
}

TEST_CASE("csp bridge: MB-18 start the MSP, and the stop latch holds it")
{
    Rig r;
    CHECK_FALSE(r.b().mspRunning());
    r.b().startMsp();
    CHECK(r.b().mspRunning());

    Rig held;
    held.b().setStopLatch(true);
    held.b().startMsp();
    CHECK_FALSE(held.b().mspRunning());
    CHECK((held.b().hardware().runControl() & HW::kRunControlStopLatch) != 0);
    held.b().setStopLatch(false);
    held.b().startMsp();
    CHECK(held.b().mspRunning());
}

TEST_CASE("csp bridge: step mode and the temporary stop request")
{
    SUBCASE("step mode is the I/O service request in run control")
    {
        Rig r;
        r.b().setStepMode(true);
        CHECK((r.b().hardware().runControl() & HW::kRunControlStep) != 0);
        r.b().setStepMode(false);
        CHECK((r.b().hardware().runControl() & HW::kRunControlStep) == 0);
    }
    SUBCASE("a temporary stop request holds the MSP at a preemption point until it is reset")
    {
        Rig r;
        r.b().startMsp();
        CHECK_FALSE(r.b().mspHeld());
        r.b().setTemporaryStopRequest(true);
        CHECK(r.b().temporaryStopRequested());
        CHECK(r.b().mspHeld());   // a fresh start is a preemption point
        r.b().setTemporaryStopRequest(false);
        CHECK_FALSE(r.b().mspHeld());
    }
}

// ---- M-01 .. M-04 CSP main storage ------------------------------------------------

TEST_CASE("csp bridge: MB-19 a real CSP access puts PCSP's low 7 bits above the address")
{
    Rig r;
    r.b().writeMspRegister(0xA7, 0x01);
    r.wr[2] = 0x1234;
    r.wr[1] = 0x5600;
    r.op4(0x49C2);
    CHECK(r.storeOk);
    CHECK(r.m.readByte(0x011234) == 0x56);
    uint8_t v = 0;
    CHECK(r.b().readMain(0x1234, v));
    CHECK(v == 0x56);
}

TEST_CASE("csp bridge: MB-20 a translated CSP access goes through the group the CMR names")
{
    SUBCASE("MB-20 CMR code 0: task group 0 (C0)")
    {
        Rig r;
        r.b().writeMspRegister(0x3E, 0x01);
        r.m.atr[0xC2 - 0x80] = 0x0005;
        r.wr[2] = 0x1234;
        r.wr[1] = 0x5600;
        r.op4(0x49C2);
        CHECK(r.storeOk);
        CHECK(r.m.readByte(0x002A34) == 0x56);
    }
    SUBCASE("CMR code 1: I/O group 0 (E0)")
    {
        Rig r;
        r.b().writeMspRegister(0x3E, 0x03);
        r.m.atr[0xE2 - 0x80] = 0x0006;
        r.m.atr[0xC2 - 0x80] = 0x0005;
        CHECK(r.b().writeMain(0x1234, 0x77));
        CHECK(r.m.readByte(0x003234) == 0x77);
        CHECK(r.m.readByte(0x002A34) == 0x00);
    }
}

TEST_CASE("csp bridge: MB-21 a protected ATR fails the CSP access with SB4 01")
{
    Rig r;
    r.b().writeMspRegister(0x3E, 0x01);
    r.m.atr[0xC2 - 0x80] = 0xFFFF;
    r.wr[2] = 0x1234;
    r.wr[1] = 0x5600;
    r.op4(0x49C2);
    CHECK_FALSE(r.storeOk);
    CHECK((r.b().readMspRegister(0x44) & 0x01) != 0);
    CHECK((r.b().readMspRegister(0x42) & HW::kSb2MspCheck) != 0);   // SB2 02 reflects it
    uint8_t v = 0xEE;
    CHECK_FALSE(r.b().readMain(0x1234, v));
    CHECK(v == 0xEE);   // nothing loaded
}

TEST_CASE("csp bridge: an access beyond main storage sets SB4 10 and fails")
{
    Rig r;
    r.b().writeMspRegister(0xA7, 0x7F);
    CHECK_FALSE(r.b().writeMain(0x0000, 0x12));
    CHECK((r.b().readMspRegister(0x44) & HW::kSb4NotValidAddress) != 0);
    CHECK_FALSE(r.m.faulted());
}

TEST_CASE("csp bridge: a CSP access takes part in the MS address compare unless the CCR inhibits it")
{
    Rig r;
    r.b().writeMspRegister(0x39, 0x34);   // compare real 001234
    r.b().writeMspRegister(0x3A, 0x12);
    r.b().writeMspRegister(0x3B, 0x00);
    r.b().writeMspRegister(0x46, HW::kSb6CompareEnable);
    r.s.externalIl5Enabled = r.s.il5InterruptEnabled = true;
    CHECK(r.b().writeMain(0x1234, 0x01));
    CHECK((r.b().readMspRegister(0x42) & HW::kSb2AddressCompare) != 0);
    CHECK(r.s.request[5]);

    Rig inhibited;
    inhibited.b().writeMspRegister(0x38, HW::kCcrInhibitCsp);
    inhibited.b().writeMspRegister(0x39, 0x34);
    inhibited.b().writeMspRegister(0x3A, 0x12);
    inhibited.b().writeMspRegister(0x46, HW::kSb6CompareEnable);
    inhibited.s.externalIl5Enabled = inhibited.s.il5InterruptEnabled = true;
    CHECK(inhibited.b().writeMain(0x1234, 0x01));
    CHECK((inhibited.b().readMspRegister(0x42) & HW::kSb2AddressCompare) == 0);
    CHECK_FALSE(inhibited.s.request[5]);
}

// ---- I-01 .. I-03 level 5 ------------------------------------------------------------

TEST_CASE("csp bridge: MB-22 an MSP SVC stops the MSP and raises the CSP's level 5 request")
{
    Rig r;
    r.s.externalIl5Enabled = true;
    r.s.il5InterruptEnabled = true;
    r.mspSupervisorCall();
    CHECK_FALSE(r.b().mspRunning());
    CHECK(r.s.request[5]);
    CHECK((r.b().readMspRegister(0x42) & HW::kSb2Invalid) != 0);
    CHECK(r.b().readMspRegister(0x67) == 0xF4);
    CHECK(r.b().takeSynchronisation());
}

TEST_CASE("csp bridge: MB-23 the trapping SVC's R byte is in LCRR (6F)")
{
    SUBCASE("MB-23 as the vector sets it")
    {
        Rig r;
        r.b().writeMspRegister(0x6F, 0x4C);
        r.wr[1] = 0x0000;
        r.immediate(0x7E6F);
        CHECK(r.wr[1] == 0x4C00);
    }
    SUBCASE("from a real SVC")
    {
        Rig r;
        r.mspSupervisorCall(0x4C);
        r.wr[1] = 0x0000;
        r.immediate(0x7E6F);
        CHECK(r.wr[1] == 0x4C00);
        CHECK(r.b().readMspRegisterPair(HW::kRegIar) == 0x0103);
    }
}

TEST_CASE("csp bridge: MB-24 the MSP's level 5 request is gated by the IL5 enables")
{
    SUBCASE("MB-24 IL5 interrupt enable off: no request")
    {
        Rig r;
        r.s.externalIl5Enabled = true;
        r.s.il5InterruptEnabled = false;
        r.mspSupervisorCall();
        CHECK_FALSE(r.s.request[5]);
        CHECK(r.b().hardware().levelFiveRequest());
        // Opened while the MSP still requests: the next sample lets it in.
        r.s.il5InterruptEnabled = true;
        r.b().sampleLevelFive();
        CHECK(r.s.request[5]);
    }
    SUBCASE("external IL5 request disabled: no request (I-02)")
    {
        Rig r;
        r.s.externalIl5Enabled = false;
        r.s.il5InterruptEnabled = true;
        r.mspSupervisorCall();
        CHECK_FALSE(r.s.request[5]);
        r.s.externalIl5Enabled = true;
        r.b().sampleLevelFive();
        CHECK(r.s.request[5]);
    }
    SUBCASE("SB1 10 resets the MSP's request before it is let in")
    {
        Rig r;
        r.mspSupervisorCall();
        r.b().writeMspRegister(0x41, HW::kSb1ResetLevel5);
        r.s.externalIl5Enabled = r.s.il5InterruptEnabled = true;
        r.b().sampleLevelFive();
        CHECK_FALSE(r.s.request[5]);
    }
    SUBCASE("a start drops an old request")
    {
        Rig r;
        r.mspSupervisorCall();
        r.b().startMsp();
        r.s.externalIl5Enabled = r.s.il5InterruptEnabled = true;
        r.b().sampleLevelFive();
        CHECK_FALSE(r.s.request[5]);
    }
    SUBCASE("a delayed request reaches the CSP once its time has come")
    {
        Rig r;
        r.s.externalIl5Enabled = r.s.il5InterruptEnabled = true;
        // 3 us per MSP instruction; the SVC is the first instruction, so the
        // request is due 3 us after the start: 4.0005 CSP instructions at
        // 0.7499 us, so at the fifth.
        r.b().hardware().setLevelFiveMicrosPerInstruction(3.0);
        r.mspSupervisorCall();
        CHECK_FALSE(r.s.request[5]);
        r.s.instructions += 4;
        r.b().sampleLevelFive();
        CHECK_FALSE(r.s.request[5]);
        r.s.instructions += 1;
        r.b().sampleLevelFive();
        CHECK(r.s.request[5]);
    }
}

// ---- R-12, R-13 ------------------------------------------------------------------------

TEST_CASE("csp bridge: MB-25 register addresses 100-1FF fold to 00-FF with SB7 04 off")
{
    Rig r;
    r.b().writeMspRegister(0x165, 0x12);
    r.b().writeMspRegister(0x164, 0x34);
    CHECK(r.b().readMspRegister(0x65) == 0x12);
    CHECK(r.b().readMspRegister(0x64) == 0x34);
    CHECK(r.m.msp.iar == 0x1234);
}

TEST_CASE("csp bridge: MB-26 RMPRB with R1 = R2: the load stays, then R2 - 1")
{
    Rig r;
    r.b().writeMspRegister(0x6F, 0x4C);
    r.wr[2] = 0x006F;
    r.op4(0x4A92);
    CHECK(r.wr[2] == 0x4C6E);
}

// ---- the machine ---------------------------------------------------------------------------

namespace {

// A blank volume in a scratch folder, which is also the current folder, so
// the IPL ROS is looked for where none is.
struct MicrocodeScratch {
    std::filesystem::path dir, previous;
    configuration::EmulatorConfig cfg;

    MicrocodeScratch()
    {
        dir = std::filesystem::temp_directory_path() /
              ("sim36-microcode-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(dir);
        const auto volume = dir / "volume.img";
        {
            std::ofstream out(volume, std::ios::binary);
            for (int i = 0; i < 64 * 256; i++) out.put('\0');
        }
        previous = std::filesystem::current_path();
        std::filesystem::current_path(dir);
        cfg.volumePath = volume.string();
        cfg.volumeOverlay = true;
        cfg.volumeReadOnly = true;
        cfg.stationMultiplex = false;
        cfg.model = "5362";
        cfg.cspType = "microcode";
    }
    ~MicrocodeScratch()
    {
        std::error_code ec;
        std::filesystem::current_path(previous, ec);
        std::filesystem::remove_all(dir, ec);
    }
    MicrocodeScratch(const MicrocodeScratch&) = delete;
    MicrocodeScratch& operator=(const MicrocodeScratch&) = delete;
};

}  // namespace

TEST_CASE("csp bridge: csp_type microcode is known and supports the 5362 only")
{
    using configuration::CspKind;
    using configuration::CspTypeTable;
    CHECK(CspTypeTable::isKnown("microcode"));
    CHECK(CspTypeTable::kindOf("microcode") == CspKind::Microcode);
    CHECK(CspTypeTable::supportsModel("microcode", "5362"));
    CHECK_FALSE(CspTypeTable::supportsModel("microcode", "5364"));
    CHECK_FALSE(CspTypeTable::supportsModel("microcode", "advanced36"));
    CHECK(CspTypeTable::supportsModel("advanced36", "5362"));
}

TEST_CASE("csp bridge: a 5362 with csp_type microcode constructs, and without its ROS cannot power on")
{
    MicrocodeScratch scratch;
    machine::Machine m(scratch.cfg);
    CHECK(m.controlProcessor().kind() == configuration::CspKind::Microcode);
    CHECK(m.controlProcessor().nativeModel() == nullptr);
    CHECK(dynamic_cast<MicrocodeControlProcessor*>(&m.controlProcessor()) != nullptr);
    CHECK(m.msp().stopped());
    CHECK(m.msp().hardwareSurfaces());

    std::string what;
    try {
        m.reset();
    } catch (const firmware::FirmwareError& e) {
        what = e.what();
    }
    CAPTURE(what);
    CHECK(what.find("8264791.bin") != std::string::npos);
    CHECK(what.find("fetch firmware") != std::string::npos);
    // Nothing was downloaded or written at power-on.
    CHECK_FALSE(std::filesystem::exists(scratch.dir / "8264791.bin"));
    CHECK(m.msp().stopped());
}

TEST_CASE("csp bridge: a configured ROS path that is not there is an error naming it")
{
    MicrocodeScratch scratch;
    const std::string missing = (scratch.dir / "elsewhere" / "rom.bin").string();
    scratch.cfg.firmwarePaths["5362"] = missing;
    machine::Machine m(scratch.cfg);
    std::string what;
    try {
        m.reset();
    } catch (const firmware::FirmwareError& e) {
        what = e.what();
    }
    CAPTURE(what);
    CHECK(what.find("rom.bin") != std::string::npos);
}

TEST_CASE("csp bridge: SB1 01 forces an MSP check: SB2 40 and 02, SB4 20, PEB 01 and a machine check (18.4)")
{
    Rig r;
    r.s.checksEnabled = true;
    const uint8_t before = r.b().readMspRegister(0x42);
    r.b().writeMspRegister(0x41, 0x01);
    CHECK(r.b().readMspRegister(0x42) == static_cast<uint8_t>(before | 0x42));
    CHECK(r.b().readMspRegister(0x44) == 0x20);
    CHECK(r.b().readMspRegister(0x45) == 0x00);
    CHECK(r.s.processorErrorByte == 0x01);
    CHECK(r.s.machineCheckPending);
    // A check reset drops 02; a second SB1 write without 01 raises nothing.
    r.s.machineCheckPending = false;
    r.b().writeMspRegister(0x46, 0x20);
    CHECK((r.b().readMspRegister(0x42) & 0x02) == 0);
    r.b().writeMspRegister(0x41, 0x40);
    CHECK_FALSE(r.s.machineCheckPending);
    // With checks disabled only the PEB records it.
    Rig off;
    off.s.checksEnabled = false;
    off.b().writeMspRegister(0x41, 0x01);
    CHECK(off.s.processorErrorByte == 0x01);
    CHECK_FALSE(off.s.machineCheckPending);
}

TEST_CASE("csp bridge: the microcode CSP's ATRs hold nine bits; FFFF protects as 1FF (18.4)")
{
    Rig r;
    CHECK(r.m.atrFormat() == machine::MachineState::AtrFormat::Nine);
    r.b().writeMspRegisterPair(0xC1, 0xA5A5);
    CHECK(r.b().readMspRegisterPair(0xC1) == 0x01A5);
    r.b().writeMspRegisterPair(0xC1, 0xFFFF);
    CHECK(r.m.atr[0xC1 - 0x80] == 0x01FF);
    int real = 0;
    CHECK_FALSE(r.m.translate(0x0800, 0xC0 - 0x80, false, real));   // page 1 through C1: protected
    r.b().writeMspRegister(0xC2, 0x77);                               // one byte: the low eight bits
    CHECK(r.m.atr[0xC2 - 0x80] == 0x0077);
}

TEST_CASE("csp bridge: a machine without the microcode CSP keeps the extended ATR format")
{
    machine::MachineState m{64 * 1024};
    CHECK(m.atrFormat() == machine::MachineState::AtrFormat::Extended);
}

TEST_CASE("csp bridge: a machine with more than 1 MB holds ATR bit 0200 as well (18.4)")
{
    Rig big(2048 * 1024);
    big.b().writeMspRegisterPair(0xC0, 0x0200);
    CHECK(big.b().readMspRegisterPair(0xC0) == 0x0200);
    big.b().writeMspRegisterPair(0xC0, 0xFFFF);
    CHECK(big.m.atr[0xC0 - 0x80] == 0x03FF);
    int real = 0;
    CHECK_FALSE(big.m.translate(0x0000, 0xC0 - 0x80, false, real));   // all held bits on: protected
    big.b().writeMspRegisterPair(0xC0, 0x0201);
    CHECK(big.m.translate(0x0010, 0xC0 - 0x80, false, real));
    CHECK(real == 0x100810);
    Rig small(1024 * 1024);
    small.b().writeMspRegisterPair(0xC0, 0x0200);
    CHECK(small.b().readMspRegisterPair(0xC0) == 0x0000);
}

TEST_CASE("csp bridge: a CSP access beyond installed storage sets SB4 10 and 02 (18.4)")
{
    Rig r;
    r.b().writeMspRegister(0xA7, 0x08);   // real, 64K bank 8: 512K, beyond the rig's 256K
    uint8_t v = 0;
    CHECK_FALSE(r.b().readMain(0x0000, v));
    CHECK((r.b().readMspRegister(0x44) & 0x12) == 0x12);
}


TEST_CASE("csp bridge: the CSP's MSP reset requests level 5 until SB1 10; a power-on reset does not (18.4)")
{
    Rig r;
    CHECK_FALSE(r.b().hardware().levelFiveRequest());
    r.b().resetMsp();
    CHECK_FALSE(r.b().hardware().levelFiveRequest());
    r.s.externalIl5Enabled = true;
    r.s.il5InterruptEnabled = true;
    r.b().resetMspByCsp();
    CHECK(r.b().hardware().levelFiveRequest());
    CHECK(r.s.request[5]);
    r.s.request[5] = false;
    r.b().writeMspRegister(0x41, 0x10);
    CHECK_FALSE(r.b().hardware().levelFiveRequest());
}

TEST_CASE("csp bridge: a register byte written with bad parity keeps it for the MSP until rewritten (18.4)")
{
    Rig r;
    r.b().writeMspRegisterPair(0x69, 0x120E);
    r.b().markMspRegisterBadParity(0x69);
    CHECK(r.b().hardware().indexRegisterBadParity(1));
    r.b().writeMspRegisterPair(0x69, 0x000E);
    CHECK_FALSE(r.b().hardware().indexRegisterBadParity(1));
}

TEST_CASE("csp bridge: a register-space address with bad parity sets SB5 01 on a read, SB4 80 on a write, 83 for its low byte (18.4)")
{
    Rig r;
    r.b().mspAddressParityCheck(false, false);
    CHECK(r.b().readMspRegister(0x45) == 0x01);
    CHECK(r.b().readMspRegister(0x44) == 0x00);
    CHECK((r.b().readMspRegister(0x42) & 0x02) != 0);
    r.b().writeMspRegister(0x46, 0x20);   // check reset
    r.b().mspAddressParityCheck(true, false);
    CHECK(r.b().readMspRegister(0x44) == 0x80);
    CHECK(r.b().readMspRegister(0x45) == 0x00);
    r.b().writeMspRegister(0x46, 0x20);
    r.b().mspAddressParityCheck(true, true);
    CHECK(r.b().readMspRegister(0x44) == 0x83);
    CHECK(r.b().readMspRegister(0x45) == 0x00);
}

TEST_CASE("csp bridge: with register 36 bit 80 a CSP storage access is not valid (SB4 10) (18.4)")
{
    Rig r;
    CHECK(r.b().writeMain(0x0100, 0x11));
    r.b().writeMspRegister(0x36, 0x80);
    CHECK_FALSE(r.b().writeMain(0x0100, 0x22));
    CHECK((r.b().readMspRegister(0x44) & 0x10) != 0);
    CHECK(r.m.readByte(0x0100) == 0x11);
    r.b().writeMspRegister(0x46, 0x20);
    r.b().writeMspRegister(0x36, 0x00);
    CHECK(r.b().writeMain(0x0100, 0x22));
}

TEST_CASE("csp bridge: main storage taking a bad-parity byte sets SB4 08 and records the frame in 35/34 (18.4)")
{
    Rig r(2 * 1024 * 1024);
    CHECK(r.b().writeMain(0x0100, 0x11));   // real, PCSP 00
    r.b().mainStorageDataParityCheck(0x0100);
    CHECK((r.b().readMspRegister(0x44) & 0x08) != 0);
    CHECK(r.b().readMspRegisterPair(0x35) == 0x0000);
    r.b().writeMspRegister(0xA7, 0x10);      // real, high bits 10: 100000 + address
    CHECK(r.b().writeMain(0x0100, 0x11));
    r.b().mainStorageDataParityCheck(0x0100);
    CHECK(r.b().readMspRegisterPair(0x35) == 0x0200);
}

TEST_CASE("csp bridge: CMR code 2 translates CSP accesses through the ATRs at 80 (18.4)")
{
    Rig r(2 * 1024 * 1024);
    r.b().writeMspRegisterPair(0x80, 0x0005);   // ATR 80: frame 5
    r.b().writeMspRegister(0x3E, 0x04);         // CMR code 2
    r.b().writeMspRegister(0xA7, 0x80);         // translate
    CHECK(r.b().writeMain(0x0010, 0x5A));
    CHECK(r.m.readByte(5 * 2048 + 0x10) == 0x5A);
}

namespace {

// Store a halfword at 0100 the way the CSP does, a byte at a time, with the
// given bytes arriving with bad parity; then read it back.
struct EccProbe {
    uint16_t value = 0;
    uint8_t sb4 = 0;
    bool check = false;
};

EccProbe eccRoundTrip(Rig& r, uint16_t w, bool badHigh, bool badLow, uint8_t sb6 = 0x1C)
{
    r.b().writeMspRegister(0x46, sb6);
    CHECK(r.b().writeMain(0x0100, static_cast<uint8_t>(w >> 8)));
    if (badHigh) r.b().mainStorageDataParityCheck(0x0100);
    CHECK(r.b().writeMain(0x0101, static_cast<uint8_t>(w)));
    if (badLow) r.b().mainStorageDataParityCheck(0x0101);
    r.b().writeMspRegister(0x46, static_cast<uint8_t>((sb6 & 0x0C) | 0x20));   // ECC mode off, check reset
    (void)r.b().takeMainStorageCheck();
    EccProbe p;
    uint8_t hi = 0, lo = 0;
    CHECK(r.b().readMain(0x0100, hi));
    p.check = r.b().takeMainStorageCheck();
    CHECK(r.b().readMain(0x0101, lo));
    p.check = r.b().takeMainStorageCheck() || p.check;
    p.value = static_cast<uint16_t>((hi << 8) | lo);
    p.sb4 = r.b().readMspRegister(0x44);
    return p;
}

int bitsDiffering(uint16_t a, uint16_t b)
{
    int n = 0;
    for (uint16_t x = a ^ b; x != 0; x &= static_cast<uint16_t>(x - 1)) ++n;
    return n;
}

}  // namespace

TEST_CASE("csp bridge: stores outside ECC mode leave no ECC error behind (18.4)")
{
    Rig r(2 * 1024 * 1024);
    for (uint16_t w : std::initializer_list<uint16_t>{0x0000, 0x0001, 0x8000, 0x1234, 0xFFFF}) {
        const EccProbe p = eccRoundTrip(r, w, false, false, 0x0C);
        CHECK(p.value == w);
        CHECK_FALSE(p.check);
        CHECK((p.sb4 & 0x0C) == 0);
    }
}

TEST_CASE("csp bridge: ECC mode with good parity gives either no error or an uncorrectable one (18.4)")
{
    Rig r(2 * 1024 * 1024);
    int clean = 0, uncorrectable = 0;
    for (int w = 0; w < 0x10000; w += 7) {
        const EccProbe p = eccRoundTrip(r, static_cast<uint16_t>(w), false, false);
        CHECK(p.value == w);   // nothing is "corrected"
        if (!p.check) { ++clean; CHECK((p.sb4 & 0x0C) == 0); }
        else { ++uncorrectable; CHECK((p.sb4 & 0x0C) == 0x04); }
    }
    CHECK(clean > 0);
    CHECK(uncorrectable > clean);
}

TEST_CASE("csp bridge: ECC mode with one bad-parity byte gives a single-bit correction or an uncorrectable error (18.4)")
{
    Rig r(2 * 1024 * 1024);
    std::set<uint16_t> flipped;
    int checkBitOnly = 0, uncorrectable = 0;
    for (int w = 0; w < 0x10000; w += 3) {
        const EccProbe p = eccRoundTrip(r, static_cast<uint16_t>(w), false, true);
        CHECK(p.check);   // never clean
        if ((p.sb4 & 0x08) != 0) {
            CHECK((p.sb4 & 0x0C) == 0x0C);
            CHECK(bitsDiffering(p.value, static_cast<uint16_t>(w)) <= 1);
            if (p.value == w) ++checkBitOnly;
            else flipped.insert(static_cast<uint16_t>(p.value ^ w));
        } else {
            CHECK((p.sb4 & 0x0C) == 0x04);
            CHECK(p.value == w);
            ++uncorrectable;
        }
    }
    CHECK(flipped.size() == 16);   // every data bit can be the one corrected
    CHECK(checkBitOnly > 0);
    CHECK(uncorrectable > 0);
    // The bad byte's side does not matter for that.
    const EccProbe hi = eccRoundTrip(r, 0x0000, true, false);
    CHECK(hi.check);
}

TEST_CASE("csp bridge: an ECC error is reported only with SB6 08 or 04, is corrected regardless, and goes once rewritten (18.4)")
{
    Rig r(2 * 1024 * 1024);
    // Find a pattern that one bad low byte turns into a data-bit correction.
    uint16_t w = 0;
    uint16_t corrected = 0;
    for (int v = 1; v < 0x10000; ++v) {
        const EccProbe p = eccRoundTrip(r, static_cast<uint16_t>(v), false, true);
        if ((p.sb4 & 0x08) != 0 && p.value != v) { w = static_cast<uint16_t>(v); corrected = p.value; break; }
    }
    REQUIRE(w != 0);
    const EccProbe quiet = eccRoundTrip(r, w, false, true, 0x10);
    CHECK_FALSE(quiet.check);
    CHECK(quiet.value == corrected);
    CHECK((quiet.sb4 & 0x0C) == 0);
    // An ordinary store over it, or a change of the data by anyone else, ends it.
    (void)eccRoundTrip(r, w, false, true);
    CHECK(r.b().writeMain(0x0100, static_cast<uint8_t>(w >> 8)));
    uint8_t b = 0;
    r.b().writeMspRegister(0x46, 0x2C);
    CHECK(r.b().readMain(0x0101, b));
    CHECK_FALSE(r.b().takeMainStorageCheck());
    (void)eccRoundTrip(r, w, false, true);
    r.m.writeByte(0x0100, static_cast<uint8_t>(~(w >> 8)));
    CHECK(r.b().readMain(0x0101, b));
    CHECK_FALSE(r.b().takeMainStorageCheck());
}

TEST_CASE("csp bridge: SB6 01 forces SB4 40 and an MSP check; a check reset clears it (18.4)")
{
    Rig r;
    r.s.checksEnabled = true;
    r.b().writeMspRegister(0x46, 0x01);
    CHECK(r.b().readMspRegister(0x44) == 0x40);
    CHECK(r.b().readMspRegister(0x45) == 0x00);
    CHECK((r.s.processorErrorByte & 0x01) != 0);
    r.b().writeMspRegister(0x46, 0x20);
    CHECK(r.b().readMspRegister(0x44) == 0x00);
}

TEST_CASE("csp bridge: with storage configured, an ATR or PACT naming storage beyond it is a storage exception (18.4)")
{
    Rig r(2 * 1024 * 1024);
    r.s.checksEnabled = true;
    // Unconfigured: no check, the ATR keeps its held bits.
    r.b().writeMspRegisterPair(0x81, 0x8001);
    CHECK(r.b().readMspRegister(0x44) == 0x00);
    r.b().writeMspRegister(0x36, 0x76);
    r.b().writeMspRegisterPair(0x81, 0x0123);
    const uint16_t kept = r.b().readMspRegisterPair(0x81);
    for (uint16_t v : std::initializer_list<uint16_t>{0x8000, 0x4000, 0x0400}) {
        r.s.processorErrorByte = 0;
        r.b().writeMspRegisterPair(0x81, v);
        CHECK(r.b().readMspRegister(0x44) == 0x01);
        CHECK((r.s.processorErrorByte & 0x01) != 0);
        CHECK(r.b().readMspRegisterPair(0x81) == kept);
        r.b().writeMspRegister(0x46, 0x20);
    }
    for (uint16_t v : std::initializer_list<uint16_t>{0x03FE, 0xFFFF, 0x0000}) {
        r.b().writeMspRegisterPair(0x81, v);
        CHECK(r.b().readMspRegister(0x44) == 0x00);
    }
    r.b().writeMspRegister(0xA3, 0x40);
    CHECK(r.b().readMspRegister(0x44) == 0x01);
    r.b().writeMspRegister(0x46, 0x20);
    for (uint8_t v : std::initializer_list<uint8_t>{0x10, 0x1F, 0x80}) {
        r.b().writeMspRegister(0xA3, v);
        CHECK(r.b().readMspRegister(0x44) == 0x00);
        CHECK(r.b().readMspRegister(0xA3) == v);
    }
}

TEST_CASE("csp bridge: M-04 an attachment's cycle steal goes through its I/O ATR group whatever PCSP says")
{
    Rig r;
    // I/O group 1 (base A0): page 8, logical 4000-47FF, at frame 0; task
    // group 0 and I/O group 0 leave page 8 where it is.
    r.m.atr[0xA8 - 0x80] = 0x0000;
    r.m.atr[0xC8 - 0x80] = 0x0008;
    r.m.atr[0xE8 - 0x80] = 0x0003;
    SUBCASE("PCSP off: the CSP's own access is real, the cycle steal still translates")
    {
        r.b().writeMspRegister(0xA7, 0x00);
        uint8_t v = 0x5A;
        CHECK(r.b().cycleStealMain(0x4400, 0xA0, true, v));
        CHECK(r.m.readByte(0x000400) == 0x5A);
        CHECK(r.m.readByte(0x004400) == 0x00);
        uint8_t back = 0;
        CHECK(r.b().readMain(0x0400, back));   // the CSP's own real access finds it there
        CHECK(back == 0x5A);
    }
    SUBCASE("PCSP on: the same; and the group is the attachment's, not the CMR's")
    {
        r.b().writeMspRegister(0xA7, 0x80);
        uint8_t v = 0x66;
        CHECK(r.b().cycleStealMain(0x4401, 0xE0, true, v));
        CHECK(r.m.readByte(0x001C01) == 0x66);
        v = 0;
        CHECK(r.b().cycleStealMain(0x4401, 0xE0, false, v));
        CHECK(v == 0x66);
    }
    SUBCASE("a protected I/O ATR refuses the cycle steal")
    {
        r.m.atr[0xA8 - 0x80] = 0xFFFF;
        uint8_t v = 1;
        CHECK_FALSE(r.b().cycleStealMain(0x4400, 0xA0, true, v));
    }
}
