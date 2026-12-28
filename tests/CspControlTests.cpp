// Tests of the microcode CSP: processor control, the channel and the panel (track C).
//
// Every value here comes from the rules (02 sections 5-7 and 9, 01 section
// 7, 06 sections 2-3); no IBM program is run.  The MSP's run controls are a
// fake that records what processor control asked for.
#include <doctest/doctest.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspProcessorControl.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/ServiceProcessor.h"

using namespace sim36::processors::microcode;

namespace {

struct FakeMsp final : CspMspControl {
    std::vector<std::string> calls;
    uint8_t regs[0x200] = {};
    void resetMsp() override { calls.push_back("reset"); }
    void startMsp() override { calls.push_back("start"); }
    void setStopLatch(bool on) override { calls.push_back(on ? "stop latch on" : "stop latch off"); }
    void setTemporaryStopRequest(bool on) override { calls.push_back(on ? "temp stop on" : "temp stop off"); }
    void setStepMode(bool on) override { calls.push_back(on ? "step on" : "step off"); }
    uint8_t readRegister(uint16_t a) override { return regs[a & 0x1FF]; }
    void writeRegister(uint16_t a, uint8_t v) override { regs[a & 0x1FF] = v; }
};

// A card that answers one device address and records what reached it.
struct FakeCard final : CspAttachment {
    uint8_t address;
    uint8_t interruptAddress;
    uint8_t interruptBit;
    bool lineUp = false;
    std::vector<std::string> log;
    explicit FakeCard(uint8_t a, uint8_t ia = 0, uint8_t bit = 0) : address(a), interruptAddress(ia), interruptBit(bit) {}
    bool answers(uint8_t device) const override { return device == address; }
    void ioLoad(uint8_t, uint8_t m, uint8_t v) override { log.push_back("IOL " + std::to_string(m) + "=" + std::to_string(v)); }
    uint8_t ioSense(uint8_t, uint8_t m) override { return static_cast<uint8_t>(0x10 + m); }
    void ioControlLoad(uint8_t, uint8_t m, uint8_t v) override
    {
        log.push_back("IOCL " + std::to_string(m) + "=" + std::to_string(v));
    }
    uint8_t ioControlSense(uint8_t, uint8_t m) override { return static_cast<uint8_t>(0x20 + m); }
    bool ioCondition(uint8_t, uint8_t m) override { return m == 3; }
    void ioStorage(uint8_t, uint8_t m, bool toStorage, uint8_t& value) override
    {
        if (toStorage)
            value = static_cast<uint8_t>(0x30 + m);
        else
            log.push_back("IOST " + std::to_string(value));
    }
    uint8_t interruptStatus(uint8_t ia) const override { return lineUp && ia == interruptAddress ? interruptBit : 0; }
};

struct Rig {
    CspFamily family = CspFamily::forModel("5362");
    CspState s;
    FakeMsp msp;
    PanelServiceProcessor panel{family};
    CspProcessorControl pc{s, family, msp, panel};
    Channel ch{s, family};
    std::vector<uint8_t> machineChecks;
    Rig()
    {
        s.checksEnabled = true;   // the reset state (02 section 11)
        ch.setMachineCheckSink([this](uint8_t peb) { machineChecks.push_back(peb); });
    }
    // Processor load with a sub-code.
    void sub(uint8_t m, uint8_t code) { pc.processorLoad(m, code); }
    const CspConditions& pcr() const { return s.conditions[static_cast<int>(s.level)]; }
};

}  // namespace

// ---- processor load / sense: the PCR (02 section 6.1 M=0, 6.3 M=B; I-71) ---

