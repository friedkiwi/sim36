// The work station controller on the microcode CSP's channel: the bus
// coupler at C0, the controller processor (CSP/I) behind it and the twinax
// adapter below that.
//
// The behaviours are the ones the 5362's own bus coupler and adapter tests
// accept (docs/hardware-csp.md section 18.2 names them), written as our own
// tests: the programs are a few words of our own, the stations a fake.
// Nothing here is IBM code.
#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "Processors/Microcode/BusCoupler.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspProcessorControl.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/ServiceProcessor.h"
#include "Processors/Microcode/TwinaxAdapter.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Processors/Microcode/TwinaxStation.h"

using namespace sim36::processors::microcode;

namespace {

// ---- instruction words ---------------------------------------------------------
// LI r.byte,imm; op B I/O forms (B M f h rrr); B aaa; processor loads.
uint16_t li(int r, bool high, uint8_t imm)
{
    return static_cast<uint16_t>(0xA000 | (high ? 0x0800 : 0) | (r << 8) | imm);
}
uint16_t opB(uint8_t m, uint8_t f, int r, bool high = false)
{
    return static_cast<uint16_t>(0xB000 | (m << 8) | (f << 4) | (high ? 8 : 0) | r);
}
uint16_t iol(uint8_t m, int r) { return opB(m, 0x0, r); }
uint16_t ios(uint8_t m, int r) { return opB(m, 0x4, r); }
uint16_t iocl(uint8_t m, int r) { return opB(m, 0x8, r); }
uint16_t branchTo(uint16_t a) { return static_cast<uint16_t>(a & 0x0FFF); }
constexpr uint16_t kWait = 0xBFAE;               // processor load F,E
constexpr uint16_t kEnableInterrupts = 0xBEA5;   // processor load E,5

// The CSP/S's level 4 registers (P3 layout): WR0-7 LSR 30-37, MAR 2C; level
// 3's WR4-7 LSR 24-27.
constexpr uint8_t kL4Wr0 = 0x30;
constexpr uint8_t kL4Mar = 0x2C;

struct FakeMspControl final : CspMspControl {
    void resetMsp() override {}
    void startMsp() override {}
    void setStopLatch(bool) override {}
    void setTemporaryStopRequest(bool) override {}
    void setStepMode(bool) override {}
    uint8_t readRegister(uint16_t) override { return 0; }
    void writeRegister(uint16_t, uint8_t) override {}
};

struct FakeMain final : CspMspPort {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x10000, 0);
    uint16_t regs[0x200] = {};
    uint8_t readMspRegister(uint16_t) override { return 0; }
    void writeMspRegister(uint16_t, uint8_t) override {}
    uint16_t readMspRegisterPair(uint16_t a) override { return regs[a & 0x1FF]; }
    void writeMspRegisterPair(uint16_t a, uint16_t v) override { regs[a & 0x1FF] = v; }
    bool readMain(uint16_t a, uint8_t& v) override { v = bytes[a]; return true; }
    bool writeMain(uint16_t a, uint8_t v) override { bytes[a] = v; return true; }
};

// A display station that answers a poll with one status frame, and records
// what it was sent.
struct FakeStation final : TwinaxStation {
    uint8_t addr;
    bool on = true;
    std::vector<std::vector<uint8_t>> received;
    explicit FakeStation(uint8_t a) : addr(a) {}
    uint8_t address() const override { return addr; }
    bool present() const override { return on; }
    std::vector<TwinaxFrame> receive(const std::vector<uint8_t>& frames) override
    {
        received.push_back(frames);
        if (!on) return {};
        if (frames[0] == 0x10) return {TwinaxFrame{0x00, addr}};   // poll: status 00, from this station
        return {};
    }
    void setPower(bool p) override { on = p; }
};

// A 5362 CSP/S with the work station controller at C0 on its channel.
struct Rig {
    CspFamily family = CspFamily::forModel("5362");
    CspState s;
    ControlStore cs{0x10000};
    FakeMain main;
    FakeMspControl mspControl;
    PanelServiceProcessor panel{family};
    Channel channel{s, family};
    CspProcessorControl control{s, family, mspControl, panel};
    CspCore core{s, cs, family, main, channel, control};
    TwinaxCabling cabling;
    BusCoupler* bc = nullptr;
    std::vector<uint8_t> machineChecks;

    explicit Rig(CspCycleStealPort* steal = nullptr)
    {
        channel.setCore(&core);
        control.setChannel(&channel);
        BusCouplerHost host;
        host.state = &s;
        host.controlStore = &cs;
        host.family = &family;
        host.mainStorage = &main;
        host.cycleSteal = steal;
        host.clock = &control;
        host.machineCheck = [this](uint8_t peb) {
            machineChecks.push_back(peb);
            core.machineCheck(peb);
        };
        auto coupler = std::make_unique<BusCoupler>(0xC0, host, &cabling);
        bc = coupler.get();
        channel.attach(std::move(coupler));
        core.reset();
    }
    ControllerProcessor& cspi() { return bc->controller(); }
    void load(uint16_t at, const std::vector<uint16_t>& words) { cs.load(at, words); }
    // The coupler's commands as the CSP/S's channel delivers them.
    void l(uint8_t m, uint8_t v) { channel.ioLoad(0xC0, m, v); }
    uint8_t sense(uint8_t m) { return channel.ioSense(0xC0, m); }
    void cl(uint8_t m, uint8_t v) { channel.ioControlLoad(0xC0, m, v); }
    uint64_t run(uint64_t n) { return core.run(n); }
};

}  // namespace

TEST_CASE("work station controller: the test programs decode as they say")
{
    CHECK(CspInstructionSet::disassemble(CspInstructionSet::decode(li(1, false, 0x80), 0, CspConvention::P3),
                                         CspConvention::P3)
              .rfind("LI", 0) == 0);
    for (uint16_t w : {iol(1, 1), ios(2, 2), iocl(1, 1)}) {
        const CspInstruction in = CspInstructionSet::decode(w, 0, CspConvention::P3);
        CAPTURE(w);
        CHECK(in.defined);
    }
    CHECK(CspInstructionSet::decode(iol(1, 1), 0, CspConvention::P3).operation == CspOperation::IoLoad);
    CHECK(CspInstructionSet::decode(ios(2, 2), 0, CspConvention::P3).operation == CspOperation::IoSense);
    CHECK(CspInstructionSet::decode(iocl(1, 1), 0, CspConvention::P3).operation == CspOperation::IoControlLoad);
    CHECK(CspInstructionSet::decode(kWait, 0, CspConvention::P3).operation == CspOperation::ProcessorLoad);
}

// ---- the coupler's own registers (the buffers, counter, configuration and
// request latch tests) ---------------------------------------------------------

TEST_CASE("work station controller: the initialisation broadcast and C0 answer without a channel error")
{
    Rig r;
    r.channel.ioLoad(0xF0, 0xC, 0x40);   // select the work station attachment
    r.channel.ioControlLoad(0xF0, 0x1, 0x80);
    r.cl(0x5, 0x08);
    r.cl(0x3, 0x3A);
    CHECK(r.s.channelErrorByte == 0x00);
    CHECK(r.machineChecks.empty());
    // A device nothing answers is still absent.
    r.channel.ioLoad(0x90, 0x1, 0x00);
    CHECK(r.s.channelErrorByte == 0x40);
}

