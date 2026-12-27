#include "Processors/Microcode/Attachments/DataStorageCoupler.h"

#include <fmt/format.h>

namespace sim36::processors::microcode {

// Only the attachment at B0 is behind this coupler, so transparent mode
// reaches it whatever DB1 holds (the setup loads B0 or A8 there; ASSUMED).
CspAttachment* DataStorageCoupler::target() const
{
    return behind_;
}

void DataStorageCoupler::ioLoad(uint8_t, uint8_t m, uint8_t value)
{
    m &= 0xF;
    if (transparent_) {
        if (m == 0xE) {
            transparent_ = false;
            diagnostic_ = value;
        } else if (CspAttachment* t = target()) {
            t->ioLoad(behindAddress_, m, value);
        }
        return;
    }
    if (m == 0x1) db1_ = value;
    else if (m == 0xE) diagnostic_ = value;
}

uint8_t DataStorageCoupler::ioSense(uint8_t, uint8_t m)
{
    m &= 0xF;
    if (transparent_) {
        CspAttachment* t = target();
        return t != nullptr ? t->ioSense(behindAddress_, m) : 0x00;
    }
    if (m == 0xE) return kStatus;
    if (m == 0x1) return db1_;
    return 0x00;
}

void DataStorageCoupler::ioControlLoad(uint8_t, uint8_t m, uint8_t value)
{
    m &= 0xF;
    if (transparent_) {
        if (CspAttachment* t = target()) t->ioControlLoad(behindAddress_, m, value);
        return;
    }
    switch (m) {
    case 0x1: processorControl_ = value; break;
    case 0x5:
        if (value & 0x10) {
            transparent_ = true;
            transparentTarget_ = db1_;
        }
        break;
    case 0xE: diagnostic_ = value; break;
    default: break;
    }
}

uint8_t DataStorageCoupler::ioControlSense(uint8_t, uint8_t m)
{
    if (transparent_) {
        CspAttachment* t = target();
        return t != nullptr ? t->ioControlSense(behindAddress_, m) : 0x00;
    }
    return 0x00;
}

bool DataStorageCoupler::ioCondition(uint8_t, uint8_t m)
{
    CspAttachment* t = transparent_ ? target() : nullptr;
    return t != nullptr && t->ioCondition(behindAddress_, m);
}

void DataStorageCoupler::ioStorage(uint8_t, uint8_t m, bool toStorage, uint8_t& value)
{
    if (CspAttachment* t = transparent_ ? target() : nullptr) t->ioStorage(behindAddress_, m, toStorage, value);
}

uint8_t DataStorageCoupler::interruptStatus(uint8_t interruptAddress) const
{
    return behind_->interruptStatus(interruptAddress) != 0 ? kSilsbBit : 0x00;
}

std::vector<std::string> DataStorageCoupler::describe() const
{
    return {fmt::format("data storage coupler {:02X}: DB1 {:02X}{}", kAddress, db1_,
                        transparent_ ? fmt::format(", transparent to {:02X}", transparentTarget_) : std::string())};
}

}  // namespace sim36::processors::microcode