TEST_CASE("csp control: load PCR and sense it with High and Low decoded")
{
    Rig r;
    r.pc.processorLoad(0x0, 0xFF);   // vector IO-01
    CHECK(r.pc.processorSense(0xB) == 0xF9);
    r.pc.processorLoad(0x0, 0x00);   // vector IO-02: Low decoded
    CHECK(r.pc.processorSense(0xB) == 0x02);
    r.pc.processorLoad(0x0, 0x08);   // Carry without Equal reads High
    CHECK(r.pc.processorSense(0xB) == 0x0C);
    r.pc.processorLoad(0x0, 0x09);   // Equal suppresses both
    CHECK(r.pc.processorSense(0xB) == 0x09);
    CHECK(r.pcr().carry);
    CHECK(r.pcr().equal);
}

TEST_CASE("csp control: each level loads and senses its own PCR")
{
    Rig r;
    r.s.level = CspLevel::L4;
    r.pc.processorLoad(0x0, 0x80);
    CHECK(r.s.conditions[static_cast<int>(CspLevel::L4)].flag);
    CHECK_FALSE(r.s.conditions[0].flag);
}

TEST_CASE("csp control: the PCR sub-code forms 1,F 8,F B,F")
{
    Rig r;
    r.pc.processorLoad(0x0, 0x08);   // vector IO-03: reset Carry, set Equal
    r.sub(0x1, 0xF);
    CHECK(r.pc.processorSense(0xB) == 0x01);
    r.sub(0x8, 0xF);                  // vector IO-04: set Flag
    CHECK(r.pc.processorSense(0xB) == 0x81);
    r.sub(0xB, 0xF);                  // vector IO-05: reset Flag
    CHECK(r.pc.processorSense(0xB) == 0x01);
}

// ---- the other register forms and senses ---------------------------------

TEST_CASE("csp control: ILBB on every level and on the machine-check level")
{
    Rig r;
    const std::pair<CspLevel, uint8_t> codes[] = {{CspLevel::Main, 7}, {CspLevel::L1, 5}, {CspLevel::L2, 4},
                                                  {CspLevel::L3, 3},   {CspLevel::L4, 1}, {CspLevel::L5, 0}};
    for (auto [level, code] : codes) {
        r.s.level = level;
        CHECK(r.pc.processorSense(0x3) == code);   // vector IO-06 for main
    }
    r.s.level = CspLevel::MachineCheck;
    r.s.interruptedLevel = CspLevel::L2;
    CHECK(r.pc.processorSense(0x3) == 0x0C);
    r.s.interruptedLevel = CspLevel::Main;
    CHECK(r.pc.processorSense(0x3) == 0x0F);
}

TEST_CASE("csp control: storage control byte, storage error byte and PEB")
{
    Rig r;
    r.pc.processorLoad(0x2, 0x01);
    CHECK(r.s.storageControlByte == 0x01);
    CHECK(r.pc.processorSense(0x1) == 0x01);
    r.s.storageErrorByte = 0x5A;
    CHECK(r.pc.processorSense(0x0) == 0x5A);
    r.s.processorErrorByte = 0x90;
    CHECK(r.pc.processorSense(0xA) == 0x90);
}

TEST_CASE("csp control: the BAR by load C, D,8 and D,9")
{
    Rig r;
    r.pc.processorLoad(0xC, 0x03);   // bit 7 (01) only
    CHECK(r.s.bankAddress);
    CHECK(r.pc.processorSense(0xC) == 0x01);
    r.sub(0x1, 0x0);                  // M-10 is Stage 3 only: no change on P3
    CHECK(r.s.bankAddress);
    r.sub(0xD, 0x8);
    CHECK(r.pc.processorSense(0xC) == 0x00);
    r.sub(0xD, 0x9);
    CHECK(r.s.bankAddress);
    r.pc.processorLoad(0xC, 0xFE);
    CHECK_FALSE(r.s.bankAddress);
}

