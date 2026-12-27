// The data storage controller's bus coupler at A0, on a 5362 with a 6157
// tape (section 18.7).  It has no processor of its own that SIM/36 models:
// what it does for the CSP is pass I/O through to the data storage
// attachment at B0 once it is in transparent mode.
//
//   - IOL E / IOCL E load its diagnostic register; IOS E reads 20, whatever
//     was loaded (the setup's probes load 20 and then 00 and want 20 both
//     times);
//   - IOL 1 loads DB1 (the setup loads B0 or A8); IOCL 1 (the processor
//     control) is taken and does nothing here;
//   - IOCL 5 with 10 enters transparent mode; then IOL, IOCL, IOS, IOCS, the
//     conditions and cycle steal go to the attachment at B0, the only card
//     behind the coupler, until an IOL E takes the coupler out of it;
//   - when the card behind it has its interrupt line up, the coupler answers
//     SILSB with its own bit, 02.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class DataStorageCoupler final : public CspAttachment {
public:
    static constexpr uint8_t kAddress = 0xA0;
    static constexpr uint8_t kStatus = 0x20;     // IOS E
    static constexpr uint8_t kSilsbBit = 0x02;

    // `behind` is the card transparent mode reaches (the data storage
    // attachment at B0); the channel owns it.
    explicit DataStorageCoupler(CspAttachment* behind, uint8_t behindAddress)
        : behind_(behind), behindAddress_(behindAddress)
    {
    }

    void checkpoint(CspArchive& a) override;
    std::vector<std::string> describe() const override;
    bool answers(uint8_t device) const override { return device == kAddress; }
    void ioLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioSense(uint8_t device, uint8_t m) override;
    void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioControlSense(uint8_t device, uint8_t m) override;
    bool ioCondition(uint8_t device, uint8_t m) override;
    void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) override;
    uint8_t interruptStatus(uint8_t interruptAddress) const override;

    bool transparent() const { return transparent_; }

private:
    // The card transparent mode reaches.
    CspAttachment* target() const;

    CspAttachment* behind_;
    uint8_t behindAddress_;
    uint8_t db1_ = 0;
    uint8_t diagnostic_ = 0;
    uint8_t processorControl_ = 0;
    bool transparent_ = false;
    uint8_t transparentTarget_ = 0;
};

}  // namespace sim36::processors::microcode
