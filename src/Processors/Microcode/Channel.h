// The CSP's channel: the attachments addressed by WR0 low, the channel's own
// commands at device 00 (channel register, channel error byte, parity mode,
// I/O clocks, and on the P3 families the timer and level 5 controls), the
// SILSB answer and the absent-device check.  An I/O to an address no
// attachment answers sets CEB 40, and with checks enabled raises a machine
// check with the family's PEB bits.
//
// A sense from the channel in forced even parity mode (IOCL 6) delivers a
// byte with bad parity (P-37): the answer says so and the core marks it.  An
// I/O storage transfer at device 00 moves nothing: `value` is left as the
// core passed it.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspCore;

// One attachment card on the channel.  Milestone 3's disk, diskette, tape
// and work station attachments implement this.
class CspAttachment {
public:
    virtual ~CspAttachment() = default;
    // Whether this card answers the device address.
    virtual bool answers(uint8_t device) const = 0;
    virtual void ioLoad(uint8_t device, uint8_t m, uint8_t value) = 0;
    virtual uint8_t ioSense(uint8_t device, uint8_t m) = 0;
    virtual void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) = 0;
    virtual uint8_t ioControlSense(uint8_t device, uint8_t m) = 0;
    virtual bool ioCondition(uint8_t device, uint8_t m) = 0;
    virtual void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) = 0;
    // The bits this card answers SILSB with at an interrupt address; 0 when
    // its interrupt line is down there.
    virtual uint8_t interruptStatus(uint8_t interruptAddress) const = 0;
    // The card's interrupt lines: bit k (1-4) set while its line to level k
    // is up.  The channel raises a level's request when the OR of every
    // card's line rises and drops it when the OR falls.
    virtual uint8_t interruptLines() const { return 0; }
    // Guest time moved on by `instructions` CSP instructions (a controller
    // processor runs, an operation in progress completes).
    virtual void advance(uint64_t instructions) { (void)instructions; }
    // Power-on: the card's reset state.
    virtual void powerOnReset() {}
};

class Channel final : public CspIoPort {
public:
    Channel(CspState& state, const CspFamily& family);

    void ioLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioSense(uint8_t device, uint8_t m) override;
    void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioControlSense(uint8_t device, uint8_t m) override;
    uint8_t senseInterruptLevelStatus(uint8_t interruptAddress) override;
    bool ioCondition(uint8_t device, uint8_t m) override;
    void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) override;
    CspSensed ioSenseDetail(uint8_t device, uint8_t m) override;
    CspSensed ioControlSenseDetail(uint8_t device, uint8_t m) override;

    void attach(std::unique_ptr<CspAttachment> card);
    // Guest time for the cards, then their interrupt lines.  The processor
    // control's device clock calls it once per CSP instruction.
    void advance(uint64_t instructions);
    // Raise or drop the level 1-4 requests where the cards' lines changed.
    void refreshInterruptLines();
    bool empty() const { return cards_.empty(); }
    // Power-on: every card's reset, no line up.
    void powerOnReset();
    // Where an absent-device machine check goes.
    void setCore(CspCore* core) { core_ = core; }
    // The same, for a test without a core.  Takes precedence over the core.
    void setMachineCheckSink(std::function<void(uint8_t pebBits)> sink) { sink_ = std::move(sink); }

private:
    CspAttachment* find(uint8_t device);
    void absent(uint8_t device);
    void machineCheck(uint8_t pebBits);
    bool evenParityLoadChecked(uint8_t device, bool control, uint8_t m);
    CspSensed channelSensed(uint16_t value, bool word);
    void channelLoad(uint8_t m, uint8_t value);
    void channelControlLoad(uint8_t m, uint8_t value);

    CspState& s_;
    const CspFamily& family_;
    std::vector<std::unique_ptr<CspAttachment>> cards_;
    CspCore* core_ = nullptr;
    std::function<void(uint8_t)> sink_;
    // The OR of the cards' lines as last seen.
    uint8_t lines_ = 0;
};

}  // namespace sim36::processors::microcode