TEST_CASE("csp control: PACT CSP and control mode registers go to the MSP")
{
    Rig r;
    r.pc.processorLoad(0x6, 0x85);
    CHECK(r.msp.regs[0xA7] == 0x85);
    CHECK(r.pc.processorSense(0xE) == 0x85);
    r.pc.processorLoad(0x9, 0x22);
    CHECK(r.msp.regs[0x3E] == 0x22);
    CHECK(r.pc.processorSense(0x8) == 0x22);
}

TEST_CASE("csp control: timer level code and the level it names")
{
    Rig r;
    const int levels[4] = {2, 3, 1, 4};   // P-29
    for (uint8_t code = 0; code < 4; ++code) {
        r.pc.processorLoad(0xA, static_cast<uint8_t>(0xF0 | code));
        CHECK(r.s.timerLevelCode == code);
        CHECK(r.s.timerLevel() == levels[code]);
    }
    r.s.timerLatch = true;
    CHECK(r.s.levelRequest(4));
    CHECK_FALSE(r.s.levelRequest(1));
    CHECK_FALSE(r.s.levelRequest(5));
}

TEST_CASE("csp control: interrupt and check enables")
{
    Rig r;
    r.sub(0xE, 0x5);   // P-21: one instruction late for a pending request
    CHECK(r.s.interruptsEnabled);
    CHECK(r.s.enablePending);
    r.s.enablePending = false;
    r.sub(0xE, 0x5);   // already enabled: no delay
    CHECK_FALSE(r.s.enablePending);
    r.s.request[3] = true;
    r.sub(0xE, 0x6);   // P-22: disabled, the request stays
    CHECK_FALSE(r.s.interruptsEnabled);
    CHECK(r.s.request[3]);
    r.sub(0xE, 0x4);
    CHECK_FALSE(r.s.checksEnabled);
    r.sub(0xE, 0x7);
    CHECK(r.s.checksEnabled);
}

TEST_CASE("csp control: MSP run controls are forwarded to the bridge")
{
    Rig r;
    r.sub(0xE, 0x8);
    r.sub(0xE, 0xB);
    r.sub(0xF, 0x3);
    r.sub(0xE, 0xF);
    r.sub(0xF, 0x5);
    r.sub(0xF, 0x1);
    r.sub(0xE, 0x1);
    r.sub(0xE, 0x2);
    const std::vector<std::string> want = {"reset",         "start",          "temp stop on", "temp stop off",
                                           "stop latch on", "stop latch off", "step on",      "step off"};
    CHECK(r.msp.calls == want);
}

TEST_CASE("csp control: the run control byte")
{
    Rig r;
    CHECK(r.pc.processorSense(0x4) == 0x00);
    r.sub(0xF, 0x6);   // bit 02 on, 04 off
    r.sub(0xF, 0x7);   // retry latch 04
    CHECK(r.pc.processorSense(0x4) == 0x06);
    r.sub(0xE, 0x1);   // I/O service request 08
    CHECK(r.pc.processorSense(0x4) == 0x0E);
    r.sub(0xF, 0x5);   // MSP stop latch 80
    CHECK(r.pc.processorSense(0x4) == 0x8E);
    r.sub(0xE, 0x2);
    CHECK(r.pc.processorSense(0x4) == 0x86);
    r.sub(0xF, 0x1);
    r.sub(0xF, 0x3);   // bit 02 reads 0 after F,3
    CHECK(r.pc.processorSense(0x4) == 0x04);
    r.sub(0xF, 0x6);
    CHECK(r.pc.processorSense(0x4) == 0x02);
}

TEST_CASE("csp control: the machine-check latch, F,B and the processor check halt")
{
    Rig r;
    r.s.checksEnabled = false;
    r.sub(0xF, 0x9);   // P-35: requested even with checks disabled
    CHECK(r.s.machineCheckSetRequest);
    r.s.processorErrorByte = 0x10;
    r.sub(0xF, 0x2);   // P-33: back to the interrupted level
    CHECK(r.s.machineCheckResetRequest);
    CHECK(r.s.processorErrorByte == 0x00);
    r.sub(0xF, 0xB);
    CHECK(r.s.baseDisplacementDisabled);
    CHECK(r.s.stop == CspStop::None);
    r.sub(0xE, 0x3);   // vector IO-07
    CHECK(r.s.stop == CspStop::ProcessorCheckHalt);
}

