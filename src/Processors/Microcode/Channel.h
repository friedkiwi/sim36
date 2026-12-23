// The CSP's channel: the attachments addressed by WR0 low, the channel's own
// commands at device 00 (channel register, channel error byte, parity mode,
// I/O clocks, and on the P3 families the timer and level 5 controls), the
// SILSB answer and the absent-device check.  An I/O to an address no
// attachment answers sets CEB 40, and with checks enabled raises a machine
// check with the family's PEB bits.
#pragma once

#include <cstdint>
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

    void attach(std::unique_ptr<CspAttachment> card);
    // Where an absent-device machine check goes.
    void setCore(CspCore* core) { core_ = core; }

private:
    CspAttachment* find(uint8_t device);
    void absent(uint8_t device);

    CspState& s_;
    const CspFamily& family_;
    std::vector<std::unique_ptr<CspAttachment>> cards_;
    CspCore* core_ = nullptr;
};

}  // namespace sim36::processors::microcode