TEST_CASE("work station controller: data buffers, the counter and the coupler reset")
{
    Rig r;
    r.l(0x1, 0x5A);
    r.l(0x2, 0xA5);
    CHECK(r.sense(0x1) == 0x5A);
    CHECK(r.sense(0x0) == 0xA5);
    // Count high bits 07 and DB1 make the 11-bit counter; IOCL 5 88 steps it
    // down, after which IOS 0 / 1 read it.
    r.l(0x5, 0x03);
    r.l(0x1, 0x00);
    r.cl(0x5, 0x88);
    CHECK(r.sense(0x0) == 0x02);
    CHECK(r.sense(0x1) == 0xFF);
    // IOCL 0 resets the buffers while the CSP/I is held.
    r.cl(0x0, 0x00);
    CHECK(r.sense(0x1) == 0x00);
    CHECK(r.sense(0x0) == 0x00);
}

TEST_CASE("work station controller: configuration, presence probe and the level's SILSB bit")
{
    Rig r;
    // IPL values for C0: IOS 4 bit from IOCL 3 bits 3-5, SILSB bit from bits 0-2.
    CHECK(r.sense(0x4) == 0x01);
    r.cl(0x3, 0x08);
    CHECK(r.sense(0x4) == 0x40);
    r.cl(0x3, 0x3A);
    // The presence probe: IOCL E's byte comes back on IOS E.
    r.cl(0xE, 0x40);
    CHECK(r.sense(0xE) == 0x40);
    // A request with the master enable on: level 4, SILSB at 40 answers 20.
    r.l(0x6, 0x01);
    r.cl(0x6, 0x02);
    CHECK(r.sense(0x2) == 0x02);
    r.channel.advance(1);   // the line sets the latch at the channel's sample
    CHECK(r.s.request[4]);
    CHECK(r.channel.senseInterruptLevelStatus(0x40) == 0x20);
    CHECK(r.channel.senseInterruptLevelStatus(0x20) == 0x00);
    // IOL 3 resets it.
    r.l(0x3, 0x00);
    CHECK_FALSE(r.s.request[4]);
    CHECK(r.sense(0x2) == 0x00);
}

TEST_CASE("work station controller: without the master enable the request does not reach the level")
{
    Rig r;
    r.cl(0x6, 0x02);   // the request latch toggles on
    CHECK(r.sense(0x2) == 0x02);
    r.channel.advance(1);
    CHECK_FALSE(r.s.request[4]);
    r.l(0x6, 0x01);
    r.channel.advance(1);
    CHECK(r.s.request[4]);
    // Turning the master enable off is not a reset of the request: the
    // level keeps it, so a handler that masks first runs on to its IOL 3.
    r.l(0x7, 0x01);
    CHECK(r.s.request[4]);
    r.l(0x3, 0x00);
    CHECK_FALSE(r.s.request[4]);
}

TEST_CASE("work station controller: a handler that masks, then resets the request, leaves nothing to re-enable")
{
    Rig r;
    // A condition A request, taken with the master and A enables on.
    r.l(0x6, 0x09);
    r.cl(0x6, 0x02);
    r.channel.advance(1);
    CHECK(r.s.request[4]);
    // The handler: master off, then IOL 3.
    r.l(0x7, 0x01);
    CHECK(r.s.request[4]);
    r.l(0x3, 0x00);
    CHECK_FALSE(r.s.request[4]);
    CHECK(r.sense(0x2) == 0x00);
    // Back on with the same enables: no stale request comes back.
    r.l(0x6, 0x09);
    r.channel.advance(1);
    CHECK_FALSE(r.s.request[4]);
}

// ---- cycle steal (the cycle steal pointer test) ----------------------------------

TEST_CASE("work station controller: the tag names the CSP/S's address register and the count moves it by words")
{
    Rig r;
    const CspRegisterFile regs(r.s, r.family);
    r.load(0x0400, {0x1122, 0x3344});
    // Tag 08 (control storage), bits 30 = k: IL4 WR4 + k.
    for (int k = 0; k < 4; ++k) r.s.lsr[regs.workRegister(CspLevel::L4, 4 + k)] = 0x0400;
    r.l(0x0, 0x28);   // k = 2: WR6
    r.l(0x5, 0x80);
    r.cl(0x2, 0x01);   // one byte: the register moves one word
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L4, 6)] == 0x0401);
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L4, 4)] == 0x0400);
    CHECK((r.cspi().controlStore().word(0x0000) >> 8) == 0x11);
    r.cl(0x2, 0x02);   // two bytes: one word again
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L4, 6)] == 0x0402);
    CHECK(r.sense(0x2) == 0x80);   // op end
    // Tag bit 40: the alternate level, IL3.
    r.s.lsr[regs.workRegister(CspLevel::L3, 7)] = 0x0400;
    r.l(0x0, 0x78);
    r.cl(0x2, 0x04);
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L3, 7)] == 0x0402);
    // Count high 08: nothing moves.
    r.l(0x5, 0x08);
    r.cl(0x2, 0x01);
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L3, 7)] == 0x0402);
}

TEST_CASE("work station controller: no cycle steal from the machine-check level")
{
    Rig r;
    const uint8_t wr4 = CspRegisterFile(r.s, r.family).workRegister(CspLevel::L4, 4);
    r.s.lsr[wr4] = 0x0100;
    r.s.level = CspLevel::MachineCheck;
    r.l(0x0, 0x08);
    r.l(0x5, 0x80);
    r.cl(0x2, 0x02);
    CHECK(r.s.lsr[wr4] == 0x0100);
    CHECK(r.sense(0x2) == 0x00);
}

TEST_CASE("work station controller: tag bit 08 clear moves bytes from main storage")
{
    Rig r;
    const uint8_t wr4 = CspRegisterFile(r.s, r.family).workRegister(CspLevel::L4, 4);
    r.main.bytes[0x1800] = 0xC1;
    r.main.bytes[0x1801] = 0xC2;
    r.main.bytes[0x1802] = 0xC3;
    r.s.lsr[wr4] = 0x1800;
    r.l(0x0, 0x00);
    r.l(0x5, 0x80);
    r.cl(0x2, 0x03);
    CHECK(r.s.lsr[wr4] == 0x1803);   // by bytes
    CHECK(r.cspi().controlStore().word(0) == 0xC1C2);
    CHECK((r.cspi().controlStore().word(1) >> 8) == 0xC3);
    // And back, count high 40.
    r.s.lsr[wr4] = 0x2000;
    r.cspi().state().lsr[ControllerProcessor::kLoadAddressLsr] = 0;
    r.l(0x5, 0xC0);
    r.cl(0x2, 0x02);
    CHECK(r.main.bytes[0x2000] == 0xC1);
    CHECK(r.main.bytes[0x2001] == 0xC2);
}

namespace {
// Our own stand-in for the I/O address translation: group E0 maps the
// logical page 58xx onto real 10xx; every access records its group.
struct FakeSteal final : CspCycleStealPort {
    std::vector<uint8_t> real = std::vector<uint8_t>(0x10000, 0);
    std::vector<uint8_t> groups;
    bool cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value) override
    {
        groups.push_back(atrGroup);
        uint16_t at = address;
        if (atrGroup == 0xE0 && (address & 0xF800) == 0x5800) at = static_cast<uint16_t>(0x1000 | (address & 0x07FF));
        if (write) real[at] = value;
        else value = real[at];
        return true;
    }
};
}  // namespace