TEST_CASE("csp control: open processor loads change nothing")
{
    Rig r;
    CspState before = r.s;
    const std::pair<uint8_t, uint8_t> open[] = {{0xF, 0x0}, {0xF, 0x4}, {0xF, 0xA}, {0xF, 0xD}, {0xD, 0xE},
                                                {0x1, 0x2}, {0x3, 0x0}, {0x7, 0x9}};
    for (auto [m, sub] : open) r.sub(m, sub);
    CHECK(r.s.runControl == before.runControl);
    CHECK(r.s.stop == CspStop::None);
    CHECK(r.msp.calls.empty());
    CHECK(r.msp.regs[0xA7] == 0);
}

// ---- the 8-ms timer and the I/O clocks (P-28..P-32) -------------------------

TEST_CASE("csp control: the 8-ms timer fires once per period at its level")
{
    Rig r;
    r.pc.processorLoad(0xA, 0x03);   // level 4
    r.sub(0xD, 0xB);                  // enable at time 0: due at 8 ms
    // 8 ms / 0.7499 us = 10668.09 instructions.
    r.pc.advance(10668);
    CHECK_FALSE(r.s.timerLatch);
    r.pc.advance(1);
    CHECK(r.s.timerLatch);
    CHECK(r.s.levelRequest(4));
    CHECK_FALSE(r.s.request[4]);       // the device latch is separate
    r.sub(0xD, 0xC);                  // reset the timer interrupt
    CHECK_FALSE(r.s.levelRequest(4));
    // The next period ends at 16 ms: instruction 21336.4.
    r.pc.advance(21336 - 10669);
    CHECK_FALSE(r.s.timerLatch);
    r.pc.advance(1);
    CHECK(r.s.timerLatch);
}

TEST_CASE("csp control: a disabled timer keeps its interrupt and raises no other")
{
    Rig r;
    r.sub(0xD, 0xB);
    r.sub(0xD, 0xB);   // enabling a running timer does not restart its period
    r.pc.advance(10669);
    CHECK(r.s.timerLatch);
    r.sub(0xD, 0xA);
    CHECK(r.s.levelRequest(2));   // code 0: level 2
    r.sub(0xD, 0xC);
    r.pc.advance(100000);
    CHECK_FALSE(r.s.timerLatch);
    // Enabled again, the period starts from now.
    r.sub(0xD, 0xB);
    r.pc.advance(10668);
    CHECK_FALSE(r.s.timerLatch);
    r.pc.advance(1);
    CHECK(r.s.timerLatch);
}

TEST_CASE("csp control: the channel's IOL forms drive the same timer")
{
    Rig r;
    r.ch.ioLoad(0x00, 0x6, 0x02);   // IOL 6: level code 2, level 1
    CHECK(r.s.timerLevel() == 1);
    r.ch.ioLoad(0x00, 0x0, 0);      // IOL 0: enable
    r.pc.advance(10669);
    CHECK(r.s.levelRequest(1));
    r.ch.ioLoad(0x00, 0x3, 0);      // IOL 3: reset its interrupt
    CHECK_FALSE(r.s.timerLatch);
    r.ch.ioLoad(0x00, 0x5, 0);      // IOL 5: disable
    CHECK_FALSE(r.s.timerEnabled);
}

