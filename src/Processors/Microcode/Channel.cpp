#include "Processors/Microcode/Channel.h"

#include <algorithm>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspProcessorControl.h"

namespace sim36::processors::microcode {

namespace {
constexpr uint8_t kChannel = 0x00;
constexpr uint8_t kCebInvalidDeviceAddress = 0x40;
constexpr uint8_t kCebBadParityOut = 0x04;
constexpr uint8_t kPebChannelCheck = 0x02;
}  // namespace

Channel::Channel(CspState& state, const CspFamily& family) : s_(state), family_(family) {}

void Channel::attach(std::unique_ptr<CspAttachment> card)
{
    card->connect(*this);
    cards_.push_back(std::move(card));
    asked_.emplace_back();
    asked_.back().steps = steps_;
    askAll();
}

void Channel::askCards()
{
    const bool all = askAll_;
    askAll_ = false;
    uint64_t next = CspAttachment::kNever;
    std::bitset<6> lines;
    for (std::size_t i = 0; i < cards_.size(); ++i) {
        Asked& a = asked_[i];
        if (all || told_ >= a.due) {
            CspAttachment& c = *cards_[i];
            const uint64_t steps = steps_ - a.steps;
            a.steps = steps_;
            c.advance(told_, steps);
            a.lines = c.interruptLines();
            a.due = c.nextDue();
        }
        // Card by card: a line that falls resets its level's latch in
        // advance(), and only the lines of the cards after it set the latch
        // again at this sample.
        s_.request |= a.lines;
        lines |= a.lines;
        next = std::min(next, a.due);
    }
    lines_ = lines;
    nextDue_ = askAll_ ? 0 : next;
}

void Channel::bringUpCards()
{
    for (std::size_t i = 0; i < cards_.size(); ++i) bringUp(i);
}

void Channel::settleCore() const
{
    if (core_ != nullptr) core_->settle();
}

uint16_t Channel::lsr(uint8_t address) const
{
    settleCore();
    return s_.lsr[address & 0x3F];
}

void Channel::setLsr(uint8_t address, uint16_t value)
{
    if (core_ != nullptr) core_->disturb();
    s_.lsr[address & 0x3F] = value;
}

void Channel::resetInterruptRequest(int level)
{
    if (level >= 1 && level <= 4) s_.request[level] = false;
}

bool Channel::cycleStealControl(uint16_t address, bool write, uint16_t& word)
{
    if (controlStore_ == nullptr || !controlStore_->installed(address)) return false;
    settleCore();
    if (write)
        controlStore_->setWord(address, word);
    else
        word = controlStore_->word(address);
    return true;
}

bool Channel::cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value)
{
    return mainStorage_ != nullptr && mainStorage_->cycleStealMain(address, atrGroup, write, value);
}

void Channel::machineCheck(uint8_t pebBits)
{
    settleCore();   // a loop may sense the PEB
    s_.processorErrorByte |= pebBits;
    if (sink_)
        sink_(pebBits);
    else if (core_ != nullptr)
        core_->machineCheck(pebBits);
}

// I-70: no attachment answers the address.  CEB 40; with checks enabled a
// machine check with the family's PEB bits (02 on the 5360, none on the
// 536x, M-08), the machine-check level entered after the instruction.
void Channel::absent(uint8_t)
{
    s_.channelErrorByte |= kCebInvalidDeviceAddress;
    if (s_.checksEnabled) machineCheck(family_.absentDevicePeb);
}

// A sense to an address no attachment answers reads the undriven bus: 00
// (section 18.7, ASSUMED value).  It is not "the register keeps its value":
// the setup's probes load the expected answer into the target register
// before the sense, and would then take every missing attachment for a
// present one.
CspSensed Channel::absentSense(uint8_t device)
{
    absent(device);
    CspSensed r;
    r.value = 0x00;
    return r;
}

// On the 5360 before Stage 3 an I/O load or I/O control load sent in forced
// even parity mode goes out with bad parity: CEB 04 and, with checks
// enabled, a channel check (M-07).  The parity mode commands themselves
// (IOCL 5 / 6 at the channel) are exempt.
bool Channel::evenParityLoadChecked(uint8_t device, bool control, uint8_t m)
{
    if (!family_.evenParityLoadCheck || !s_.evenParity) return false;
    if (device == kChannel && control && (m == 0x5 || m == 0x6)) return false;
    s_.channelErrorByte |= kCebBadParityOut;
    if (s_.checksEnabled) machineCheck(kPebChannelCheck);
    return true;
}

CspSensed Channel::channelSensed(uint16_t value, bool word)
{
    CspSensed r;
    r.value = value;
    r.word = word;
    if (s_.evenParity) {
        // P-37: the byte carries bad parity; on the 5360 the sense itself is
        // checked at once (M-07), on the 536x only a later read.
        r.badParity = true;
        if (family_.evenParitySensePeb != 0) {
            if (s_.checksEnabled)
                machineCheck(family_.evenParitySensePeb);
            else
                s_.processorErrorByte |= family_.evenParitySensePeb;
        }
    }
    return r;
}

// ---- device 00: the channel's own commands (02 section 7) -----------------