TEST_CASE("work station controller: a block to or from main storage goes through the I/O ATRs, group E0")
{
    FakeSteal steal;
    Rig r(&steal);
    const uint8_t wr4 = CspRegisterFile(r.s, r.family).workRegister(CspLevel::L4, 4);
    steal.real[0x1008] = 0x5A;
    steal.real[0x1009] = 0xA5;
    r.main.bytes[0x5808] = 0xEE;   // the untranslated address must not be read
    r.s.lsr[wr4] = 0x5808;
    r.l(0x0, 0x00);
    r.l(0x5, 0x80);
    r.cl(0x2, 0x02);
    CHECK(r.cspi().controlStore().word(0) == 0x5AA5);
    // And back to main storage: the translated page gets the bytes.
    r.s.lsr[wr4] = 0x5810;
    r.cspi().state().lsr[ControllerProcessor::kLoadAddressLsr] = 0;
    r.l(0x5, 0xC0);
    r.cl(0x2, 0x02);
    CHECK(steal.real[0x1010] == 0x5A);
    CHECK(steal.real[0x1011] == 0xA5);
    CHECK(r.main.bytes[0x5810] == 0x00);
    REQUIRE(!steal.groups.empty());
    for (uint8_t g : steal.groups) CHECK(g == 0xE0);
}

TEST_CASE("work station controller: a count of zero moves the full 2048 bytes")
{
    Rig r;
    const uint8_t wr4 = CspRegisterFile(r.s, r.family).workRegister(CspLevel::L4, 4);
    for (int i = 0; i < 0x800; ++i) r.main.bytes[0x0400 + i] = static_cast<uint8_t>(i * 7 + 1);
    r.s.lsr[wr4] = 0x0400;
    r.l(0x0, 0x82);    // main storage
    r.l(0x5, 0x80);    // count high 0
    r.cl(0x2, 0x00);   // count low 0: the whole 2048
    CHECK(r.s.lsr[wr4] == 0x0C00);
    CHECK(r.cspi().state().lsr[ControllerProcessor::kLoadAddressLsr] == 0x0400);   // 1024 words
    CHECK((r.cspi().controlStore().word(0) >> 8) == 0x01);
    CHECK((r.cspi().controlStore().word(0x03FF) & 0xFF) == static_cast<uint8_t>(0x7FF * 7 + 1));
    // The next block goes on where this one ended.
    r.main.bytes[0x0C00] = 0xAB;
    r.cl(0x2, 0x01);
    CHECK((r.cspi().controlStore().word(0x0400) >> 8) == 0xAB);
}

// ---- the CSP/I: load, start, cycle steal both ways, condition A and the IL4
// op end (the controller processor program load test) ------------------------------

namespace {

// The CSP/I's program: DB1 = AA, a 4-byte block from its LSR 15 (count high
// bits 30 = 1) to the CSP/S's IL4 WR5, condition A, wait.  Words 10-11 are
// the data.
std::vector<uint16_t> controllerProgram()
{
    std::vector<uint16_t> p = {
        li(0, false, 0xF0),   // 00 WR0 = F0, the coupler's controller side
        li(1, false, 0xAA),   // 01
        iol(0x1, 1),          // 02 DB1 = AA
        li(1, false, 0x1A),   // 03 tag 1A: control storage, WR4 + 1, op end to the CSP/S
        iol(0x0, 1),          // 04
        li(1, false, 0x50),   // 05 count high 50: to the CSP/S, from LSR 15
        iol(0x5, 1),          // 06
        li(1, false, 0x04),   // 07
        iocl(0x2, 1),         // 08 4 bytes
        iocl(0x5, 1),         // 09 condition A
        kWait,                // 0A
        0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
        0xBEEF, 0xCAFE,       // 10-11
    };
    return p;
}

// The CSP/S's program: reset the CSP/I, load it from CS 0100 by cycle steal
// (tag 8A, LSR 34), start it, enable op end and condition A, enable
// interrupts, loop.  Its level 4 handler at 0040 reads IOS 2 and DB1 and
// resets the request.
void loadHostProgram(Rig& r)
{
    r.load(0x0000, {
                       li(0, false, 0xC0),                 // 00
                       li(1, false, 0x80), iocl(0x1, 1),   // 01 reset and hold
                       li(1, false, 0x40), iocl(0x1, 1),   // 03 load mode
                       li(1, false, 0x8A), iol(0x0, 1),    // 05 tag 8A
                       li(1, false, 0x80), iol(0x5, 1),    // 07 count high 80
                       li(1, false, 0x24), iocl(0x2, 1),   // 09 36 bytes
                       li(1, false, 0x80), iocl(0x6, 1),   // 0B reset op end
                       li(1, false, 0x20), iocl(0x1, 1),   // 0D start
                       li(1, false, 0x0B), iol(0x6, 1),    // 0F master, op end, A
                       kEnableInterrupts,                  // 11
                       branchTo(0x0012),                   // 12 loop
                   });
    r.load(0x0040, {
                       li(0, false, 0xC0),   // 40
                       ios(0x2, 2),          // 41 IOS 2 -> WR2 low
                       ios(0x1, 3),          // 42 DB1 -> WR3 low
                       li(1, false, 0x84),   // 43
                       iocl(0x6, 1),         // 44 reset op end and condition A
                       iol(0x3, 1),          // 45 reset the request: the level ends
                       kWait,                // 46 not reached
                   });
    r.load(0x0100, controllerProgram());
    const CspRegisterFile regs(r.s, r.family);
    r.s.lsr[regs.workRegister(CspLevel::L4, 4)] = 0x0100;   // the load's source
    r.s.lsr[regs.workRegister(CspLevel::L4, 5)] = 0x0200;   // where the CSP/I's block lands
    r.s.lsr[kL4Mar] = 0x0040;
    r.cspi().state().lsr[ControllerProcessor::kLoadAddressLsr + 1] = 0x0010;   // the CSP/I's source
}

}  // namespace

TEST_CASE("work station controller: the CSP/S loads the CSP/I, starts it, and takes its op end on level 4")
{
    Rig r;
    loadHostProgram(r);
    r.run(0x11);   // through the start and the enables
    ControllerProcessor& c = r.cspi();
    // The load: 18 words at CSP/I 0000, its LSR 14 past them; then its own
    // block of 2 words from LSR 15; the start ran it to its wait inside the
    // IOCL 1 20.
    CHECK(c.controlStore().word(0x000A) == kWait);
    CHECK(c.waiting());
    CHECK(c.state().lsr[ControllerProcessor::kLoadAddressLsr] == 0x0012);
    CHECK(c.state().lsr[ControllerProcessor::kLoadAddressLsr + 1] == 0x0012);
    CHECK(r.cs.word(0x0200) == 0xBEEF);
    CHECK(r.cs.word(0x0201) == 0xCAFE);
    const CspRegisterFile regs(r.s, r.family);
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L4, 5)] == 0x0202);
    CHECK(r.s.lsr[regs.workRegister(CspLevel::L4, 4)] == 0x0112);
    // The CSP/S's clock waited for the CSP/I's run.
    CHECK(r.s.clockTime >= (r.s.instructions + c.state().instructions - 1) * kCspTenthNanosPerInstruction);

    r.run(10);
    // Level 4 ran: IOS 2 = op end, condition A, request; DB1 = AA; the
    // request reset ended the level.
    CHECK((r.s.lsr[kL4Wr0 + 2] & 0xFF) == 0xA2);
    CHECK((r.s.lsr[kL4Wr0 + 3] & 0xFF) == 0xAA);
    CHECK_FALSE(r.s.request[4]);
    CHECK(r.s.level == CspLevel::Main);
    CHECK(r.s.stop == CspStop::None);
}