TEST_CASE("csp control: the I/O clocks tick every 16 us")
{
    Rig r;
    // 16 us / 0.7499 us = 21.34 instructions per tick.
    r.pc.advance(21);
    CHECK(r.pc.processorSense(0x2) == 0);
    r.pc.advance(1);
    CHECK(r.pc.processorSense(0x2) == 1);
    r.pc.advance(256 * 160000 / 7499 + 10);   // past 256 ticks: the low byte wraps
    CspSensed whole = r.pc.processorSenseDetail(0x6);
    CHECK(whole.word);
    CHECK(whole.value == r.s.ioClocks);
    CHECK(whole.value > 0x100);
    CHECK(r.pc.processorSense(0x2) == (whole.value & 0xFF));
    // Channel IOS 2 / IOS 3 read the same counter.
    CHECK(r.ch.ioSense(0x00, 0x2) == (whole.value & 0xFF));
    CspSensed ios3 = r.ch.ioSenseDetail(0x00, 0x3);
    CHECK(ios3.word);
    CHECK(ios3.value == whole.value);
    // D,D and channel IOCL C reset them.
    r.sub(0xD, 0xD);
    CHECK(r.pc.processorSenseDetail(0x6).value == 0);
    r.pc.advance(22 * 5);
    CHECK(r.s.ioClocks == 5);
    r.ch.ioControlLoad(0x00, 0xC, 0);
    CHECK(r.ch.ioSenseDetail(0x00, 0x3).value == 0);
}

TEST_CASE("csp control: the I/O clocks wrap at 16 bits")
{
    Rig r;
    uint64_t n = (0x10000ULL * 160000 + 7498) / 7499;   // the first instruction at or past 65536 ticks
    r.pc.advance(n);
    CHECK(r.s.ioClocks == 0);
}

// ---- level 5 (P-23, P-24) ---------------------------------------------------

TEST_CASE("csp control: the level 5 request, its enable and the CSP IL5 latch")
{
    Rig r;
    r.ch.ioLoad(0x00, 0x7, 0);   // IOL 7: set the request (vectors IO-09..11)
    CHECK(r.s.levelRequest(5));
    r.ch.ioLoad(0x00, 0x2, 0);   // IOL 2: reset it
    CHECK_FALSE(r.s.levelRequest(5));

    r.ch.ioControlLoad(0x00, 0x7, 0);   // IOCL 7: CSP IL5 latch, interrupt not enabled
    CHECK(r.s.cspIl5Latch);
    r.pc.advance(1);
    CHECK_FALSE(r.s.request[5]);
    r.ch.ioLoad(0x00, 0x4, 0);   // IOL 4: enable the IL5 interrupt
    CHECK(r.s.request[5]);
    r.ch.ioLoad(0x00, 0x2, 0);   // the reset drops it for this instruction...
    CHECK_FALSE(r.s.request[5]);
    r.pc.advance(1);             // ...and the latch raises it again at the next sample
    CHECK(r.s.request[5]);
    r.ch.ioControlLoad(0x00, 0x4, 0);   // IOCL 4: reset the latch
    r.ch.ioLoad(0x00, 0x2, 0);
    r.pc.advance(1);
    CHECK_FALSE(r.s.request[5]);
    r.ch.ioLoad(0x00, 0x1, 0);   // IOL 1: disable
    CHECK_FALSE(r.s.il5InterruptEnabled);
    r.ch.ioControlLoad(0x00, 0x7, 0);
    r.pc.advance(1);
    CHECK_FALSE(r.s.request[5]);
}

TEST_CASE("csp control: the Stage 3 D-row forms of the level 5 controls")
{
    Rig r;
    r.sub(0xD, 0x3);
    CHECK(r.s.request[5]);
    r.sub(0xD, 0x2);
    CHECK_FALSE(r.s.request[5]);
    r.sub(0xD, 0x7);
    CHECK(r.s.cspIl5Latch);
    CHECK_FALSE(r.s.request[5]);
    r.sub(0xD, 0x1);
    CHECK(r.s.il5InterruptEnabled);
    CHECK(r.s.request[5]);
    r.sub(0xD, 0x6);
    CHECK_FALSE(r.s.cspIl5Latch);
    r.sub(0xD, 0x0);
    CHECK_FALSE(r.s.il5InterruptEnabled);
    r.sub(0xD, 0x5);
    CHECK(r.s.externalIl5Enabled);
    r.sub(0xD, 0x4);
    CHECK_FALSE(r.s.externalIl5Enabled);
    r.ch.ioLoad(0x00, 0x9, 0);   // IOL 9 / IOL 8: the P3 forms
    CHECK(r.s.externalIl5Enabled);
    r.ch.ioLoad(0x00, 0x8, 0);
    CHECK_FALSE(r.s.externalIl5Enabled);
}

