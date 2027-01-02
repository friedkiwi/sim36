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

#include <bitset>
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
    // Called before an interrupt sample, but only when the card is due
    // (nextDue) or the channel asks every card (Channel::askAll).  The count
    // is that of the samples since the last call; the card said that it had
    // nothing to do at all but the last of them.
    virtual void advance(uint64_t clockTime, uint64_t cspInstructions)
    {
        (void)clockTime;
        (void)cspInstructions;
    }
    // The guest time from which the card needs advance() again if there is
    // no I/O before then: until that time neither its state nor its lines
    // change by themselves.  0 is always, kNever not without I/O.
    static constexpr uint64_t kNever = ~uint64_t{0};
    virtual uint64_t nextDue() const { return 0; }
    // Whether an operation the guest started is under way.  A machine with
    // one is not idle.
    virtual bool working() const { return nextDue() != kNever; }
    // The guest time the card was not told of while it was not due.  Called
    // before it is saved; nothing falls due here.
    virtual void noteTime(uint64_t clockTime) { (void)clockTime; }
    // `steps` samples have gone by while the card was not due.  Called before
    // an I/O to it, before it is saved and at the end of a run, for a card
    // that counts them.
    virtual void passSteps(uint64_t steps) { (void)steps; }
    // CspIoPort's, for a device the card answers.
    virtual bool steadySense(uint8_t m, uint8_t& value) const
    {
        (void)m;
        (void)value;
        return false;
    }
    // The card's interrupt lines that are up, bit k for level k (1-4).  A
    // line is a level computed from the card's state; it sets the level's
    // request latch at each sample while it is up (TM-10).
    virtual uint8_t interruptLines() const { return 0; }
    bool interruptLine(int level) const { return ((interruptLines() >> level) & 1) != 0; }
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
    bool steadySense(uint8_t device, uint8_t m, uint8_t& value) override;
    CspSensed ioSenseDetail(uint8_t device, uint8_t m) override;
    CspSensed ioControlSenseDetail(uint8_t device, uint8_t m) override;

    void attach(std::unique_ptr<CspAttachment> card);
    const std::vector<std::unique_ptr<CspAttachment>>& attachments() const { return cards_; }
    // Every card off the channel (a power-on builds them again).
    void detachAll()
    {
        cards_.clear();
        asked_.clear();
        told_ = 0;
        askAll();
    }
    // The storages a cycle steal reaches.  Without them a cycle steal moves
    // nothing (a test of the channel alone).
    void connectStorage(ControlStore& controlStore, CspCycleStealPort& mainStorage)
    {
        controlStore_ = &controlStore;
        mainStorage_ = &mainStorage;
    }
    // Guest time moved on by `instructions` CSP instructions (processor
    // control's advance): each attachment that is due runs, then every line
    // that is up sets its level's request latch.
    void advance(uint64_t instructions)
    {
        told_ = s_.clockTime;
        steps_ += instructions;
        if (told_ >= nextDue_)
            askCards();
        else
            s_.request |= lines_;
    }
    // Ask every card at the next advance, due or not.  The channel does it
    // itself around each I/O; anything else that changes a card, or what a
    // card said its due time by, from outside (the host's media, the other
    // side of a bus coupler, the level 5 enables) has to call it.
    void askAll()
    {
        askAll_ = true;
        nextDue_ = 0;
    }
    // The earliest time a card is due: before it, and with no I/O, advance()
    // does no more than set the latches of the lines in interruptLines().
    uint64_t nextDue() const { return nextDue_; }
    uint8_t interruptLines() const { return static_cast<uint8_t>(lines_.to_ulong()); }
    // How many calls of advance(1) would only move the time, and that many
    // in one (CspProcessorPort).
    uint64_t quietSteps() const
    {
        return askAll_ || lines_.any() ? 0 : cspStepsBefore(nextDue_, s_.clockTime);
    }
    void passSteps(uint64_t steps)
    {
        told_ = s_.clockTime;
        steps_ += steps;
    }
    // Tell every card of the samples it was not asked at.
    void bringUpCards();
    // The guest time at the last advance.  CspState::clockTime can be later:
    // an instruction's main storage access moves it on.
    uint64_t told() const { return told_; }
    bool empty() const { return cards_.empty(); }
    // Where an absent-device machine check goes.
    void setCore(CspCore* core) { core_ = core; }
    // The same, for a test without a core.  Takes precedence over the core.
    void setMachineCheckSink(std::function<void(uint8_t pebBits)> sink) { sink_ = std::move(sink); }

private:
    void askCards();
    void bringUp(std::size_t card)
    {
        const uint64_t missed = steps_ - asked_[card].steps;
        if (missed == 0) return;
        asked_[card].steps = steps_;
        cards_[card]->passSteps(missed);
    }
    // A card is about to use the CSP's registers or control storage.
    void settleCore() const;
    // Run `io` on the card at `device`; false when none answers.
    template <typename Io>
    bool withCard(uint8_t device, const Io& io)
    {
        for (std::size_t i = 0; i < cards_.size(); ++i) {
            const std::unique_ptr<CspAttachment>& c = cards_[i];
            if (!c->answers(device)) continue;
            bringUp(i);
            // Before it too: a start of a controller processor advances the
            // channel inside the I/O.
            askAll();
            io(*c);
            askAll();
            return true;
        }
        return false;
    }
    void absent(uint8_t device);
    CspSensed absentSense(uint8_t device);
    void machineCheck(uint8_t pebBits);
    bool evenParityLoadChecked(uint8_t device, bool control, uint8_t m);
    CspSensed channelSensed(uint16_t value, bool word);
    // CspChannelHost
    uint64_t clockTime() const override { return s_.clockTime; }
    void resetInterruptRequest(int level) override;
    uint16_t lsr(uint8_t address) const override;
    void setLsr(uint8_t address, uint16_t value) override;
    bool cycleStealControl(uint16_t address, bool write, uint16_t& word) override;
    bool cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value) override;
    void channelLoad(uint8_t m, uint8_t value);
    void channelControlLoad(uint8_t m, uint8_t value);

    CspState& s_;
    const CspFamily& family_;
    std::vector<std::unique_ptr<CspAttachment>> cards_;
    // What each card answered when it was last asked, by its place in cards_.
    struct Asked {
        uint64_t due = 0;
        uint64_t steps = 0;   // steps_ then
        std::bitset<6> lines;
    };
    std::vector<Asked> asked_;
    uint64_t nextDue_ = 0;      // the earliest due; 0 with askAll_
    std::bitset<6> lines_;      // every card's lines
    bool askAll_ = true;
    uint64_t told_ = 0;
    uint64_t steps_ = 0;        // the samples so far
    CspCore* core_ = nullptr;
    std::function<void(uint8_t)> sink_;
    ControlStore* controlStore_ = nullptr;
    CspCycleStealPort* mainStorage_ = nullptr;
};

}  // namespace sim36::processors::microcode