TEST_CASE("work station controller: IOCL 1 20 again resumes the CSP/I after its wait; 80 resets it with Equal on")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    // CSP/I: LI r1.low,01; wait; LI r1.low,02; wait.
    c.controlStore().load(0, {li(1, false, 0x01), kWait, li(1, false, 0x02), kWait});
    r.channel.ioControlLoad(0xC0, 0x1, 0x80);
    CHECK(c.held());
    CHECK(c.state().conditions[0].equal);
    r.cl(0x1, 0x20);
    CHECK(c.waiting());
    CHECK((c.state().lsr[1] & 0xFF) == 0x01);
    r.cl(0x1, 0x00);   // changes nothing
    CHECK(c.waiting());
    r.cl(0x1, 0x20);
    CHECK((c.state().lsr[1] & 0xFF) == 0x02);
    CHECK(c.state().lsr[0x08] == 0x0004);   // past the second wait
    // Two or more of 80/40/20 select a register: no reset, no start.
    r.cl(0x1, 0xE0);
    CHECK(c.waiting());
    r.cl(0x1, 0x80);
    CHECK(c.held());
    CHECK(c.state().lsr[0x08] == 0x0000);
}

TEST_CASE("work station controller: a CSP/I that does not wait runs on, one instruction per CSP/S instruction")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    c.controlStore().load(0, {branchTo(0x0000)});   // B * forever
    r.load(0x0000, {li(0, false, 0xC0), li(1, false, 0x20), iocl(0x1, 1), branchTo(0x0003)});
    r.run(3);
    CHECK(c.running());
    const uint64_t afterStart = c.state().instructions;
    CHECK(afterStart == BusCoupler::kStartBudget);
    // It ran ahead of the CSP/S: it waits for the CSP/S's clock to catch up.
    r.run(1000);
    CHECK(c.state().instructions == afterStart);
    r.run(BusCoupler::kStartBudget);
    const uint64_t level = c.state().instructions;
    r.run(10);
    CHECK(c.state().instructions == level + 10);
}

TEST_CASE("work station controller: the CSP/I's own conditions, level 5 request and DB loads")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    // CSP/I: WR0 = F0; enable master + the CSP/S's 01 attention (10);
    // enable its level 5 and interrupts; wait.
    c.controlStore().load(0, {li(0, false, 0xF0), li(1, false, 0x11), iol(0x6, 1), 0xBEA5, kWait});
    c.state().il5InterruptEnabled = true;
    r.cl(0x1, 0x20);
    CHECK(c.waiting());
    CHECK_FALSE(c.state().request[5]);
    r.cl(0x7, 0x01);   // CSP/S attention 01 -> CSP/I condition 10
    r.channel.advance(1);
    CHECK(c.state().request[5]);
}

TEST_CASE("work station controller: IOCL 7 raises the CSP/I's conditions in reverse bit order")
{
    // The CSP/I reads its IOS 2 at F0: each attention bit shows as one
    // condition, and the same bit of its own IOCL 6 resets 01, 02 and 04.
    const struct {
        uint8_t attention;
        uint8_t condition;
    } cases[] = {{0x01, 0x10}, {0x02, 0x08}, {0x04, 0x04}, {0x08, 0x02}};
    for (const auto& k : cases) {
        Rig r;
        ControllerProcessor& c = r.cspi();
        // CSP/I: WR0 = F0; IOS 2 into r1; wait.
        c.controlStore().load(0, {li(0, false, 0xF0), kWait, ios(0x2, 1), kWait});
        r.cl(0x1, 0x20);
        r.cl(0x7, k.attention);
        r.cl(0x1, 0x20);   // resume: it senses IOS 2
        CHECK((c.state().lsr[1] & 0xFF) == k.condition);
    }
    // Its IOCL 6 02 resets the new-command condition.
    Rig r;
    ControllerProcessor& c = r.cspi();
    c.controlStore().load(0, {li(0, false, 0xF0), li(1, false, 0x02), kWait, iocl(0x6, 1), ios(0x2, 1), kWait});
    r.cl(0x1, 0x20);
    r.cl(0x7, 0x02);
    r.cl(0x1, 0x20);
    CHECK((c.state().lsr[1] & 0xFF) == 0x00);
}

// ---- transparent mode and the adapter's latches (the adapter reset and latch
// tests) -----------------------------------------------------------------------

TEST_CASE("work station controller: transparent mode with DB1 C8 reaches the adapter; IOL E leaves it")
{
    Rig r;
    r.l(0x1, 0xC8);
    r.cl(0x5, 0x18);
    // After reset every latch and status bit is clear (the timer bit aside).
    r.cl(0xF, 0x00);
    CHECK(r.sense(0x1) == 0x00);
    CHECK(r.sense(0x2) == 0x00);
    CHECK((r.sense(0x3) & ~0x10) == 0x00);
    // The spare latch, diagnostic mode (with op active) and the program
    // request set and reset.
    r.cl(0x5, 0x00);
    CHECK(r.sense(0x1) == 0x80);
    r.l(0x0, 0x00);
    CHECK(r.sense(0x1) == 0xC0);
    CHECK(r.sense(0x2) == 0x04);
    r.cl(0xC, 0x00);
    CHECK((r.sense(0x3) & 0x80) == 0x80);
    r.cl(0x6, 0x00);
    r.l(0x1, 0x00);
    r.cl(0xD, 0x00);
    CHECK(r.sense(0x1) == 0x00);
    CHECK(r.sense(0x2) == 0x00);
    CHECK((r.sense(0x3) & 0x80) == 0x00);
    // All set, then IOCL F clears them together.
    r.cl(0x5, 0x00);
    r.l(0x0, 0x00);
    r.cl(0xC, 0x00);
    r.cl(0xF, 0x00);
    CHECK(r.sense(0x1) == 0x00);
    CHECK(r.sense(0x2) == 0x00);
    CHECK(r.s.channelErrorByte == 0x00);
    // IOL E: back to the coupler, whose DB1 still holds C8.
    r.l(0xE, 0x00);
    CHECK(r.sense(0x1) == 0xC8);
}

TEST_CASE("work station controller: in transparent mode a wrong target and an IOCS are channel errors")
{
    Rig r;
    r.l(0x1, 0x70);
    r.cl(0x5, 0x18);
    r.l(0x0, 0x00);
    CHECK(r.s.channelErrorByte == 0x40);
    CHECK(r.machineChecks.size() == 1);
    r.cl(0xF, 0x00);   // the adapter reset is still taken
    CHECK(r.machineChecks.size() == 1);
    r.s.channelErrorByte = 0;
    r.channel.ioControlSense(0xC0, 0x0);
    CHECK(r.s.channelErrorByte == 0x20);
}

TEST_CASE("work station controller: the 5362 adapter loads, shifts and reads its SERDES directly")
{
    Rig r;
    r.l(0x1, 0xC8);
    r.cl(0x5, 0x18);
    r.cl(0xF, 0x00);
    r.l(0x2, 0x05);
    r.l(0xF, 0xAA);
    CHECK(r.sense(0x0) == 0xAA);
    CHECK((r.sense(0x1) & 0x1C) == 0x14);
    r.l(0x7, 0x00);   // shift right, ones in from bit 14
    CHECK(r.sense(0x0) == 0xD5);
}

