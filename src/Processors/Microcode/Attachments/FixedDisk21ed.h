// The 5362's fixed disk: the 21ED disk adapter and its drive, a storage
// device of a data storage attachment.  On a 30 MB 5362 it is device 1 of the
// attachment at B0 (DK-F1); on a 60 MB or larger one disk A and disk B are
// devices 1 and 2 of the attachment at A0 (docs/hardware-csp.md section
// 18.6).  The drive is the one the System/23's 5247 uses: two disks, four
// heads, in its 30 MB or its 60 MB version (FixedDiskCapacity).
//
// Two halves, as on the hardware:
//
//   - the adapter (Disk21edAdapter): device 1's register window, registers
//     20-3B at select 20 + r.  It takes commands in 21, moves data by the
//     attachment's cycle steal, and passes drive operations between the
//     processor and the drive;
//   - the drive (FixedDiskDrive): a motor, an arm, a disk that turns, four
//     status registers and four command registers reached over the drive
//     interface (an 8-bit bus with two register select lines and odd
//     parity), and the sectors.
//
// The adapter's registers:
//   20  status: 04 busy, 10 command rejected, 08 a byte reached the drive
//       with bad parity, 02 the drive's start latch is off (after a reset,
//       until a start; see FixedDiskDrive).  A write clears 10 and 08 and
//       drops the device's request.
//   21  command, written last.  Every command but 03 ends with the
//       device's request.
//         10 read, 20 write: the sectors at 22, 23, 25 for the
//            attachment's length, by cycle steal; the arm stays on the last
//            one.  With 22's flag 80 the arm seeks first; without it the arm
//            must already be on the cylinder.  Off it, or beyond the last
//            cylinder: rejected, 26 = 40.  A write with 25's bit 80 leaves
//            a check field that does not match; reading such a sector
//            without the bit is a data check (rejected, 26 = 80).
//         11 verify: as a read, moving no data; 24 counts the sectors as a
//            negative number.
//         12 read at the arm's cylinder and head.
//         13 the IDs passing under the drive's head (00, sector, head << 2 |
//            cylinder >> 8, cylinder low), for the attachment's length.
//         14 the last command's data check again, or nothing.
//         02 a drive operation (22 says which).
//         01 with 22's flag, a seek to 22 and 23; otherwise nothing.
//         03 nothing, and no request.
//       Anything else is rejected (20 |= 10): 26 = 02 when it names read
//       and write at once, else 27 = 80.
//   22  the address's first byte (80 | head << 2 | cylinder >> 8), or the
//       drive operation: 00-03 read drive status register 0-3 into 28,
//       04-07 write 23 to drive command register 0-3; with 08 more the
//       bus's parity bit is forced on, so a byte with an odd number of
//       ones arrives with bad parity: the drive ignores it, 20 |= 08 and
//       27 = 40.  Bit 80 is kept but reads 0.
//   23  the cylinder's low byte, or the byte for the drive.
//   24  the negative sector count of a verify.
//   25  the sector; bit 80 as above, kept but read as 0.
//   26, 27  the command's status: 26 80 data check, 40 bad address, 02
//       read and write at once; 27 80 invalid command, 40 bad parity.
//   28  the bus latch: a read of 21-27 or 29-2F loads it with that
//       register; a drive status read loads it, and while it is read again
//       it follows the drive's live status lines.
//   30-3B  diagnostic lines: 31 <- 02 sends 33 round the adapter's wrap,
//       3B = ~33, 3A = 74 | odd parity of 33 (inverted with 32 = 06), and
//       raises no request; 31 <- 01 sends 32 out on the tag lines, 3B =
//       ~32, 3A = 14 | odd parity of 32; its request comes up at the next
//       write of 28.
//   Every other register reads back what was written.
// An IOL 7 with bit 01 resets adapter and drive: 21 = 02, 22 = 06, 23 =
// 80, the diagnostic lines and 28 cleared.
//
// Each rule's evidence and grade is in docs/hardware-csp.md section 18.5.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "Processors/Microcode/Attachments/DataStorageAttachment.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::storage { class DiskBackend; }

