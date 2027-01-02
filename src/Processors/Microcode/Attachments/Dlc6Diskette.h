// The diskette logic card, DLC 6: storage device 6 of the data storage
// attachment on the 5362 (and the 5364's BDDA), a register window around a
// uPD765-style controller chip (DT-05, DT-10a, DT-11).
//
// Registers, select byte C0 + r:
//   C1  the chip's main status register (80 request for master, 40 data
//       to the processor, 10 busy).  A read that shows the request arms one
//       data transfer: the next C2 write goes to the chip, or the next C5
//       02 strobe loads C2 from it; when it showed a byte for the processor
//       a C2 read takes it too.  Without it C2 is a plain latch (DT-12).
//   C2  the data latch.
//   C4  status: 01 the chip's interrupt, 08 at speed (CA 10 with a diskette
//       in; in the diagnostic wrap, the last index period in the window),
//       02 / 04 the speed check's fast / slow (04 also stopped: no
//       diskette, or one taken out since the last write); bits 10 and 01
//       written force the device's request, until IOCL D 01 on the
//       attachment clears them.  A write restarts the speed check and clears
//       the head-wear counter.
//   C5  control: 80 interrupt enable, 04 chip reset (an edge), 02 read
//       strobe (an edge).
//   C6  the execution data path: 80 or 20 storage -> chip (a write, or a
//       format's IDs; the diagnostic diskette writes with 60), else chip ->
//       storage.
//   C9  the stepper phases by cylinder mod 4: 08, 88, C0, 48 (DT-11); 04
//       more with C5 30, 00 with C5 01 and 30 (DT-19).
//   CA  diagnostic controls: 80 wrap, 20 an index pulse (an edge, with 80:
//       the head-wear counter in C7 / C8 0F and the speed check, DT-16,
//       DT-17), 10 the drive turning.
//   CB  serializer strobes: 08 buffer -> C3, 06 C3 -> buffer (TD232).
//   Every other register reads back what was written.
//
// The device's request is the chip's interrupt or a forced one, while C5 80
// is on.  A data command moves its data by the attachment's cycle steal, as
// long as the attachment's counters say (DT-15).
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/DisketteMedium.h"
#include "Processors/Microcode/Attachments/FloppyController.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class Dlc6Diskette final : public StorageDevice, private FloppyControllerBus {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a) override;
    // One index period at 360 rpm and the speed check's window either side
    // (DT-16: the window is ASSUMED, any value from 0.4 to 3.6 % fits).
    static constexpr uint64_t kIndexPeriodTenthNanos = 1'666'667'000ULL;
    static constexpr uint64_t kSpeedWindowTenthNanos = 50'000'000ULL;   // 3 %

    Dlc6Diskette(StorageDataPath& path, devices::DisketteDrive* drive);

    uint8_t readRegister(uint8_t reg) override;
    void writeRegister(uint8_t reg, uint8_t value) override;
    bool requestLine() override;
    void attachmentControl(uint8_t m, uint8_t value) override;
    void advance(uint64_t clockTime) override;
    // A diskette change is the host's: the run loop asks after one.
    uint64_t nextDue() const override { return fdc_.nextDue(); }
    std::vector<std::string> describe() override;

    FloppyController& controller() { return fdc_; }

private:
    // FloppyControllerBus
    uint64_t clockTime() const override { return path_.clockTime(); }
    void startTransfer() override;
    std::size_t transferLeft() const override { return left_; }
    std::size_t deliver(const uint8_t* data, std::size_t length) override;
    std::size_t fetch(uint8_t* data, std::size_t length) override;
    bool storageToController() const override { return (reg_[0x6] & 0xA0) != 0; }
    bool diagnosticWrap() const override { return (reg_[0xA] & 0x80) != 0; }
    void resultReady(const std::vector<uint8_t>& result) override;
    void recordsMoved(bool write, long long records) override;

    // A diskette put in or taken out while the drive turns stops the index
    // pulses: the speed check latches slow until C4 is written.
    void noticeChange();
    bool turning() const { return (reg_[0xA] & 0x10) != 0; }

    void indexPulse();
    void serializerStrobe(uint8_t value);

    StorageDataPath& path_;
    devices::DisketteDrive* drive_;
    DisketteMedium medium_;
    FloppyController fdc_;
    std::array<uint8_t, 32> reg_{};
    uint8_t data_ = 0;
    bool armed_ = false;
    bool armedToProcessor_ = false;
    std::size_t left_ = 0;
    uint8_t speed_ = 0;
    bool indexSeen_ = false;
    bool measuredAtSpeed_ = false;
    uint64_t lastIndex_ = 0;
    bool stopped_ = false;
    uint64_t changesSeen_ = 0;
};

}  // namespace sim36::processors::microcode