// ---- SICB chains on the CSP/I's adapter --------------------------------------------

TEST_CASE("work station controller: a poll SICB from the CSP/I stores the station's answer and posts op end")
{
    Rig r;
    FakeStation console(0);
    r.cabling.plug(0, 0, &console);
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    // SICB at CSP/I 0100: port 0, station 0, receive; count 2, command 10.
    c.controlStore().load(0x0100, {0x0080, 0x0110, 0xFFFF});
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    // CSP/I: WR0 = C0; mask nothing; enable level 4; IOL 8 02; wait.
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x00), iol(0x6, 1), iocl(0x0, 1),
                              li(1, false, 0x02), iol(0x8, 1), branchTo(0x0006)});
    r.cl(0x1, 0x20);
    // The block went out at once; the answer and op end come frame times later.
    REQUIRE(console.received.size() == 1);
    CHECK(console.received[0] == std::vector<uint8_t>{0x10});
    r.run(BusCoupler::kStartBudget + 200);
    CHECK(c.controlStore().word(0x0102) == 0x00FF);   // the status byte alone
    CHECK(c.state().lsr[regs.workRegister(CspLevel::L4, 6)] == 0x0103);
    CHECK((r.bc->adapter().status2() & 0x40) == 0x40);
    CHECK(r.bc->adapter().level4Request());
    CHECK(c.state().request[4]);
}

TEST_CASE("work station controller: IOCL 1 80 resets the adapter; a poll in flight does not interrupt the next program")
{
    Rig r;
    FakeStation console(0);
    r.cabling.plug(0, 0, &console);
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    c.controlStore().load(0x0100, {0x0080, 0x0110, 0xFFFF});
    c.state().lsr[regs.workRegister(CspLevel::Main, 6)] = 0x0100;
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    // CSP/I: WR0 = C0; mask nothing; enable level 3; IOL 8 02; go on.
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x00), iol(0x6, 1), iol(0xC, 1),
                              li(1, false, 0x02), iol(0x8, 1), branchTo(0x0006)});
    SUBCASE("the answer is still on the line")
    {
        c.release();
        while (console.received.empty()) REQUIRE(c.step());
        REQUIRE_FALSE(r.bc->adapter().level3Request());
    }
    SUBCASE("the request is up")
    {
        r.cl(0x1, 0x20);
        r.run(BusCoupler::kStartBudget + 200);
        REQUIRE(r.bc->adapter().level3Request());
    }
    // The 1-ms timer's latch (status 2 bit 10) is the one thing that stays.
    r.bc->adapter().advanceTo(r.s.clockTime + 20'000'000);
    REQUIRE((r.bc->adapter().status2() & 0x10) == 0x10);
    r.cl(0x1, 0x80);
    CHECK_FALSE(r.bc->adapter().level3Request());
    CHECK((r.bc->adapter().status2() & 0x10) == 0x10);
    CHECK((r.bc->adapter().status2() & 0x40) == 0);
    // The next program enables interrupts at once and has no level 3 address.
    c.controlStore().load(0, {kEnableInterrupts, li(2, false, 0x01), branchTo(0x0002)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 2000);
    CHECK(c.state().level == CspLevel::Main);
    CHECK_FALSE(c.state().request[3]);
    CHECK_FALSE(r.bc->adapter().level3Request());
}

namespace {

// Two machines step together: one asks its cards when they are due, the
// other, as `askAll` makes it, at every instruction.
struct Pair {
    Rig due, always;
    FakeStation stations[2] = {FakeStation(0), FakeStation(0)};
    Pair()
    {
        due.cabling.plug(0, 0, &stations[0]);
        always.cabling.plug(0, 0, &stations[1]);
        both([](Rig& r) { r.load(0, {branchTo(0x0000)}); });
    }
    template <typename Do>
    void both(const Do& what)
    {
        what(due);
        what(always);
    }
    void step()
    {
        always.bc->askAll();
        always.channel.askAll();
        both([](Rig& r) { r.core.step(); });
    }
    static std::vector<uint8_t> save(Rig& r)
    {
        CspArchive a;
        r.channel.checkpoint(a);
        return a.bytes();
    }
    bool same()
    {
        return due.s.request == always.s.request && due.s.clockTime == always.s.clockTime &&
               due.cspi().state().request == always.cspi().state().request &&
               due.bc->interruptLines() == always.bc->interruptLines() &&
               due.bc->adapter().status1() == always.bc->adapter().status1() &&
               due.bc->adapter().status2() == always.bc->adapter().status2() &&
               due.bc->statusText() == always.bc->statusText();
    }
};

}  // namespace

TEST_CASE("work station controller: cards asked when due show the CSP/S what cards asked every instruction do")
{
    // The CSP/I polls the station over and over: the adapter's op end, a few
    // hundred instructions after each start, raises its level 4, and the
    // CSP/I resets both.
    Pair p;
    p.both([](Rig& r) {
        ControllerProcessor& c = r.cspi();
        const CspRegisterFile regs(c.state(), c.family());
        std::vector<uint16_t> blocks;
        for (int i = 0; i < 500; ++i) blocks.insert(blocks.end(), {0x0080, 0x0110, 0xFFFF});
        c.controlStore().load(0x1000, blocks);
        c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x1000;
        // Mask the 1-ms timer, enable level 4; then the loop.
        std::vector<uint16_t> code = {li(0, false, 0xC0), li(1, false, 0x10), iol(0x6, 1), iocl(0x0, 1),
                                      li(1, false, 0x02), iol(0x8, 1)};
        code.insert(code.end(), 200, li(2, false, 0x00));
        code.insert(code.end(), {iocl(0x1, 1), iocl(0x2, 1)});
        code.insert(code.end(), 50, li(2, false, 0x00));
        code.push_back(branchTo(0x0004));
        c.controlStore().load(0, code);
    });
    SUBCASE("in transparent mode the adapter's requests are the coupler's line")
    {
        p.both([](Rig& r) {
            r.l(0x1, 0xC8);
            r.cl(0x5, 0x18);
        });
    }
    SUBCASE("out of it they are not") {}
    const bool transparent = p.due.bc->statusText().find("transparent") != std::string::npos;
    // Released without a start, so it does not run ahead.
    p.both([](Rig& r) { r.cspi().release(); });
    int rises = 0;
    bool up = false;
    for (int i = 0; i < 20000; ++i) {
        p.step();
        if (i % 997 == 0) p.both([](Rig& r) { r.sense(0x3); });
        CAPTURE(i);
        REQUIRE(p.same());
        const bool now = p.due.cspi().state().request[4];
        if (now && !up) {
            ++rises;
            REQUIRE(Pair::save(p.due) == Pair::save(p.always));   // nothing in flight here
        }
        up = now;
        // The CSP/I resets its request one instruction before the coupler's
        // line has fallen or with it, never after.
        if (transparent) CHECK(p.due.s.request[4] == (p.due.bc->interruptLines() != 0));
    }
    CHECK(rises > 50);
}

