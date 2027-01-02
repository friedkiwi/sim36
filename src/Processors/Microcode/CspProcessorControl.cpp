#include "Processors/Microcode/CspProcessorControl.h"

#include <algorithm>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/MspBridge.h"
#include "Processors/Microcode/ServiceProcessor.h"

namespace sim36::processors::microcode {

namespace {

// The MSP registers the Stage 3 processor forms stand for (06 section 1.1).
constexpr uint16_t kPactCspRegister = 0xA7;
constexpr uint16_t kControlModeRegister = 0x3E;

// The PCR byte, bit 0 the most significant (01 section 8).
constexpr uint8_t kPcrFlag = 0x80;
constexpr uint8_t kPcrPositive = 0x40;
constexpr uint8_t kPcrNegative = 0x20;
constexpr uint8_t kPcrZero = 0x10;
constexpr uint8_t kPcrCarry = 0x08;
constexpr uint8_t kPcrHigh = 0x04;
constexpr uint8_t kPcrLow = 0x02;
constexpr uint8_t kPcrEqual = 0x01;

// Run control byte bits (processor sense 4).  No IBM page defines them; the
// layout is what the self-tests expect (02 section 6.3, S-4, INFERRED).
constexpr uint8_t kRunMspStopLatch = 0x80;
constexpr uint8_t kRunIoServiceRequest = 0x08;
constexpr uint8_t kRunRetryLatch = 0x04;
constexpr uint8_t kRunBit02 = 0x02;

class BridgeControl final : public CspMspControl {
public:
    explicit BridgeControl(MspBridge& b) : b_(b) {}
    void resetMsp() override { b_.resetMspByCsp(); }
    void startMsp() override { b_.startMsp(); }
    void setStopLatch(bool on) override { b_.setStopLatch(on); }
    void setTemporaryStopRequest(bool on) override { b_.setTemporaryStopRequest(on); }
    void setStepMode(bool on) override { b_.setStepMode(on); }
    uint8_t readRegister(uint16_t address) override { return b_.readMspRegister(address); }
    void writeRegister(uint16_t address, uint8_t value) override { b_.writeMspRegister(address, value); }

private:
    MspBridge& b_;
};

CspConditions& runningConditions(CspState& s) { return s.conditions[static_cast<int>(s.level)]; }

// ILBB level codes (P-11).
uint8_t levelCode(CspLevel level)
{
    switch (level) {
    case CspLevel::Main: return 7;
    case CspLevel::L1: return 5;
    case CspLevel::L2: return 4;
    case CspLevel::L3: return 3;
    case CspLevel::L4: return 1;
    case CspLevel::L5: return 0;
    case CspLevel::MachineCheck: break;
    }
    return 7;
}

}  // namespace

// ---- the controls both encodings share ------------------------------------

void CspInterruptControls::enableTimer(CspState& s)
{
    // The period starts when the timer is turned on; turning on a running
    // timer changes nothing (P-28, P-30).
    if (s.timerEnabled) return;
    s.timerEnabled = true;
    s.timerDueAt = s.clockTime + kCspTimerPeriodTenthNanos;
}

// Disabling stops the interrupts; one already raised stays until its reset.
void CspInterruptControls::disableTimer(CspState& s) { s.timerEnabled = false; }
void CspInterruptControls::resetTimerInterrupt(CspState& s) { s.timerLatch = false; }
void CspInterruptControls::loadTimerLevel(CspState& s, uint8_t value)
{
    s.timerLevelCode = value & 3;   // the low 2 bits (P-29)
}

void CspInterruptControls::resetIoClocks(CspState& s)
{
    s.ioClockBase = s.clockTime;
    s.ioClocks = 0;
}

// P-24: the CSP IL5 latch raises the level 5 request while the IL5
// interrupt is enabled.  The request is a latch (P-19): disabling, or
// resetting the CSP latch, leaves a raised request up.
void CspInterruptControls::enableIl5Interrupt(CspState& s)
{
    s.il5InterruptEnabled = true;
    if (s.cspIl5Latch) s.request[5] = true;
}
void CspInterruptControls::disableIl5Interrupt(CspState& s) { s.il5InterruptEnabled = false; }
void CspInterruptControls::setIl5Request(CspState& s) { s.request[5] = true; }
// P-23.  With the CSP latch still set and enabled the request comes back at
// the next sample (advance), after the level has ended (P-10).
void CspInterruptControls::resetIl5Request(CspState& s) { s.request[5] = false; }
void CspInterruptControls::setCspIl5Latch(CspState& s)
{
    s.cspIl5Latch = true;
    if (s.il5InterruptEnabled) s.request[5] = true;
}
void CspInterruptControls::resetCspIl5Latch(CspState& s) { s.cspIl5Latch = false; }
// The MSP's own level 5 request is gated by this enable; the bridge applies
// it (03, rule I-1a).
void CspInterruptControls::enableExternalIl5(CspState& s) { s.externalIl5Enabled = true; }
void CspInterruptControls::disableExternalIl5(CspState& s) { s.externalIl5Enabled = false; }

uint16_t CspInterruptControls::ioClocks(const CspState& s)
{
    return static_cast<uint16_t>(((s.clockTime - s.ioClockBase) / kCspIoClockTickTenthNanos) & 0xFFFF);
}

// ---- processor control -----------------------------------------------------

CspProcessorControl::CspProcessorControl(CspState& state, const CspFamily& family, MspBridge& msp,
                                         ServiceProcessor& panel)
    : CspProcessorControl(state, family, std::make_unique<BridgeControl>(msp), panel)
{
}

CspProcessorControl::CspProcessorControl(CspState& state, const CspFamily& family, CspMspControl& msp,
                                         ServiceProcessor& panel)
    : s_(state), family_(family), msp_(msp), panel_(panel)
{
}

CspProcessorControl::CspProcessorControl(CspState& state, const CspFamily& family,
                                         std::unique_ptr<CspMspControl> owned, ServiceProcessor& panel)
    : s_(state), family_(family), ownedMsp_(std::move(owned)), msp_(*ownedMsp_), panel_(panel)
{
}

CspProcessorControl::~CspProcessorControl() = default;

void CspProcessorControl::setRunControlBit(uint8_t bit, bool on)
{
    s_.runControl = static_cast<uint8_t>(on ? (s_.runControl | bit) : (s_.runControl & ~bit));
}

void CspProcessorControl::processorLoad(uint8_t m, uint8_t operand)
{
    // 02 section 6.1: the register forms.
    switch (m & 0xF) {
    case 0x0: {
        // Load the PCR.  High and Low are decoded, not stored (I-71): their
        // bits in the byte are ignored.
        CspConditions& c = runningConditions(s_);
        c.flag = (operand & kPcrFlag) != 0;
        c.positive = (operand & kPcrPositive) != 0;
        c.negative = (operand & kPcrNegative) != 0;
        c.zero = (operand & kPcrZero) != 0;
        c.carry = (operand & kPcrCarry) != 0;
        c.equal = (operand & kPcrEqual) != 0;
        return;
    }
    case 0x2:
        // The storage control byte.  Bit 01 forces bad parity into control
        // storage stores; the core applies it (INFERRED).
        s_.storageControlByte = operand;
        return;
    case 0x6:
        // Load the PACT CSP register: the processor form of an MSP register
        // A7 write (06 section 1.1).
        msp_.writeRegister(kPactCspRegister, operand);
        return;
    case 0x9:
        msp_.writeRegister(kControlModeRegister, operand);   // the control mode register
        return;
    case 0xA:
        CspInterruptControls::loadTimerLevel(s_, operand);   // P-28, P-29
        return;
    case 0xC:
        s_.bankAddress = (operand & 0x01) != 0;              // BAR: bit 7 of the byte
        return;
    default:
        subCodeLoad(m & 0xF, operand & 0xF);
        return;
    }
}

void CspProcessorControl::subCodeLoad(uint8_t m, uint8_t sub)
{
    // 02 section 6.2.  Rows the table leaves open (1,0 / 1,2, 7,n, D,E, F,0 /
    // F,4, F,A, F,D) change nothing here.
    switch (m) {
    case 0x1:
        if (sub == 0xF) {
            CspConditions& c = runningConditions(s_);   // reset Carry, set Equal
            c.carry = false;
            c.equal = true;
        } else if (family_.convention == CspConvention::S3) {
            s_.bankAddress = false;                     // M-10, Stage 3 only (INFERRED)
        }
        return;
    case 0x8:
        if (sub == 0xF) runningConditions(s_).flag = true;
        return;
    case 0xB:
        if (sub == 0xF) runningConditions(s_).flag = false;
        return;
    case 0xD:
        switch (sub) {
        case 0x0: CspInterruptControls::disableIl5Interrupt(s_); return;
        case 0x1:
            CspInterruptControls::enableIl5Interrupt(s_);
            if (channel_ != nullptr) channel_->askAll();
            return;
        case 0x2: CspInterruptControls::resetIl5Request(s_); return;
        case 0x3: CspInterruptControls::setIl5Request(s_); return;
        case 0x4: CspInterruptControls::disableExternalIl5(s_); return;
        case 0x5:
            CspInterruptControls::enableExternalIl5(s_);
            if (channel_ != nullptr) channel_->askAll();
            return;
        case 0x6: CspInterruptControls::resetCspIl5Latch(s_); return;
        case 0x7: CspInterruptControls::setCspIl5Latch(s_); return;
        case 0x8: s_.bankAddress = false; return;
        case 0x9: s_.bankAddress = true; return;
        case 0xA: CspInterruptControls::disableTimer(s_); return;
        case 0xB: CspInterruptControls::enableTimer(s_); return;
        case 0xC: CspInterruptControls::resetTimerInterrupt(s_); return;
        case 0xD: CspInterruptControls::resetIoClocks(s_); return;
        default: return;
        }
    case 0xE:
        switch (sub) {
        case 0x0:
        case 0x9:
        case 0xA:
        case 0xC:
        case 0xD:
            panel_.light(s_, sub);
            return;
        case 0x1:
        case 0x2:
            // Set / reset the I/O service request: run control bit 08; the
            // MSP runs one step at a time while it is set.
            setRunControlBit(kRunIoServiceRequest, sub == 0x1);
            msp_.setStepMode(sub == 0x1);
            return;
        case 0x3:
            // Processor check halt: the microcode's usual error report.  The
            // CSP stops with the SRC in LSR 0B.
            s_.stop = CspStop::ProcessorCheckHalt;
            s_.stopDetail = "processor check halt (processor load E,3)";
            return;
        case 0x4: s_.checksEnabled = false; return;   // P-35
        case 0x7: s_.checksEnabled = true; return;
        case 0x5:
            // P-21: a request already pending is let in one instruction late.
            s_.enablePending = !s_.interruptsEnabled;
            s_.interruptsEnabled = true;
            return;
        case 0x6: s_.interruptsEnabled = false; return;   // P-22: requests stay latched
        case 0x8: msp_.resetMsp(); return;
        case 0xB: msp_.startMsp(); return;
        case 0xF: msp_.setTemporaryStopRequest(false); return;
        default: return;
        }
    case 0xF:
        switch (sub) {
        case 0x1:
        case 0x5:
            setRunControlBit(kRunMspStopLatch, sub == 0x5);
            msp_.setStopLatch(sub == 0x5);
            return;
        case 0x2:
            // Reset the machine-check latch: back to the interrupted level
            // (P-33).  The error byte is cleared with it, as the reference
            // model does (INFERRED).
            s_.processorErrorByte = 0;
            s_.machineCheckResetRequest = true;
            return;
        case 0x3:
            setRunControlBit(kRunBit02, false);
            msp_.setTemporaryStopRequest(true);
            return;
        case 0x6:
            // Reset the retry latch and the 3-second time-out.
            setRunControlBit(kRunBit02, true);
            setRunControlBit(kRunRetryLatch, false);
            return;
        case 0x7: setRunControlBit(kRunRetryLatch, true); return;
        case 0x9: s_.machineCheckSetRequest = true; return;      // P-35: even with checks disabled
        case 0xB: s_.baseDisplacementDisabled = true; return;    // the next op 3 is a JIO
        case 0xC: panel_.hardwareIpl(s_); return;
        case 0xE: panel_.processorWait(s_); return;
        case 0xF: panel_.powerOffRequest(s_); return;
        default: return;
        }
    default:
        return;
    }
}

uint8_t CspProcessorControl::processorSense(uint8_t m) { return static_cast<uint8_t>(processorSenseDetail(m).value); }

CspSensed CspProcessorControl::processorSenseDetail(uint8_t m)
{
    // 02 section 6.3.
    CspSensed r;
    switch (m & 0xF) {
    case 0x0: r.value = s_.storageErrorByte; break;
    case 0x1: r.value = s_.storageControlByte; break;
    case 0x2: r.value = CspInterruptControls::ioClocks(s_) & 0xFF; break;
    case 0x3:
        // ILBB (P-11): the running level's code; on the machine-check level
        // 08 + the interrupted level's.
        r.value = s_.level == CspLevel::MachineCheck ? 0x08 | levelCode(s_.interruptedLevel) : levelCode(s_.level);
        break;
    case 0x4: r.value = s_.runControl; break;
    case 0x5: r.value = panel_.displayLow(); break;
    case 0x6:
        r.value = CspInterruptControls::ioClocks(s_);   // the whole 16-bit register (P-31)
        r.word = true;
        break;
    case 0x7: r.value = panel_.iplStatusByte(); break;
    case 0x8: r.value = msp_.readRegister(kControlModeRegister); break;
    case 0x9: r.value = panel_.displayHigh(); break;
    case 0xA: r.value = s_.processorErrorByte; break;
    case 0xB: {
        // The PCR with High and Low decoded (I-71).
        const CspConditions& c = runningConditions(s_);
        uint8_t v = (c.flag ? kPcrFlag : 0) | (c.positive ? kPcrPositive : 0) | (c.negative ? kPcrNegative : 0) |
                    (c.zero ? kPcrZero : 0) | (c.carry ? kPcrCarry : 0) | (c.equal ? kPcrEqual : 0);
        if (!c.equal) v |= c.carry ? kPcrHigh : kPcrLow;
        r.value = v;
        break;
    }
    case 0xC: r.value = s_.bankAddress ? 1 : 0; break;
    case 0xE: r.value = msp_.readRegister(kPactCspRegister); break;
    default:
        // D and F are not defined; the panel answers them with no data and
        // the register keeps its value.
        r.none = true;
        break;
    }
    return r;
}

void CspProcessorControl::advance(uint64_t instructions)
{
    if (instructions == 0) return;
    s_.clockTime += instructions * kCspTenthNanosPerInstruction;
    // P-30: the timer raises its interrupt once per period while enabled.
    if (s_.timerEnabled && s_.clockTime >= s_.timerDueAt) {
        s_.timerLatch = true;
        uint64_t late = s_.clockTime - s_.timerDueAt;
        s_.timerDueAt += (late / kCspTimerPeriodTenthNanos + 1) * kCspTimerPeriodTenthNanos;
    }
    s_.ioClocks = CspInterruptControls::ioClocks(s_);
    // P-24: the CSP IL5 latch, sampled while the IL5 interrupt is enabled.
    if (s_.cspIl5Latch && s_.il5InterruptEnabled) s_.request[5] = true;
    if (channel_ != nullptr) channel_->advance(instructions);
}

// What advance() looks at: the timer, the CSP IL5 latch and the channel.
uint64_t CspProcessorControl::quietSteps() const
{
    if (s_.cspIl5Latch && s_.il5InterruptEnabled) return 0;
    const uint64_t steps = s_.timerEnabled ? cspStepsBefore(s_.timerDueAt, s_.clockTime) : ~uint64_t{0};
    return steps == 0 || channel_ == nullptr ? steps : std::min(steps, channel_->quietSteps());
}

void CspProcessorControl::passSteps(uint64_t steps)
{
    s_.clockTime += steps * kCspTenthNanosPerInstruction;
    s_.ioClocks = CspInterruptControls::ioClocks(s_);
    if (channel_ != nullptr) channel_->passSteps(steps);
}

}  // namespace sim36::processors::microcode