namespace sim36::processors::microcode {

// The drive.  Time is guest time in tenths of a nanosecond.
//
// Status registers (read with the drive operation 00-03); the low two bits
// of the last control byte choose what registers 1 and 3 show (the
// diagnostic selection, 18.5):
//   0  10 ready (the motor up to speed and no seek), 80 the fault latch,
//      04 seek error (a cylinder the arm does not reach), 08 on but for
//      the sector mark, 20 on cylinder (no seek), 40 index
//      (the turn's first sector slot).
//   1  C9; selection 2 shows the sector mark in 80 and the bit clock in
//      10, selection 3 the bit clock counter in 1F.
//   2  20 the 30 MB drive (off for the 60 MB one), 40 seek complete, 80 on track (also while a
//      seek settles), 04 the arm at rest on cylinder 0, 08 the sector mark
//      (not while seeking), 10 index, 02 always on.
//   3  the sector counter's Gray-coded bits in 03; selection 2 the byte
//      counter in 3C, otherwise 30.
// Command registers (write with 04-07):
//   0  80 | head << 2 | the cylinder's high bits, the head selected at
//      once: a write of register 1 (the cylinder's low byte) then seeks
//      there; a cylinder the arm does not reach leaves it where it is and
//      sets the seek error.  40
//      recalibrates (the arm to cylinder 0) at once and clears the seek
//      error.
//   2  control: 80 resets the fault latch and sets the start latch off and
//      recalibrates, 40 sets the fault latch, 20 starts the motor (not
//      ready while it comes up to speed; the start latch on), 10 sets the
//      start latch off; 03 the diagnostic selection.
//   3  the wrap: status register 2 shows its byte once.
// The drive's capacity.  The 0676 came in two densities: the 30 MB drive and
// the 60 MB one, which has twice the tracks per surface on the same disks and
// arm stroke (docs/hardware-csp.md section 18.6).  Everything but the
// cylinders, the drive-type line in status register 2 and the type cylinder's
// text is the same.
struct FixedDiskCapacity {
    int megabytes;          // 30 or 60: the type cylinder's text
    // Data cylinders 0 to typeCylinder - 1; the type cylinder (the spare,
    // which also names the drive's capacity), then the customer engineer's
    // cylinder (DK-F2, DK-E7).
    int typeCylinder;
    // The arm reaches cylinders 0 to cylinders - 1 (ASSUMED: on the 30 MB
    // drive the drive test seeks to 445 and expects a seek to 450 to leave
    // the arm where it was; the 60 MB drive's doubles it).
    int cylinders;
    // Status register 2's bit 20, on for the 30 MB drive; off selects the
    // 60 MB path in the ROS (DK-E7).
    uint8_t typeLine;
    // Cylinders per track pitch of the 30 MB drive: a seek's time goes by the
    // distance the arm travels, the same for both (ASSUMED).
    int pitch;

    int ceCylinder() const { return typeCylinder + 1; }
    static const FixedDiskCapacity kThirtyMegabytes;
    static const FixedDiskCapacity kSixtyMegabytes;
};

// What a drive keeps outside its disk volume, for as long as the machine
// lives: the sectors the volume does not take (a read-only volume, the
// type and customer engineer's cylinders, a drive with no volume) and the
// sectors written with a check field that does not match.  The machine owns
// one per drive, so the drive's writes survive an IPL, which builds the
// attachments again; quitting loses them, as the native disk's overlay
// (docs/hardware-csp.md section 18.6).
struct FixedDiskStore {
    std::map<long long, std::vector<uint8_t>> sectors;
    std::set<long long> badCheck;
    std::set<long long> written;   // every sector written, wherever it went
};

class FixedDiskDrive {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    static constexpr int kSectorBytes = 256;
    static constexpr int kSectorsPerTrack = 68;
    static constexpr int kHeads = 4;
    // One turn at 3600 rpm with 70 sector slots a track, 68 used (the
    // 5247 manual's format; the speed ASSUMED).
    static constexpr uint64_t kTurn = 166'666'667ULL;
    static constexpr int kSectorSlots = 70;
    // The motor's time to come up to speed after a start (ASSUMED).
    static constexpr uint64_t kSpinUp = 1'000'000'000ULL;       // 100 ms
    // A seek over d cylinders moves the arm for kSeekStart + kSeekPerRoot x
    // sqrt(d), then settles on the track for kSettle; a recalibration takes
    // kRecalibrate more (ASSUMED values inside the drive test's limits,
    // 18.5).
    static constexpr uint64_t kSeekStart = 1'500'000ULL;        // 150 us
    static constexpr uint64_t kSeekPerRoot = 800'000ULL;        // 80 us
    static constexpr uint64_t kSettle = 800'000ULL;             // 80 us
    static constexpr uint64_t kRecalibrate = 10'000'000ULL;     // 1 ms

    // `source`: the disk volume, its sectors from `firstSector` on, or null
    // for a blank drive.  Writes below the type cylinder go to the volume as
    // its attach mode allows (written to the file, or to the overlay); what
    // the volume refuses goes to `store`.  Without a store the drive keeps
    // its own, for one power-on.
    explicit FixedDiskDrive(storage::DiskBackend* source = nullptr,
                            const FixedDiskCapacity& capacity = FixedDiskCapacity::kThirtyMegabytes,
                            long long firstSector = 0, FixedDiskStore* store = nullptr);