TEST_CASE("work station controller: a waiting CSP/I is not stepped; the adapter's timer and a paced op end still come")
{
    Pair p;
    p.both([](Rig& r) {
        r.cspi().controlStore().load(0, {kWait});
        r.cl(0x1, 0x20);
        r.l(0x6, 0x03);      // op end asks for an interrupt
    });
    for (int i = 0; i < 300; ++i) p.step();
    CHECK(p.due.channel.nextDue() != 0);
    // A paced block of 64 bytes: the op end comes later.
    p.both([](Rig& r) {
        r.l(0x0, 0x08);
        r.l(0x4, 0x08);
        r.l(0x5, 0x80);
        r.cl(0x2, 0x40);
    });
    REQUIRE_FALSE(p.due.s.request[4]);
    int opEnd = 0;
    for (int i = 1; i <= 3000; ++i) {
        p.step();
        CAPTURE(i);
        REQUIRE(p.same());
        if (opEnd == 0 && p.due.s.request[4]) opEnd = i;
    }
    // 31 pauses of 6 us between 32 blocks of two bytes.
    CHECK(opEnd == 31 * 6 * 10000 / static_cast<int>(kCspTenthNanosPerInstruction) + 1);
    CHECK((p.due.bc->adapter().status2() & 0x10) == 0x10);   // the 1-ms timer
    CHECK(Pair::save(p.due) == Pair::save(p.always));
}

TEST_CASE("work station controller: an answer is stored as its frames' data bytes; a short one is a length check with a time-out")
{
    // A station that answers with a status frame and a data frame carrying
    // the end-of-message address: two bytes reach storage, the status and
    // the data, and the third byte the count leaves room for is untouched.
    // The adapter waited for the third: a length check and a time-out, no
    // overrun.
    struct TwoFrames final : TwinaxStation {
        uint8_t address() const override { return 2; }
        bool present() const override { return true; }
        std::vector<TwinaxFrame> receive(const std::vector<uint8_t>&) override
        {
            return {TwinaxFrame{0x40, 2}, TwinaxFrame{0x5A, kTwinaxEndOfMessage}};
        }
        void setPower(bool) override {}
    } station;
    Rig r;
    r.cabling.plug(0, 2, &station);
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    // SICB at CSP/I 0100: port 0, station 2, receive; count 3, command 10.
    c.controlStore().load(0x0100, {0x0280, 0x0210, 0xFFFF, 0xFFFF});
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x00), iol(0x6, 1), iocl(0x0, 1),
                              li(1, false, 0x02), iol(0x8, 1), branchTo(0x0006)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 400);
    CHECK(c.controlStore().word(0x0102) == 0x405A);
    CHECK(c.controlStore().word(0x0103) == 0xFFFF);
    CHECK((r.bc->adapter().status1() & 0xE0) == 0xC0);   // time-out and length check, no overrun
    CHECK((r.bc->adapter().status2() & 0x40) == 0x40);
}

TEST_CASE("work station controller: an answer longer than the count stops at the count with a length check and a time-out")
{
    // A poll after Set Mode answered with two frames into a one-byte
    // receive: the status byte is stored, the data frame is taken off the
    // line and dropped, and the adapter reports a length check and a
    // time-out with no overrun (a controller treats that as a good end).
    struct TwoFrames final : TwinaxStation {
        uint8_t address() const override { return 2; }
        bool present() const override { return true; }
        std::vector<TwinaxFrame> receive(const std::vector<uint8_t>&) override
        {
            return {TwinaxFrame{0x01, 2}, TwinaxFrame{0x5A, kTwinaxEndOfMessage}};
        }
        void setPower(bool) override {}
    } station;
    Rig r;
    r.cabling.plug(0, 2, &station);
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    // SICB at CSP/I 0100: port 0, station 2, receive; count 1, command 50.
    c.controlStore().load(0x0100, {0x0280, 0x0050, 0xFFFF});
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x00), iol(0x6, 1), iocl(0x0, 1),
                              li(1, false, 0x02), iol(0x8, 1), branchTo(0x0006)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 400);
    CHECK(c.controlStore().word(0x0102) == 0x01FF);
    CHECK((r.bc->adapter().status1() & 0xE0) == 0xC0);   // length check and time-out, no overrun
    CHECK((r.bc->adapter().status2() & 0x60) == 0x60);   // op end, any check
}

TEST_CASE("work station controller: a receive from an absent station ends in a SERDES time-out")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    c.controlStore().load(0x0100, {0x1380, 0x0110});   // port 1, station 3
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x02), iol(0x8, 1), branchTo(0x0003)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 200);
    CHECK((r.bc->adapter().status1() & 0x80) == 0x80);
    CHECK((r.bc->adapter().status2() & 0x60) == 0x60);   // op end, any check
}

TEST_CASE("work station controller: a SICB chain from the CSP/I writes to the display station and polls it")
{
    Rig r;
    TwinaxDisplayStation console(0);
    r.cabling.plug(0, 0, &console);
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    // Port 0, station 0: load address counter 0000; write data with a
    // count of two ('H' 'I' in EBCDIC) and end of queue; poll.  The answer
    // lands in word 0109.
    c.controlStore().load(0x0100, {0x0060, 0x0215, 0x0000,           // transmit, chain: 15 00 00
                                   0x0060, 0x0411, 0x02C8, 0xC962,   // transmit, chain: 11 02 C8 C9 62
                                   0x0080, 0x0110, 0xFFFF});         // receive: poll, 2 bytes
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x02), iol(0x8, 1), branchTo(0x0003)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 400);
    CHECK(console.cell(0, 0) == 0xC8);
    CHECK(console.cell(0, 1) == 0xC9);
    CHECK(console.renderRow(0).rfind("HI", 0) == 0);
    // The poll's answer: the status byte (power-on exception 7) alone.
    CHECK(c.controlStore().word(0x0109) == 0x0EFF);
    CHECK((r.bc->adapter().status2() & 0x40) == 0x40);
    // Its one frame in a two-byte receive: a length check with a time-out.
    CHECK((r.bc->adapter().status1() & 0xE0) == 0xC0);
}

TEST_CASE("work station controller: an answer of exactly the count is no check; a count past 256 overruns")
{
    Rig r;
    TwinaxDisplayStation console(0);
    r.cabling.plug(0, 0, &console);
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    // Set mode, then a poll with a two-byte receive: two frames, no check.
    c.controlStore().load(0x0100, {0x0060, 0x0113, 0x0000, 0x2000, 0x6200,   // 13 00, then 62
                                   0x0080, 0x0110, 0xFFFF});                 // receive: poll, 2 bytes
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x02), iol(0x8, 1), branchTo(0x0003)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 400);
    CHECK((r.bc->adapter().status2() & 0x60) == 0x40);   // op end, no check
    CHECK((r.bc->adapter().status1() & 0xF8) == 0x00);

    // A receive of 512 (count FF with word 0 bit 01): overrun, with the
    // length check and time-out of the short answer.
    Rig q;
    TwinaxDisplayStation other(0);
    q.cabling.plug(0, 0, &other);
    ControllerProcessor& d = q.cspi();
    const CspRegisterFile dregs(d.state(), d.family());
    d.controlStore().load(0x0100, {0x0081, 0xFF10});
    d.state().lsr[dregs.workRegister(CspLevel::L4, 6)] = 0x0100;
    d.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x02), iol(0x8, 1), branchTo(0x0003)});
    q.cl(0x1, 0x20);
    q.run(BusCoupler::kStartBudget + 400);
    CHECK((q.bc->adapter().status1() & 0xE0) == 0xE0);
    CHECK((q.bc->adapter().status2() & 0x60) == 0x60);
}