// ---- the channel's own commands (02 section 7) -------------------------------

TEST_CASE("csp control: channel register, channel error byte and parity mode")
{
    Rig r;
    r.ch.ioControlLoad(0x00, 0x1, 0x5A);   // vector IO-08
    CHECK(r.ch.ioSense(0x00, 0x0) == 0x5A);
    r.s.channelErrorByte = 0x44;
    CHECK(r.ch.ioSense(0x00, 0x1) == 0x44);
    r.ch.ioControlLoad(0x00, 0x2, 0xFF);   // IOCL 2: reset the CEB
    CHECK(r.s.channelErrorByte == 0);
    CHECK_FALSE(r.ch.ioSenseDetail(0x00, 0x0).badParity);
    r.ch.ioControlLoad(0x00, 0x6, 0);      // even parity: a sensed byte carries bad parity (P-37)
    CHECK(r.s.evenParity);
    CspSensed sensed = r.ch.ioSenseDetail(0x00, 0x0);
    CHECK(sensed.badParity);
    CHECK(sensed.value == 0x5A);
    CHECK(r.machineChecks.empty());        // no immediate check on the 536x (M-07)
    CHECK(r.s.processorErrorByte == 0);
    r.ch.ioControlLoad(0x00, 0x5, 0);      // odd parity again
    CHECK_FALSE(r.ch.ioSenseDetail(0x00, 0x0).badParity);
}

TEST_CASE("csp control: channel bus state senses and undefined channel functions")
{
    Rig r;
    CspSensed data = r.ch.ioControlSenseDetail(0x00, 0x4);
    CspSensed tag = r.ch.ioControlSenseDetail(0x00, 0x5);
    CHECK(data.word);
    CHECK(data.value == 0x0000);
    CHECK(tag.word);
    CHECK(tag.value == 0x0034);   // M-09
    CHECK(r.ch.ioControlSense(0x00, 0x0) == 0);
    CHECK(r.ch.ioSense(0x00, 0x7) == 0);
    CspState before = r.s;
    r.ch.ioControlLoad(0x00, 0xE, 0x12);   // not defined: nothing changes
    r.ch.ioLoad(0x00, 0xF, 0x12);
    CHECK(r.s.channelRegister == before.channelRegister);
    CHECK(r.s.channelErrorByte == 0);
    CHECK_FALSE(r.ch.ioCondition(0x00, 0x1));   // the channel defines no conditions
    uint8_t v = 0x77;
    r.ch.ioStorage(0x00, 0x4, true, v);          // and moves no data
    CHECK(v == 0x77);
    CHECK(r.machineChecks.empty());
}

// ---- absent devices (I-70) ---------------------------------------------------