// The P3 timer and level 5 controls are I/O loads to the channel (P-23,
// P-24, P-28; 06 section 1.1).
void Channel::channelLoad(uint8_t m, uint8_t value)
{
    switch (m) {
    case 0x0: CspInterruptControls::enableTimer(s_); return;
    case 0x1: CspInterruptControls::disableIl5Interrupt(s_); return;
    case 0x2: CspInterruptControls::resetIl5Request(s_); return;
    case 0x3: CspInterruptControls::resetTimerInterrupt(s_); return;
    case 0x4:
        CspInterruptControls::enableIl5Interrupt(s_);
        askAll();
        return;
    case 0x5: CspInterruptControls::disableTimer(s_); return;
    case 0x6: CspInterruptControls::loadTimerLevel(s_, value); return;
    case 0x7: CspInterruptControls::setIl5Request(s_); return;
    case 0x8: CspInterruptControls::disableExternalIl5(s_); return;
    case 0x9:
        CspInterruptControls::enableExternalIl5(s_);
        askAll();
        return;
    default: return;   // no other I/O load is defined at the channel
    }
}

void Channel::channelControlLoad(uint8_t m, uint8_t value)
{
    switch (m) {
    case 0x1: s_.channelRegister = value; return;
    case 0x2: s_.channelErrorByte = 0; return;
    case 0x4: CspInterruptControls::resetCspIl5Latch(s_); return;
    case 0x5: s_.evenParity = false; return;   // odd parity, the normal mode
    case 0x6: s_.evenParity = true; return;
    case 0x7: CspInterruptControls::setCspIl5Latch(s_); return;
    case 0xC: CspInterruptControls::resetIoClocks(s_); return;   // P-31
    default: return;
    }
}

// ---- the port ----------------------------------------------------------------

void Channel::ioLoad(uint8_t device, uint8_t m, uint8_t value)
{
    if (evenParityLoadChecked(device, false, m)) return;
    if (device == kChannel) {
        channelLoad(m & 0xF, value);
        return;
    }
    if (!withCard(device, [&](CspAttachment& card) { card.ioLoad(device, m, value); })) absent(device);
}

void Channel::ioControlLoad(uint8_t device, uint8_t m, uint8_t value)
{
    if (evenParityLoadChecked(device, true, m)) return;
    if (device == kChannel) {
        channelControlLoad(m & 0xF, value);
        return;
    }
    if (!withCard(device, [&](CspAttachment& card) { card.ioControlLoad(device, m, value); })) absent(device);
}

uint8_t Channel::ioSense(uint8_t device, uint8_t m) { return static_cast<uint8_t>(ioSenseDetail(device, m).value); }
uint8_t Channel::ioControlSense(uint8_t device, uint8_t m)
{
    return static_cast<uint8_t>(ioControlSenseDetail(device, m).value);
}

bool Channel::steadySense(uint8_t device, uint8_t m, uint8_t& value)
{
    for (const auto& c : cards_)
        if (c->answers(device)) return c->steadySense(m, value);
    return false;
}

CspSensed Channel::ioSenseDetail(uint8_t device, uint8_t m)
{
    if (device == kChannel) {
        switch (m & 0xF) {
        case 0x0: return channelSensed(s_.channelRegister, false);
        case 0x1: return channelSensed(s_.channelErrorByte, false);
        case 0x2: return channelSensed(CspInterruptControls::ioClocks(s_) & 0xFF, false);   // P-31
        case 0x3: return channelSensed(CspInterruptControls::ioClocks(s_), true);
        default: return {};   // not defined: 00
        }
    }
    CspSensed r;
    if (withCard(device, [&](CspAttachment& card) { r.value = card.ioSense(device, m); })) return r;
    return absentSense(device);
}

CspSensed Channel::ioControlSenseDetail(uint8_t device, uint8_t m)
{
    if (device == kChannel) {
        switch (m & 0xF) {
        // The bus state, two bytes each (02 section 7, M-09 PARKED).
        case 0x4: return channelSensed(family_.channelBusData, true);
        case 0x5: return channelSensed(family_.channelBusTag, true);
        default: return {};
        }
    }
    CspSensed r;
    if (withCard(device, [&](CspAttachment& card) { r.value = card.ioControlSense(device, m); })) return r;
    return absentSense(device);
}

// I-67: every attachment whose interrupt line is up at the interrupt address
// answers with its bit; no attachment is not an error.
uint8_t Channel::senseInterruptLevelStatus(uint8_t interruptAddress)
{
    uint8_t v = 0;
    for (auto& c : cards_) v |= c->interruptStatus(interruptAddress);
    return v;
}

// IOBOC and JIO.  The channel defines no conditions; an absent device's
// condition is not met and it is an I/O to an absent device as well.
bool Channel::ioCondition(uint8_t device, uint8_t m)
{
    if (device == kChannel) return false;
    bool met = false;
    if (!withCard(device, [&](CspAttachment& card) { met = card.ioCondition(device, m); })) absent(device);
    return met;
}

void Channel::ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value)
{
    if (device == kChannel) return;   // nothing moves at the channel
    if (!withCard(device, [&](CspAttachment& card) { card.ioStorage(device, m, toStorage, value); })) absent(device);
}

}  // namespace sim36::processors::microcode