    void reset(uint64_t now);
    uint8_t status(int rs, uint64_t now);
    void command(int rs, uint8_t value, uint64_t now);
    bool ready(uint64_t now) const { return now >= upToSpeedAt_ && !seeking(now); }
    bool startLatch() const { return started_; }
    bool wrapPending() const { return wrap_ >= 0; }
    int cylinder() const { return cylinder_; }
    int head() const { return head_; }
    const FixedDiskCapacity& capacity() const { return capacity_; }
    // The arm on a cylinder and head at once, as a data command leaves it.
    void place(int cylinder, int head)
    {
        cylinder_ = cylinder;
        head_ = head;
    }
    // The sector whose ID passes under the heads next.
    int nextSector(uint64_t now) const { return static_cast<int>((slot(now) + 1) % kSectorSlots) % kSectorsPerTrack; }

    // Sectors by linear number, (cylinder x 4 + head) x 68 + sector.
    void readSector(long long linear, uint8_t* data) const;
    void writeSector(long long linear, const uint8_t* data);
    static long long linear(int cylinder, int head, int sector)
    {
        return (static_cast<long long>(cylinder) * kHeads + head) * kSectorsPerTrack + sector;
    }

    std::string describe(uint64_t now) const;
    FixedDiskStore& store() { return *store_; }

private:
    uint64_t slot(uint64_t now) const { return now * kSectorSlots / kTurn; }
    // Fractions of a sector slot: the sector mark is the slot's first 9 %
    // (ASSUMED; the drive test wants the line in status register 0 off
    // 7-11 % of the time); the byte counter counts 16 steps a slot, the bit
    // clock counter 32.
    uint64_t sub(uint64_t now, int steps) const { return now * kSectorSlots * steps / kTurn; }
    uint8_t gray(uint64_t now) const;
    bool sectorMark(uint64_t now) const { return sub(now, 100) % 100 < 9; }
    bool index(uint64_t now) const { return slot(now) % kSectorSlots == 0; }
    bool seeking(uint64_t now) const { return now < seekDoneAt_; }
    bool settling(uint64_t now) const { return now < seekDoneAt_ && now + kSettle >= seekDoneAt_; }
    void seek(int cylinder, uint64_t now, uint64_t extra);

    storage::DiskBackend* source_;
    FixedDiskCapacity capacity_;
    long long firstSector_;
    FixedDiskStore ownStore_;
    FixedDiskStore* store_;
    uint64_t upToSpeedAt_ = 0;
    uint64_t seekDoneAt_ = 0;
    int cylinder_ = 0;
    int head_ = 0;
    uint8_t seekAddress_ = 0;   // command register 0
    bool started_ = false;
    bool fault_ = false;
    bool seekError_ = false;
    uint8_t control_ = 0;
    int wrap_ = -1;
};

class Disk21edAdapter final : public StorageDevice {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a) override;
    Disk21edAdapter(StorageDataPath& path, storage::DiskBackend* source = nullptr,
                    const FixedDiskCapacity& capacity = FixedDiskCapacity::kThirtyMegabytes,
                    long long firstSector = 0, FixedDiskStore* store = nullptr);

    uint8_t readRegister(uint8_t reg) override;
    void writeRegister(uint8_t reg, uint8_t value) override;
    bool requestLine() override { return request_; }
    // Only a register access changes the request.
    uint64_t nextDue() const override { return CspAttachment::kNever; }
    void attachmentLoad(uint8_t m, uint8_t value) override;
    std::vector<std::string> describe() override;

    FixedDiskDrive& drive() { return drive_; }

private:
    void reset();
    void command(uint8_t c);
    void driveOperation();
    void scan(long long first, std::size_t n);
    void transfer(bool write, bool here = false);
    void diagnosticWrap();
    void diagnosticTag();
    void readId();
    void verify();
    bool addressValid(int cylinder) const;
    bool eccChecked(long long first, int count);
    static bool oddOnes(uint8_t v);

    StorageDataPath& path_;
    FixedDiskDrive drive_;
    std::array<uint8_t, 32> reg_{};
    uint8_t status_ = 0;     // 20's own bits
    uint8_t latch_ = 0;      // 28
    int liveStatus_ = -1;    // the drive register 28 follows, or -1
    bool request_ = false;
    bool tagRequest_ = false;        // the tag lines' request, up at the next write of 28
    bool dataCheck_ = false;         // the last command ended in a data check
};

}  // namespace sim36::processors::microcode
