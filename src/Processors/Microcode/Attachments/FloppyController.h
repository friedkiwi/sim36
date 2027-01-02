// The diskette controller chip behind the DLC 6 card: a uPD765-style
// controller with one drive (DT-05, DT-13).  It has the chip's three
// phases.  In the command phase the CSP writes the command bytes, one per
// request for master.  In the execution phase the chip is busy and moves the
// data through the card.  In the result phase the CSP reads the status
// bytes ST0, ST1, ST2 and the ID.
//
// The commands the S/36 code issues: specify, recalibrate, seek, sense
// interrupt status, sense drive status, read data, read deleted data, write
// data, read ID, format track (DT-13).  Seek and recalibrate end at once with
// the interrupt that sense interrupt status answers.  The data commands end
// one revolution (166.7 ms at 360 rpm) after the last command byte, and then
// they move all their data at once (DT-14, ASSUMED time); on a diskette that
// turns, READ and WRITE DATA end instead once their first sector has passed
// the head (executionTime, INFERRED).  A multi-sector command ends on
// terminal count or at the end of the track, as the uPD765 does (readWrite).  A reset raises
// the interrupt with ST0 C0 for the first sense interrupt status.  The
// direction of a data command is the card's (C6 80), not the opcode's
// (DT-13, INFERRED).
//
// Rule ids DT-nn are the research notes' diskette rules.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "Processors/Microcode/Attachments/DisketteMedium.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

// What the chip reaches through the card: time and the data path.
class FloppyControllerBus {
public:
    virtual ~FloppyControllerBus() = default;
    virtual uint64_t clockTime() const = 0;
    // A data command's execution begins: the card sets up the transfer.
    virtual void startTransfer() = 0;
    // Bytes the transfer can still move.
    virtual std::size_t transferLeft() const = 0;
    // Controller -> storage, or storage -> controller; each returns the
    // bytes moved.
    virtual std::size_t deliver(const uint8_t* data, std::size_t length) = 0;
    virtual std::size_t fetch(uint8_t* data, std::size_t length) = 0;
    // The card's direction: storage -> controller (a write).
    virtual bool storageToController() const = 0;
    // The card's diagnostic wrap (CA 80): no medium turns, the data loops.
    virtual bool diagnosticWrap() const = 0;
    // A command's seven result bytes are ready (ST0 ST1 ST2 C H R N), for
    // the event log.
    virtual void resultReady(const std::vector<uint8_t>& result) { (void)result; }
    // A read or write command ended having moved `records` sectors.
    virtual void recordsMoved(bool write, long long records) { (void)write; (void)records; }
};

class FloppyController {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    // Main status register bits.
    static constexpr uint8_t kRequestForMaster = 0x80;
    static constexpr uint8_t kDataToProcessor = 0x40;
    static constexpr uint8_t kBusy = 0x10;
    // One revolution in tenths of a nanosecond (DT-14).
    static constexpr uint64_t kRevolutionTenthNanos = 1'666'667'000ULL;
    // How long a sector takes to pass the head: 0.8 of its slot of the
    // turn, the rest being gap (ASSUMED).
    static constexpr uint64_t sectorPassing(uint64_t slot) { return slot * 4 / 5; }

    FloppyController(FloppyControllerBus& bus, DisketteMedium& medium) : bus_(bus), medium_(medium) {}

    // The chip's reset line: no command, no result, the present cylinder
    // 0, and the interrupt with the ready-change status (DT-11 C5 04).
    void reset();
    uint8_t mainStatus();
    // A byte to the chip in the command phase; ignored in any other phase.
    void write(uint8_t value);
    // A result byte; 00 when there is none.  The last one drops the
    // interrupt of a data command.
    uint8_t read();
    bool interrupt();
    // Run a data command whose revolution is over.
    void advance();
    // When that is, or never.
    uint64_t nextDue() const { return executing_ ? dueAt_ : ~uint64_t{0}; }

    // The present cylinder number, the chip's count of the head's steps
    // since a recalibrate or a reset (the card's stepper phases follow it,
    // DT-11 C9).
    uint8_t cylinder() const { return pcn_; }
    // Where the head is: the cylinder the drive reads and writes, and track
    // 0 in ST3.  It equals the present cylinder until a reset clears that.
    int headCylinder() const { return head_; }
    static constexpr int kLastCylinder = 76;
    // One line for `show devices`.
    std::string describe() const;
    // The last command completed, for the event log.
    const std::vector<uint8_t>& lastCommand() const { return lastCommand_; }

private:
    void execute(const std::vector<uint8_t>& c);
    // How long a data command's execution takes from its last byte.
    uint64_t executionTime(const std::vector<uint8_t>& c);
    void executeData();
    void readWrite(const std::vector<uint8_t>& c);
    // The command's density flag names the other recording than the track
    // under the head has, so the chip finds no ID there.
    bool wrongDensity(const std::vector<uint8_t>& c);
    void formatTrack(const std::vector<uint8_t>& c);
    void result(uint8_t st0, uint8_t st1, uint8_t st2, uint8_t c, uint8_t h, uint8_t r, uint8_t n);
    void interruptAfterPositioning(uint8_t st0);

    FloppyControllerBus& bus_;
    DisketteMedium& medium_;
    std::vector<uint8_t> command_;
    std::deque<uint8_t> result_;
    std::vector<uint8_t> lastCommand_;
    // A data command in execution and when its revolution is over.
    bool executing_ = false;
    std::vector<uint8_t> pending_;
    uint64_t dueAt_ = 0;
    // Power-on: no interrupt until the card resets the chip.
    bool interrupt_ = false;
    // A data command's interrupt drops with its last result byte; a
    // positioning one waits for sense interrupt status.
    bool interruptEndsWithResult_ = false;
    std::deque<uint8_t> senseStatus_;
    uint8_t pcn_ = 0;
    int head_ = 0;
};

}  // namespace sim36::processors::microcode