TEST_CASE("work station controller: a write chain ends past its last block for every select with bits 30 on")
{
    // A transmit block with one data byte, then a block with no flags that
    // ends the chain.  With select bits 30 on, selects 30-33 end on the same
    // word, whichever of the four registers holds the chain.
    for (uint8_t select = 0x30; select <= 0x33; ++select) {
        Rig r;
        TwinaxDisplayStation console(0);
        r.cabling.plug(0, 0, &console);
        const CspRegisterFile regs(r.s, r.family);
        r.load(0x0200, {0x0060, 0x0105, 0x0000, 0x2000, 0x6200});
        const uint8_t reg = regs.workRegister(CspLevel::L4, 4 + (select & 3));
        r.s.lsr[reg] = 0x0200;
        r.l(0x1, 0xC8);
        r.cl(0x5, 0x18);   // transparent to the adapter
        r.l(0x8, select);
        r.bc->advance(r.s.clockTime + 10000000, 0);
        r.s.clockTime += 10000000;
        r.bc->advance(r.s.clockTime, 0);
        CAPTURE(select);
        CHECK(r.s.lsr[reg] == 0x0205);
        CHECK(console.commandCounts().at(TwinaxDisplayStation::kWriteControlData) == 1);
    }
}

TEST_CASE("work station controller: a chain is a byte stream; a block after odd data starts at an odd byte")
{
    // Write control data with one data byte (04), then load address counter
    // 05F9 starting at the odd byte after it, then write data 'A', then end
    // of queue: four messages, as the controller code sends a typed key's
    // echo.
    Rig r;
    TwinaxDisplayStation console(0);
    r.cabling.plug(0, 0, &console);
    console.receive({TwinaxDisplayStation::kSetMode, 0x00});
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    // Bytes: 00 60 01 05 04 | 00 60 02 15 05 F9 | 00 60 01 11 C1 | 00 20 00 62
    c.controlStore().load(0x0100, {0x0060, 0x0105, 0x0400, 0x6002, 0x1505, 0xF900,
                                   0x6001, 0x11C1, 0x0020, 0x0062});
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x02), iol(0x8, 1), branchTo(0x0003)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 400);
    CHECK(console.commandCounts().at(TwinaxDisplayStation::kWriteControlData) == 1);
    CHECK(console.commandCounts().at(TwinaxDisplayStation::kLoadAddressCounter) == 1);
    CHECK(console.commandCounts().at(TwinaxDisplayStation::kEndOfQueue) == 1);
    CHECK(console.cell(19, 9) == 0xC1);
    CHECK(c.state().lsr[regs.workRegister(CspLevel::L4, 6)] == 0x010A);
}

TEST_CASE("work station controller: a transmit block's flag 01 is its count's ninth bit")
{
    // Write Activate with 256 data bytes (flags 61: transmit, chain and the
    // ninth bit; count 00), then end of queue (flags 20, count 00): the
    // station gets all 256, and the chain register ends past the second
    // block, as the controller's code sends a screen's data.
    Rig r;
    TwinaxDisplayStation console(0);
    r.cabling.plug(0, 0, &console);
    console.receive({TwinaxDisplayStation::kSetMode, 0x00});
    ControllerProcessor& c = r.cspi();
    const CspRegisterFile regs(c.state(), c.family());
    std::vector<uint8_t> bytes = {0x00, 0x61, 0x00, TwinaxDisplayStation::kWriteActivate};
    for (int i = 0; i < 256; i++) bytes.push_back(static_cast<uint8_t>(0x80 + (i & 0x3F)));
    for (uint8_t b : std::vector<uint8_t>{0x00, 0x20, 0x00, TwinaxDisplayStation::kEndOfQueue}) bytes.push_back(b);
    std::vector<uint16_t> words;
    for (std::size_t i = 0; i < bytes.size(); i += 2) words.push_back(static_cast<uint16_t>((bytes[i] << 8) | bytes[i + 1]));
    c.controlStore().load(0x0100, words);
    c.state().lsr[regs.workRegister(CspLevel::L4, 6)] = 0x0100;
    c.controlStore().load(0, {li(0, false, 0xC0), li(1, false, 0x02), iol(0x8, 1), branchTo(0x0003)});
    r.cl(0x1, 0x20);
    r.run(BusCoupler::kStartBudget + 2000);
    CHECK(console.commandCounts().at(TwinaxDisplayStation::kWriteActivate) == 1);
    CHECK(console.commandCounts().at(TwinaxDisplayStation::kEndOfQueue) == 1);
    CHECK(console.cell(0, 0) == 0x80);
    CHECK(console.cell(3, 15) == static_cast<uint8_t>(0x80 + (255 & 0x3F)));
    CHECK(c.state().lsr[regs.workRegister(CspLevel::L4, 6)] == 0x0100 + 132);
}

TEST_CASE("work station controller: the adapter stores data bytes and drops address fields")
{
    using A = sim36::processors::microcode::TwinaxAdapter;
    CHECK(A::storedAnswer({{0x10, 0}, {0x1D, 7}}) == std::vector<uint8_t>{0x10, 0x1D});
    CHECK(A::storedAnswer({{0x0E, 3}}) == std::vector<uint8_t>{0x0E});
    CHECK(A::storedAnswer({{0xF1, 0}, {0xF8, 7}}) == std::vector<uint8_t>{0xF1, 0xF8});
}

TEST_CASE("work station controller: an odd select with bits 30 off still takes main storage data")
{
    Rig r;
    const CspRegisterFile regs(r.s, r.family);
    r.load(0x0200, {0x0600, 0x0A10});
    const uint8_t chain = regs.workRegister(CspLevel::L4, 5);
    const uint8_t data = regs.workRegister(CspLevel::L4, 4);
    r.s.lsr[chain] = 0x0200;
    r.s.lsr[data] = 0x0054;
    r.l(0x1, 0xC8);
    r.cl(0x5, 0x18);
    r.l(0x8, 0x01);
    r.s.clockTime += 10000000;
    r.bc->advance(r.s.clockTime, 0);
    CHECK(r.s.lsr[chain] == 0x0201);
    CHECK(r.s.lsr[data] == 0x005F);
}

TEST_CASE("work station controller: the CSP/S's op end reset clears the CSP/I's view of the shared latch")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    // The CSP/I starts a one-byte block to the CSP/S: both sides see op end.
    c.controlStore().load(0, {li(0, false, 0xF0), li(1, false, 0x3E), iol(0x0, 1), li(1, false, 0xC0),
                              iol(0x5, 1), li(1, false, 0x01), iocl(0x2, 1), kWait});
    r.cl(0x1, 0x80);
    r.cl(0x1, 0x00);
    r.cl(0x1, 0x20);
    CHECK((r.sense(0x2) & 0x80) == 0x80);
    CHECK((r.cspi().channel().ioSense(0xF0, 0x2) & 0x80) == 0x80);
    // The CSP/S resets op end: the CSP/I no longer sees it either.
    r.cl(0x6, 0x80);
    CHECK((r.sense(0x2) & 0x80) == 0x00);
    CHECK((r.cspi().channel().ioSense(0xF0, 0x2) & 0x80) == 0x00);
}

