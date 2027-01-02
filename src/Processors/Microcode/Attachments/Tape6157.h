// The 6157 streaming tape adapter: storage device 2 of the data storage
// attachment on the 5362, a register window on the QIC-02 interface of the
// drive behind it (Qic02Drive; section 18.7 grades each rule).
//
// Registers, select byte 40 + r:
//   44  status and latches.  Read: 10 Ready, 04 Exception (the line, or its
//       latched rise), 08 "Ready rose while Request was on" (a command or
//       status byte taken), 02 "Ready rose with Request off" (ready end).
//       Write: 20 resets the ready-end request, 10 resets the 08 and 04
//       latches and requests; 02 written sets the ready-end latch and its
//       request, 04 the exception latch alone.  The last value written with
//       08 on puts the adapter in its wrap (diagnostic) mode, where 44 is a
//       plain six-bit register standing in for the drive's lines.
//   45  the host lines: 10 Reset, 08 Request, 04 Online; reads back 1E of
//       what was written, and in bit 01 the recycle latch.  In wrap mode
//       45 does not reach the drive and reads back whole.
//   46  the data byte: a command out; a status byte in, after the 49 strobe.
//   47  interrupt causes, loaded by a write: 02 buffer ready, 08 block
//       written, 01 read check, 10 parity / abort.
//   48  the attachment ID, 1F, after power-on and the attachment's reset;
//       otherwise a plain register that reads back what was written (the
//       supervisor's device probe writes FF and 00 and wants them back).
//   49  strobe: the bus to 46 (in wrap mode, data out to data in).
//   4A  strobe: the end of a block transfer (47 01 and 08 off), and the
//       wrap-mode sequencer to idle; read in wrap mode, the sequencer.
//   4B  transfer control: bits 8F read back, a write without 80 sets 10.
//   4C  strobe: resets the ready-end and exception latches.
//   41, 42  strobes: start a block write / read (in wrap mode, the
//       sequencer's write / read sequence).  43: the recycle latch.
//
// With the wrap connector at the adapter's cable connector (`set tape0 wrap on`, the machine's
// tape drive holds the flag) the drive is off the cable: 44 shows the host's
// own lines looped back and the 49 strobe returns data out (18.7, T-1/T-2).
//
// The device's request is any latched request or a 47 cause 02, 04 or 10.
// A block moves between the drive and storage by the attachment's cycle
// steal: IOL 8 00 with IOCL E 20 prepares the storage side (a write takes
// its 512 bytes from storage then) and the adapter answers 47 02; the 41 or
// 42 strobe then moves one block to or from the drive.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/Attachments/Qic02Drive.h"

namespace sim36::devices {
class TapeDrive;
}

namespace sim36::processors::microcode {

class Tape6157 final : public StorageDevice {
public:
    static constexpr int kDevice = 2;
    static constexpr uint8_t kAttachmentId = 0x1F;

    Tape6157(StorageDataPath& path, devices::TapeDrive* drive);

    uint8_t readRegister(uint8_t reg) override;
    void writeRegister(uint8_t reg, uint8_t value) override;
    bool requestLine() override;
    void attachmentLoad(uint8_t m, uint8_t value) override;
    void attachmentControl(uint8_t m, uint8_t value) override;
    void advance(uint64_t clockTime) override;
    // The drive's lines change with its events and by I/O only.
    uint64_t nextDue() const override { return drive_.nextDue(); }
    std::vector<std::string> describe() override;

    Qic02Drive& drive() { return drive_; }
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a) override;

private:
    bool wrapMode() const { return (wrap44_ & 0x08) != 0; }
    // The wrap connector in place of the drive's cable (`set tape0 wrap on`).
    bool plugged() const;
    uint8_t plugLines() const;
    void plugStrobe();
    void poll();
    uint8_t status();
    void sequencerEdge(bool rise);
    void wrapStrobe();
    void arm(bool write);
    void go();
    void adapterEvent(uint8_t code);
    void moveWrite();
    void moveRead();
    void note(const std::string& text);

    StorageDataPath& path_;
    Qic02Drive drive_;
    devices::TapeDrive* tape_;   // the machine's drive: its cartridge and the wrap connector
    std::array<uint8_t, 32> reg_{};
    bool written4B_ = false;
    uint8_t control_ = 0;    // 45 as written
    uint8_t data_ = 0;       // 46 as written / strobed in
    uint8_t causes_ = 0;     // 47
    uint8_t latch_ = 0;      // 44 latches: 08 taken, 04 exception, 02 ready end
    uint8_t requests_ = 0;   // their interrupt requests
    uint8_t wrap44_ = 0;     // the last 44 written, six bits
    uint8_t sequencer_ = 0;  // 4A in wrap mode
    uint8_t dataIn_ = 0;     // wrap-mode data in
    uint8_t recycle_ = 0;    // 45 bit 01
    bool readyWas_ = true;
    bool exceptionWas_ = true;
    int armed_ = -1;         // 0 read, 1 write
    std::vector<uint8_t> buffer_;
    std::array<uint8_t, 16> controlLoads_{};   // the attachment's IOCL values seen
};

}  // namespace sim36::processors::microcode