TEST_CASE("csp control: an I/O to an absent device sets CEB 40 and, with checks enabled, a machine check")
{
    Rig r;
    r.ch.ioControlSense(0xA0, 0x0);
    CHECK(r.s.channelErrorByte == 0x40);
    REQUIRE(r.machineChecks.size() == 1);
    CHECK(r.machineChecks[0] == 0x00);   // no PEB bit on the 536x (M-08)
    r.s.channelErrorByte = 0;
    r.s.checksEnabled = false;
    r.ch.ioLoad(0x30, 0x1, 0);
    r.ch.ioControlLoad(0xB0, 0x5, 0);
    CHECK(r.s.channelErrorByte == 0x40);
    CHECK(r.machineChecks.size() == 1);   // checks disabled: no machine check (P-35)
    // Nothing answers: the sense reads the undriven bus, 00, and loads it
    // (section 18.7); a probe that put the expected answer in the register
    // first does not see it come back.
    CspSensed io = r.ch.ioSenseDetail(0xB0, 0x2);
    CHECK_FALSE(io.none);
    CHECK(io.value == 0x00);
    CspSensed ioc = r.ch.ioControlSenseDetail(0xA0, 0xE);
    CHECK_FALSE(ioc.none);
    CHECK(ioc.value == 0x00);
    CHECK_FALSE(r.ch.ioCondition(0xB0, 0x1));
    uint8_t v = 0x11;
    r.ch.ioStorage(0xB0, 0x0, true, v);
    CHECK(v == 0x11);
    CHECK(r.s.processorErrorByte == 0);
}

TEST_CASE("csp control: SILSB and the I/O functions reach the attached card")
{
    Rig r;
    auto disk = std::make_unique<FakeCard>(0xA0, 0x04, 0x80);
    auto ws = std::make_unique<FakeCard>(0xC0, 0x04, 0x20);
    FakeCard* d = disk.get();
    FakeCard* w = ws.get();
    r.ch.attach(std::move(disk));
    r.ch.attach(std::move(ws));

    CHECK(r.ch.senseInterruptLevelStatus(0x04) == 0x00);
    d->lineUp = true;
    CHECK(r.ch.senseInterruptLevelStatus(0x04) == 0x80);
    w->lineUp = true;
    CHECK(r.ch.senseInterruptLevelStatus(0x04) == 0xA0);
    CHECK(r.ch.senseInterruptLevelStatus(0x02) == 0x00);

    r.ch.ioLoad(0xA0, 0x3, 0x41);
    r.ch.ioControlLoad(0xA0, 0x9, 0x20);
    CHECK(d->log == std::vector<std::string>{"IOL 3=65", "IOCL 9=32"});
    CHECK(r.ch.ioSense(0xA0, 0x2) == 0x12);
    CHECK(r.ch.ioControlSense(0xC0, 0x8) == 0x28);
    CHECK(r.ch.ioCondition(0xA0, 0x3));
    CHECK_FALSE(r.ch.ioCondition(0xA0, 0x2));
    uint8_t v = 0;
    r.ch.ioStorage(0xC0, 0x5, true, v);
    CHECK(v == 0x35);
    v = 0x99;
    r.ch.ioStorage(0xC0, 0x5, false, v);
    CHECK(w->log == std::vector<std::string>{"IOST 153"});
    CHECK(r.s.channelErrorByte == 0);
    CHECK(r.machineChecks.empty());
    // Even parity is the channel's sense only: a card's byte is not marked.
    r.ch.ioControlLoad(0x00, 0x6, 0);
    CHECK_FALSE(r.ch.ioSenseDetail(0xA0, 0x0).badParity);
}

TEST_CASE("csp control: a family with the 5360's parity and absent-device rules")
{
    // Not a supported model yet: the rules the family switch carries for it.
    CspFamily f = CspFamily::forModel("5362");
    f.absentDevicePeb = 0x02;
    f.evenParitySensePeb = 0x80;
    f.evenParityLoadCheck = true;
    CspState s;
    s.checksEnabled = true;
    Channel ch(s, f);
    std::vector<uint8_t> mc;
    ch.setMachineCheckSink([&](uint8_t peb) { mc.push_back(peb); });
    ch.ioLoad(0x30, 0x0, 0);
    CHECK(mc == std::vector<uint8_t>{0x02});
    CHECK(s.processorErrorByte == 0x02);
    s.channelErrorByte = 0;
    ch.ioControlLoad(0x00, 0x6, 0);   // even parity mode itself is not checked
    CHECK(mc.size() == 1);
    ch.ioControlLoad(0x00, 0x1, 0x33);   // a load in even parity mode: CEB 04, PEB 02
    CHECK(s.channelErrorByte == 0x04);
    CHECK(s.channelRegister == 0x00);
    CHECK(mc.size() == 2);
    ch.ioSenseDetail(0x00, 0x1);          // a sense: PEB 80 at once
    CHECK(mc.back() == 0x80);
}

