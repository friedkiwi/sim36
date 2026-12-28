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
#include <string>
#include <vector>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class CspCore;
class ControlStore;

// The main storage side of a cycle steal (CH-06, SO-21): one byte at a
// 16-bit address the attachment's address register holds, real or
// translated as the PACT CSP register says, and when translated through the
// I/O ATR group the attachment names (`atrGroup` is the system address of
// the group's first ATR: E0 or A0).  False when nothing moved: an invalid or
// protected ATR, or an address beyond main storage.  MspBridge implements it.
class CspCycleStealPort {
public:
    virtual ~CspCycleStealPort() = default;
    virtual bool cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value) = 0;
};

// What the channel lends the attachments on it: guest time, the interrupt
// request latches an attachment's own reset command clears, the local
// storage register an attachment names as its cycle-steal address, and the
// two storages a cycle steal reaches.
class CspChannelHost {
public:
    virtual ~CspChannelHost() = default;
    // Guest time in tenths of a nanosecond (CspState::clockTime).
    virtual uint64_t clockTime() const = 0;
    // Interrupt level k's (1-4) request latch off: the device's own reset
    // (TM-10).  A line still up sets it again at the next sample.
    virtual void resetInterruptRequest(int level) = 0;
    virtual uint16_t lsr(uint8_t address) const = 0;
    virtual void setLsr(uint8_t address, uint16_t value) = 0;
    // One control storage word by word address; false when it is beyond
    // installed control storage or no storage is connected.  A store goes
    // through ControlStore::setWord, so `watch cs` sees it.
    virtual bool cycleStealControl(uint16_t address, bool write, uint16_t& word) = 0;
    // One main storage byte (CspCycleStealPort).
    virtual bool cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value) = 0;
};

// One attachment card on the channel.  Milestone 3's disk, diskette, tape
// and work station attachments implement this.
class CspAttachment {
public:
    // Its part of a checkpoint (CspArchive.h).  A card that has none refuses.
    virtual void checkpoint(CspArchive& a);
    virtual ~CspAttachment() = default;
    // The channel it is on: Channel::attach() calls it once.
    virtual void connect(CspChannelHost& host) { (void)host; }
    // Guest time moved on to `clockTime` (tenths of a nanosecond), the CSP
    // having run `cspInstructions` more instructions: run what has fallen
    // due (a device completing, a controller processor's instructions).
    // Called before each interrupt sample, so with no attachment there is
    // no cost.
    virtual void advance(uint64_t clockTime, uint64_t cspInstructions)
    {
        (void)clockTime;
        (void)cspInstructions;
    }
    // Whether the card's interrupt line to level k (1-4) is up.  A line is
    // a level computed from the card's state each time it is sampled; it
    // sets the level's request latch (TM-10).
    virtual bool interruptLine(int level) const
    {
        (void)level;
        return false;
    }
    // Lines for `show devices`: the card's address, latches and devices.
    virtual std::vector<std::string> describe() const { return {}; }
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
};

class Channel final : public CspIoPort, private CspChannelHost {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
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
    const std::vector<std::unique_ptr<CspAttachment>>& attachments() const { return cards_; }
    // Every card off the channel (a power-on builds them again).
    void detachAll() { cards_.clear(); }
    // The storages a cycle steal reaches.  Without them a cycle steal moves
    // nothing (a test of the channel alone).
    void connectStorage(ControlStore& controlStore, CspCycleStealPort& mainStorage)
    {
        controlStore_ = &controlStore;
        mainStorage_ = &mainStorage;
    }
    // Guest time moved on by `instructions` CSP instructions (processor
    // control's advance): each attachment runs what is due, then every line
    // that is up sets its level's request latch.  Nothing to do on an empty
    // channel.
    void advance(uint64_t instructions);
    bool empty() const { return cards_.empty(); }
    // Where an absent-device machine check goes.
    void setCore(CspCore* core) { core_ = core; }
    // The same, for a test without a core.  Takes precedence over the core.
    void setMachineCheckSink(std::function<void(uint8_t pebBits)> sink) { sink_ = std::move(sink); }

private:
    CspAttachment* find(uint8_t device);
    void absent(uint8_t device);
    CspSensed absentSense(uint8_t device);
    void machineCheck(uint8_t pebBits);
    bool evenParityLoadChecked(uint8_t device, bool control, uint8_t m);
    CspSensed channelSensed(uint16_t value, bool word);
    // CspChannelHost
    uint64_t clockTime() const override { return s_.clockTime; }
    void resetInterruptRequest(int level) override;
    uint16_t lsr(uint8_t address) const override { return s_.lsr[address & 0x3F]; }
    void setLsr(uint8_t address, uint16_t value) override { s_.lsr[address & 0x3F] = value; }
    bool cycleStealControl(uint16_t address, bool write, uint16_t& word) override;
    bool cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value) override;
    void channelLoad(uint8_t m, uint8_t value);
    void channelControlLoad(uint8_t m, uint8_t value);

    CspState& s_;
    const CspFamily& family_;
    std::vector<std::unique_ptr<CspAttachment>> cards_;
    CspCore* core_ = nullptr;
    std::function<void(uint8_t)> sink_;
    ControlStore* controlStore_ = nullptr;
    CspCycleStealPort* mainStorage_ = nullptr;
};

}  // namespace sim36::processors::microcode
