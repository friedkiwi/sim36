// Processor load and processor sense (op B functions A and 6): the condition
// latches, the storage control byte, the timer level, the BAR, the level 5
// and timer controls, the interrupt and check enables, machine-check entry
// and return, the MSP run controls (through the bridge) and the panel
// functions (through the service processor).  Also the 8-ms timer and the
// I/O clocks, which advance with guest time.
//
// The level 5 and timer controls have two encodings (06 section 1.1): the
// Stage 3 processor loads D,n here, and on the P3 families channel commands
// at device 00 (Channel).  Both go to CspInterruptControls, so each control
// is one function whichever form reaches it.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class Channel;
class MspBridge;
class ServiceProcessor;

// The I/O clock tick, in tenths of a nanosecond.  Instruction time is
// kCspTenthNanosPerInstruction (CspState.h).
constexpr uint64_t kCspIoClockTickTenthNanos = 160000;      // 16 us (P-32)
constexpr uint64_t kCspTimerPeriodTenthNanos = 80000000;    // 8 ms (P-32)

// The interrupt and timer controls both encodings share (P-23, P-24, P-28,
// P-31; 06 section 1.1).
struct CspInterruptControls {
    static void enableTimer(CspState& s);
    static void disableTimer(CspState& s);
    static void resetTimerInterrupt(CspState& s);
    static void loadTimerLevel(CspState& s, uint8_t value);
    static void resetIoClocks(CspState& s);
    static void enableIl5Interrupt(CspState& s);
    static void disableIl5Interrupt(CspState& s);
    static void setIl5Request(CspState& s);
    static void resetIl5Request(CspState& s);
    static void setCspIl5Latch(CspState& s);
    static void resetCspIl5Latch(CspState& s);
    static void enableExternalIl5(CspState& s);
    static void disableExternalIl5(CspState& s);
    // The I/O clocks now, 16 bits.
    static uint16_t ioClocks(const CspState& s);
};

// What processor control needs of the MSP: its run controls and two of its
// registers (the PACT CSP register A7 and the control mode register 3E,
// which the Stage 3 forms load and sense as processor registers).  MspBridge
// provides it on the machine; tests give a fake.
class CspMspControl {
public:
    virtual ~CspMspControl() = default;
    virtual void resetMsp() = 0;
    virtual void startMsp() = 0;
    virtual void setStopLatch(bool on) = 0;
    virtual void setTemporaryStopRequest(bool on) = 0;
    virtual void setStepMode(bool on) = 0;
    virtual uint8_t readRegister(uint16_t address) = 0;
    virtual void writeRegister(uint16_t address, uint8_t value) = 0;
};

class CspProcessorControl final : public CspProcessorPort {
public:
    CspProcessorControl(CspState& state, const CspFamily& family, MspBridge& msp, ServiceProcessor& panel);
    CspProcessorControl(CspState& state, const CspFamily& family, CspMspControl& msp, ServiceProcessor& panel);
    ~CspProcessorControl() override;
    CspProcessorControl(const CspProcessorControl&) = delete;
    CspProcessorControl& operator=(const CspProcessorControl&) = delete;

    void processorLoad(uint8_t m, uint8_t operand) override;
    uint8_t processorSense(uint8_t m) override;
    CspSensed processorSenseDetail(uint8_t m) override;

    // Guest time moved on by `instructions` CSP instruction units: tick the
    // I/O clocks, fire the 8-ms timer at its level, and let the CSP IL5 latch
    // raise the level 5 request while the IL5 interrupt is enabled.
    // Then the channel's attachments run what has fallen due and raise
    // their lines (Channel::advance), so the core's sample sees them.
    void advance(uint64_t instructions) override;
    uint64_t quietSteps() const override;
    void passSteps(uint64_t steps) override;
    void setChannel(Channel* channel) { channel_ = channel; }

private:
    CspProcessorControl(CspState& state, const CspFamily& family, std::unique_ptr<CspMspControl> owned,
                        ServiceProcessor& panel);
    void subCodeLoad(uint8_t m, uint8_t sub);
    void setRunControlBit(uint8_t bit, bool on);

    CspState& s_;
    const CspFamily& family_;
    std::unique_ptr<CspMspControl> ownedMsp_;
    CspMspControl& msp_;
    ServiceProcessor& panel_;
    Channel* channel_ = nullptr;
};

}  // namespace sim36::processors::microcode