// ---- the 5362 panel (P-42..P-44, B-06, B-09) -------------------------------

TEST_CASE("csp control: the panel answers the IPL senses from configuration")
{
    Rig r;
    CHECK(r.pc.processorSense(0x7) == 0x00);   // an IPL from disk
    CHECK(r.pc.processorSense(0x5) == 0x00);   // option 0000
    CHECK(r.pc.processorSense(0x9) == 0x00);
    r.panel.setIplOption(0xFF01);
    r.panel.setIplStatusByte(0x20);
    CHECK(r.pc.processorSense(0x5) == 0x01);
    CHECK(r.pc.processorSense(0x9) == 0xFF);
    CHECK(r.pc.processorSense(0x7) == 0x20);
    CHECK(r.pc.processorSenseDetail(0xD).none);   // undefined: no data
    CHECK(r.pc.processorSenseDetail(0xF).none);
}

TEST_CASE("csp control: panel lights run on; E,0, F,C, F,E and F,F stop the CSP")
{
    Rig r;
    r.sub(0xE, 0x9);
    CHECK(r.panel.systemInUseLight());
    r.sub(0xE, 0xC);
    CHECK(r.panel.consoleCheckLight());
    r.sub(0xE, 0xD);
    r.sub(0xE, 0xA);
    CHECK_FALSE(r.panel.systemInUseLight());
    CHECK_FALSE(r.panel.consoleCheckLight());
    CHECK(r.s.stop == CspStop::None);

    r.sub(0xE, 0x0);
    CHECK(r.panel.programCheckLight());
    CHECK(r.s.stop == CspStop::ProgramCheckLight);
    r.s.stop = CspStop::None;
    r.sub(0xF, 0xC);
    CHECK(r.s.stop == CspStop::ServiceRequest);
    r.s.stop = CspStop::None;
    r.sub(0xF, 0xE);
    CHECK(r.s.stop == CspStop::Wait);
    r.s.stop = CspStop::None;
    CHECK_FALSE(r.panel.powerOffRequested());
    r.sub(0xF, 0xF);
    CHECK(r.s.stop == CspStop::PowerOff);
    CHECK(r.panel.powerOffRequested());
    CHECK_FALSE(r.s.stopDetail.empty());
}

// ---- the family switch (06 sections 2-3) -----------------------------------

TEST_CASE("csp control: the 5362 family and the models not yet supported")
{
    CspFamily f = CspFamily::forModel("5362");
    CHECK(f.model == "5362");
    CHECK(f.convention == CspConvention::P3);
    CHECK(f.firmwareModel == "5362");
    CHECK(f.installedControlStoreWords == 0x10000);
    CHECK(f.absentDevicePeb == 0x00);
    CHECK(f.mspGeneration == sim36::processors::MspCardGeneration::PreStage3);
    CHECK(f.service == CspServiceKind::Panel);
    CHECK(f.channelBusData == 0x0000);
    CHECK(f.channelBusTag == 0x0034);
    CHECK(f.evenParitySensePeb == 0x00);
    CHECK_FALSE(f.evenParityLoadCheck);
    CHECK(CspFamily::supportsModel("5362"));
    for (const char* other : {"5360", "5363", "5364", ""}) {
        CHECK_FALSE(CspFamily::supportsModel(other));
        CHECK_THROWS_AS(CspFamily::forModel(other), std::invalid_argument);
    }
}