TEST_CASE("work station controller: a block the CSP/I starts to fetch from the CSP/S ends on the CSP/I's side only")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    // Our own program: a one-byte block with count high 80 (bit 40 off), a
    // move from the CSP/S's control storage into the CSP/I; tag bit 02 off.
    c.controlStore().load(0, {li(0, false, 0xF0), li(1, false, 0x39), iol(0x0, 1), li(1, false, 0x80),
                              iol(0x5, 1), li(1, false, 0x01), iocl(0x2, 1), kWait});
    r.cl(0x1, 0x80);
    r.cl(0x1, 0x00);
    r.cl(0x1, 0x20);
    CHECK((r.cspi().channel().ioSense(0xF0, 0x2) & 0x80) == 0x80);
    CHECK((r.sense(0x2) & 0x80) == 0x00);
}

TEST_CASE("work station controller: a block the CSP/I starts into the CSP/S's main storage ends on the CSP/I's side only")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    const uint8_t wr4 = CspRegisterFile(r.s, r.family).workRegister(CspLevel::L4, 4);
    r.s.lsr[wr4] = 0x0400;
    // Our own program: a two-byte block with tag 00 (main storage, work
    // register 4) and count high C0 (bit 40 on), from the CSP/I's word 0x10
    // into the CSP/S's main storage.
    c.controlStore().load(0x10, {0x1234});
    c.controlStore().load(0, {li(0, false, 0xF0), li(1, false, 0x00), iol(0x0, 1), li(1, false, 0xC0),
                              iol(0x5, 1), li(1, false, 0x02), iocl(0x2, 1), kWait});
    r.cl(0x1, 0x80);
    r.cl(0x1, 0x00);
    c.state().lsr[ControllerProcessor::kLoadAddressLsr] = 0x10;
    r.cl(0x1, 0x20);
    CHECK(r.main.bytes[0x0400] == 0x12);
    CHECK(r.main.bytes[0x0401] == 0x34);
    CHECK((r.cspi().channel().ioSense(0xF0, 0x2) & 0x80) == 0x80);
    CHECK((r.sense(0x2) & 0x80) == 0x00);
}

TEST_CASE("work station controller: tag bit 02 of a block the CSP/I starts gives the CSP/S its op end")
{
    struct Case {
        uint8_t tag;
        uint8_t countHigh;
        bool hostOpEnd;
    };
    // The tags IBM's controller programs use: the answers and data blocks of
    // the running controller (39, 45, 49, 59) have bit 02 off; the coupler
    // tests (3A, 3E) and the storage dump's last block (36, 37), which goes
    // to main storage, have it on, and there the CSP/S waits for op end.
    for (const Case& t : {Case{0x39, 0xF0, false}, Case{0x59, 0xF0, false}, Case{0x49, 0xF0, false},
                          Case{0x49, 0xB0, false}, Case{0x45, 0xF0, false}, Case{0x44, 0xF0, false},
                          Case{0x35, 0xF0, false}, Case{0x3E, 0xC0, true}, Case{0x3A, 0xE0, true},
                          Case{0x36, 0xF0, true}, Case{0x37, 0xF0, true}}) {
        CAPTURE(t.tag);
        CAPTURE(t.countHigh);
        Rig r;
        r.cspi().controlStore().load(0, {li(0, false, 0xF0), li(1, false, t.tag), iol(0x0, 1),
                                         li(1, false, t.countHigh), iol(0x5, 1), li(1, false, 0x02), iocl(0x2, 1),
                                         kWait});
        r.cl(0x1, 0x80);
        r.cl(0x1, 0x00);
        r.cl(0x1, 0x20);
        CHECK((r.cspi().channel().ioSense(0xF0, 0x2) & 0x80) == 0x80);
        CHECK(((r.sense(0x2) & 0x80) != 0) == t.hostOpEnd);
    }
}

TEST_CASE("work station controller: one answer of the CSP/I wakes the CSP/S once, however late the CSP/I looks")
{
    Rig r;
    ControllerProcessor& c = r.cspi();
    c.controlStore().load(0, {branchTo(0x0000)});
    r.cl(0x1, 0x80);
    r.cl(0x1, 0x00);
    r.cl(0x1, 0x20);
    // The CSP/I sends a 14-byte answer into the CSP/S's control storage, is
    // kept busy (its interrupts), senses its side, then raises condition B.
    std::vector<uint16_t> program = {li(0, false, 0xF0), li(1, false, 0x59), iol(0x0, 1), li(1, false, 0xF0),
                                     iol(0x5, 1),        li(1, false, 0x0E), iocl(0x2, 1)};
    for (int i = 0; i < 8; ++i) program.push_back(li(3, false, 0x00));
    program.push_back(ios(0x2, 2));
    program.push_back(li(1, false, 0x08));
    program.push_back(iocl(0x5, 1));
    program.push_back(branchTo(static_cast<uint16_t>(program.size())));
    c.controlStore().load(0, program);
    // The CSP/S at once resets op end and condition B, then sends its
    // attention, on every request.
    r.l(0x6, 0x1F);
    int attentions = 0;
    for (int i = 0; i < 40; ++i) {
        c.step();
        if ((r.sense(0x2) & 0x02) == 0) continue;
        ++attentions;
        r.cl(0x6, 0x88);
        r.l(0x3, 0x01);
        r.cl(0x7, 0x01);
    }
    CHECK(attentions == 1);
    // What the CSP/I sensed: its op end, and no attention yet.
    const uint8_t wr2 = CspRegisterFile(c.state(), r.family).workRegister(c.state().level, 2);
    CHECK((c.state().lsr[wr2] & 0x90) == 0x80);
}

TEST_CASE("work station controller: in diagnostic mode a chain's own bytes come back to its receive block")
{
    // Our own pattern: a block that sends one command byte and no data,
    // chained to a receive block for five bytes.  The wrapped stream starts
    // at the chain's first word, so the receive block gets the first block's
    // four bytes and the first byte of its own word 0.
    Rig r;
    TwinaxDisplayStation console(0);
    r.cabling.plug(0, 0, &console);
    const CspRegisterFile regs(r.s, r.family);
    r.load(0x0300, {0x1240, 0x0077, 0x0080, 0x0404, 0xEEEE, 0xEEEE, 0xEEEE});
    const uint8_t reg = regs.workRegister(CspLevel::L4, 6);
    r.s.lsr[reg] = 0x0300;
    r.l(0x1, 0xC8);
    r.cl(0x5, 0x18);
    r.l(0x0, 0x00);   // diagnostic mode on
    r.l(0x8, 0x32);
    CHECK(r.cs.word(0x0304) == 0x1240);
    CHECK(r.cs.word(0x0305) == 0x0077);
    CHECK(r.cs.word(0x0306) == 0x00EE);
    CHECK(r.s.lsr[reg] == 0x0307);
    CHECK((r.sense(0x3) & 0x60) == 0x40);   // op end at once, no check
    CHECK(console.commandCounts().empty());   // nothing reached the station
}

TEST_CASE("work station controller: in diagnostic mode word 0 bit 01 is a count's ninth bit")
{
    Rig r;
    const CspRegisterFile regs(r.s, r.family);
    // A receive block for 0x1FF + 1 bytes: the chain register ends 256 words on.
    r.load(0x0400, {0x0081, 0xFF00});
    const uint8_t reg = regs.workRegister(CspLevel::L4, 6);
    r.s.lsr[reg] = 0x0400;
    r.l(0x1, 0xC8);
    r.cl(0x5, 0x18);
    r.l(0x0, 0x00);
    r.l(0x8, 0x32);
    CHECK(r.s.lsr[reg] == 0x0402 + 0x100);
}
