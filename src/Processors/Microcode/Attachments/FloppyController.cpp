#include "Processors/Microcode/Attachments/FloppyController.h"

#include <algorithm>

#include <fmt/format.h>

namespace sim36::processors::microcode {

namespace {

// Command bytes, by the low five bits of the first byte; the high three are
// the multi-track, density and skip flags.
constexpr uint8_t kSpecify = 0x03;
constexpr uint8_t kSenseDriveStatus = 0x04;
constexpr uint8_t kWriteData = 0x05;
constexpr uint8_t kReadData = 0x06;
constexpr uint8_t kRecalibrate = 0x07;
constexpr uint8_t kSenseInterrupt = 0x08;
constexpr uint8_t kWriteDeleted = 0x09;
constexpr uint8_t kReadId = 0x0A;
constexpr uint8_t kReadDeleted = 0x0C;
constexpr uint8_t kFormatTrack = 0x0D;
constexpr uint8_t kSeek = 0x0F;
constexpr uint8_t kDensityFlag = 0x40;
constexpr uint8_t kMultitrackFlag = 0x80;
constexpr uint8_t kSkipFlag = 0x20;

// Bytes in each command, the first included; 0 for a command the chip does
// not have.
int commandLength(uint8_t op)
{
    switch (op) {
    case kSpecify: return 3;
    case kSenseDriveStatus: return 2;
    case kWriteData: return 9;
    case kReadData: return 9;
    case kRecalibrate: return 2;
    case kSenseInterrupt: return 1;
    case kWriteDeleted: return 9;
    case kReadId: return 2;
    case kReadDeleted: return 9;
    case kFormatTrack: return 6;
    case kSeek: return 3;
    case 0x11: case 0x19: case 0x1D: return 9;   // the scans
    default: return 0;
    }
}

// Status bits.
constexpr uint8_t kSt0Abnormal = 0x40;
constexpr uint8_t kSt0Invalid = 0x80;
constexpr uint8_t kSt0SeekEnd = 0x20;
constexpr uint8_t kSt0NotReady = 0x08;
constexpr uint8_t kSt0ReadyChange = 0xC0;
constexpr uint8_t kSt1MissingAddressMark = 0x01;
constexpr uint8_t kSt1NotWritable = 0x02;
constexpr uint8_t kSt1NoData = 0x04;
constexpr uint8_t kSt1DataError = 0x20;
constexpr uint8_t kSt1EndOfCylinder = 0x80;
constexpr uint8_t kSt2ControlMark = 0x40;
constexpr uint8_t kSt2DataError = 0x20;
constexpr uint8_t kSt3WriteProtected = 0x40;
constexpr uint8_t kSt3Ready = 0x20;
constexpr uint8_t kSt3TrackZero = 0x10;
constexpr uint8_t kSt3TwoSided = 0x08;

}  // namespace

void FloppyController::reset()
{
    command_.clear();
    result_.clear();
    executing_ = false;
    pending_.clear();
    // A reset clears the present cylinder, and with it the card's phase
    // count, but the head stays where it is (INFERRED: the customer setup
    // resets the chip and then wants the drive off track 0 and the stepper
    // phases of cylinder 0, then of 1, 2 and 3 by seeks, with no
    // recalibrate; the uPD765's reset keeps only the specify times).
    pcn_ = 0;
    // A reset raises the interrupt, and the first sense interrupt status
    // reports the ready change (DT-11).
    interrupt_ = true;
    senseStatus_.assign(1, kSt0ReadyChange);
}

uint8_t FloppyController::mainStatus()
{
    advance();
    if (executing_) return kBusy;
    if (!result_.empty()) return kRequestForMaster | kDataToProcessor | kBusy;
    return static_cast<uint8_t>(kRequestForMaster | (command_.empty() ? 0 : kBusy));
}

void FloppyController::write(uint8_t value)
{
    advance();
    if (executing_ || !result_.empty()) return;   // no request for this direction
    command_.push_back(value);
    const int need = commandLength(command_[0] & 0x1F);
    if (static_cast<int>(command_.size()) < std::max(need, 1)) return;
    std::vector<uint8_t> c;
    c.swap(command_);
    execute(c);
}

uint8_t FloppyController::read()
{
    advance();
    if (result_.empty()) return 0x00;
    const uint8_t b = result_.front();
    result_.pop_front();
    if (result_.empty()) interrupt_ = false;
    return b;
}

bool FloppyController::interrupt()
{
    advance();
    return interrupt_;
}

void FloppyController::advance()
{
    if (executing_ && bus_.clockTime() >= dueAt_) executeData();
}

void FloppyController::result(uint8_t st0, uint8_t st1, uint8_t st2, uint8_t c, uint8_t h, uint8_t r, uint8_t n)
{
    result_ = {st0, st1, st2, c, h, r, n};
    interrupt_ = true;
    senseStatus_.clear();
    bus_.resultReady({st0, st1, st2, c, h, r, n});
}

void FloppyController::interruptAfterPositioning(uint8_t st0)
{
    interrupt_ = true;
    senseStatus_.assign(1, st0);
}

void FloppyController::execute(const std::vector<uint8_t>& c)
{
    lastCommand_ = c;
    const uint8_t op = c[0] & 0x1F;
    switch (op) {
    case kSpecify: return;   // step rate, head load and unload times: no effect on time here
    case kSenseDriveStatus: {
        const bool head = (c[1] & 0x04) != 0;
        uint8_t st3 = static_cast<uint8_t>((c[1] & 0x07) | (head ? 0x04 : 0));
        if (medium_.present()) st3 |= kSt3Ready;
        if (head_ == 0) st3 |= kSt3TrackZero;
        if (medium_.twoSided()) st3 |= kSt3TwoSided;
        if (medium_.writeProtected()) st3 |= kSt3WriteProtected;
        result_ = {st3};
        return;
    }
    case kRecalibrate:
        // It steps out until the drive shows track 0.
        medium_.noteRequest();
        pcn_ = 0;
        head_ = 0;
        interruptAfterPositioning(static_cast<uint8_t>(kSt0SeekEnd | (c[1] & 0x03)));
        return;
    case kSeek:
        // The head moves by the steps from the present cylinder, wherever
        // that has left it.
        medium_.noteRequest();
        head_ = std::clamp(head_ + (static_cast<int>(c[2]) - static_cast<int>(pcn_)), 0, kLastCylinder);
        pcn_ = c[2];
        interruptAfterPositioning(static_cast<uint8_t>(kSt0SeekEnd | (c[1] & 0x07)));
        return;
    case kSenseInterrupt:
        if (interrupt_ && !senseStatus_.empty()) {
            const uint8_t st0 = senseStatus_.front();
            senseStatus_.pop_front();
            result_ = {st0, pcn_};
            if (senseStatus_.empty()) interrupt_ = false;
        } else {
            result_ = {kSt0Invalid};
        }
        return;
    default: break;
    }
    if (commandLength(op) == 0) {
        result_ = {kSt0Invalid};   // not a command of the chip's
        return;
    }
    medium_.noteRequest();
    executing_ = true;
    pending_ = c;
    dueAt_ = bus_.clockTime() + executionTime(c);
}

// READ and WRITE DATA (deleted or not) on a diskette that turns end once
// their first sector has passed the head.  The track turns once a
// revolution from time 0, sector k of n passing the head from k/n of a
// turn; the command waits for its sector to come round and then for the
// sector to pass (INFERRED: the diagnostic diskette's loader reads sectors
// one by one under a time-out shorter than a turn).  The ID and data fill
// 0.8 of a sector's slot and the rest is gap, so a command issued within
// about a millisecond of the last one's end still catches the next sector
// (ASSUMED: the loader reads R, R+1, ... back to back).  Everything else, and a
// sector the track does not have, takes the fixed revolution: the
// diagnostic wrap (no medium turns), READ ID and FORMAT (DT-14).
uint64_t FloppyController::executionTime(const std::vector<uint8_t>& c)
{
    const uint8_t op = c[0] & 0x1F;
    if ((op == kReadData || op == kReadDeleted || op == kWriteData || op == kWriteDeleted || op == kReadId) &&
        wrongDensity(c))
        return 2 * kRevolutionTenthNanos;
    if (op != kReadData && op != kReadDeleted && op != kWriteData && op != kWriteDeleted) return kRevolutionTenthNanos;
    if (bus_.diagnosticWrap() || !medium_.present()) return kRevolutionTenthNanos;
    int index = 0, count = 0;
    const DisketteMedium::SectorId id{c[2], c[3], c[4], c[5]};
    if (!medium_.position(head_, (c[1] >> 2) & 1, id, index, count) || count <= 0) return kRevolutionTenthNanos;
    const uint64_t sector = kRevolutionTenthNanos / static_cast<uint64_t>(count);
    const uint64_t phase = bus_.clockTime() % kRevolutionTenthNanos;
    const uint64_t start = static_cast<uint64_t>(index) * sector;
    const uint64_t wait = (start + kRevolutionTenthNanos - phase) % kRevolutionTenthNanos;
    // With the skip flag the sectors it passes over take their time too.
    uint64_t skippedSectors = 0;
    if ((c[0] & kSkipFlag) != 0 && (op == kReadData || op == kReadDeleted)) {
        DisketteMedium::SectorId at = id;
        std::vector<uint8_t> field;
        bool deleted = false;
        while (at.r < c[6] && medium_.read(head_, (c[1] >> 2) & 1, at, field, deleted) &&
               deleted != (op == kReadDeleted)) {
            ++skippedSectors;
            ++at.r;
        }
    }
    return wait + skippedSectors * sector + sectorPassing(sector);
}

// A track recorded in the other density holds no ID the chip can read:
// after two index holes it ends with missing address mark (the uPD765's
// rule, section 18.1); before this rule a read in either density
// succeeded.  Not in the card's wrap, whose tracks are the diagnostics'
// own.
bool FloppyController::wrongDensity(const std::vector<uint8_t>& c)
{
    if (bus_.diagnosticWrap() || !medium_.present()) return false;
    const bool mfm = (c[0] & kDensityFlag) != 0;
    const std::optional<bool> recorded = medium_.doubleDensity(head_, (c[1] >> 2) & 1);
    return recorded.has_value() && *recorded != mfm;
}

void FloppyController::executeData()
{
    executing_ = false;
    std::vector<uint8_t> c;
    c.swap(pending_);
    bus_.startTransfer();
    const uint8_t op = c[0] & 0x1F;
    const int head = (c[1] >> 2) & 1;
    const auto st0 = static_cast<uint8_t>(c[1] & 0x07);
    switch (op) {
    case kReadId: {
        DisketteMedium::SectorId id;
        if (!medium_.present() || wrongDensity(c) || !medium_.firstId(head_, head, id))
            result(st0 | kSt0Abnormal, kSt1MissingAddressMark, 0, pcn_, static_cast<uint8_t>(head), 1, 0);
        else
            result(st0, 0, 0, id.c, id.h, id.r, id.n);
        return;
    }
    case kFormatTrack: formatTrack(c); return;
    case kReadData:
    case kReadDeleted:
    case kWriteData:
    case kWriteDeleted: readWrite(c); return;
    default:
        // The scans: no S/36 code we know of issues one.
        result_ = {kSt0Invalid};
        return;
    }
}

// One 4-byte ID per sector from storage (TD240's 104 bytes for 26).  A
// shorter block is the first sector's ID last, the record numbers counting
// up from it (the ROS's 8 bytes for 26 sectors, DT-13, INFERRED).
void FloppyController::formatTrack(const std::vector<uint8_t>& c)
{
    const int head = (c[1] >> 2) & 1;
    const auto st0 = static_cast<uint8_t>(c[1] & 0x07);
    const uint8_t n = c[2];
    const int sectors = c[3];
    const uint8_t fill = c[5];
    // The whole transfer the counters set comes in, as the research model
    // takes it; the IDs are its first 4 x sectors bytes.
    std::vector<uint8_t> ids(bus_.transferLeft());
    ids.resize(bus_.fetch(ids.data(), ids.size()));
    std::vector<DisketteMedium::SectorId> track;
    if (static_cast<int>(ids.size()) >= 4 * sectors) {
        for (int i = 0; i < sectors; ++i)
            track.push_back({ids[4 * i], ids[4 * i + 1], ids[4 * i + 2], ids[4 * i + 3]});
    } else {
        DisketteMedium::SectorId first{pcn_, static_cast<uint8_t>(head), 1, n};
        if (ids.size() >= 4) {
            const std::size_t k = ids.size() - 4;
            first = {ids[k], ids[k + 1], ids[k + 2], ids[k + 3]};
        }
        for (int i = 0; i < sectors; ++i) {
            DisketteMedium::SectorId id = first;
            id.r = static_cast<uint8_t>(first.r + i);
            track.push_back(id);
        }
    }
    const DisketteMedium::SectorId last = track.empty() ? DisketteMedium::SectorId{} : track.back();
    switch (medium_.format(head_, head, track, fill, (c[0] & kDensityFlag) != 0)) {
    case DisketteMedium::WriteResult::Written: result(st0, 0, 0, last.c, last.h, last.r, last.n); return;
    case DisketteMedium::WriteResult::NotFound:
        result(st0 | kSt0Abnormal | kSt0NotReady, 0, 0, last.c, last.h, last.r, last.n);
        return;
    default:
        // A protected diskette, or an image the host would not write (ASSUMED).
        result(st0 | kSt0Abnormal, kSt1NotWritable, 0, last.c, last.h, last.r, last.n);
        return;
    }
}

// The sectors from R up to the end of the track (EOT), while the transfer
// lasts.  How the command ends (the uPD765's rules, as MAME's upd765 has
// them):
//   - terminal count (the transfer used up): normal end, and the result
//     names the next sector; after the track's last one (R = EOT) that is
//     the next cylinder's R1, or with the multitrack flag on side 0 side 1's
//     R1;
//   - R = EOT with transfer left: with the multitrack flag on side 0 the
//     read goes on at side 1's R1; otherwise an abnormal end with ST1 end of
//     cylinder (EN), the result naming the last sector.
// HIGH: the diagnostic diskette's supervisor re-reads sector EOT whenever
// the result comes back with R = EOT.
void FloppyController::readWrite(const std::vector<uint8_t>& c)
{
    const uint8_t op = c[0] & 0x1F;
    const bool multitrack = (c[0] & kMultitrackFlag) != 0;
    int head = (c[1] >> 2) & 1;
    auto st0 = static_cast<uint8_t>(c[1] & 0x07);
    DisketteMedium::SectorId id{c[2], c[3], c[4], c[5]};
    const uint8_t endOfTrack = c[6];
    const bool write = bus_.storageToController();
    if (!medium_.present()) {
        result(st0 | kSt0Abnormal | kSt0NotReady, 0, 0, id.c, id.h, id.r, id.n);
        return;
    }
    if (wrongDensity(c)) {
        result(st0 | kSt0Abnormal, kSt1MissingAddressMark, 0, id.c, id.h, id.r, id.n);
        return;
    }
    const bool skip = !write && (c[0] & kSkipFlag) != 0;
    uint8_t skipped = 0;   // ST2: control mark once a sector was skipped
    std::vector<uint8_t> field;
    // The records moved, for the drive's traffic count, however the
    // command ends.
    long long moved = 0;
    struct Note {
        FloppyControllerBus& bus;
        bool write;
        long long& n;
        ~Note() { bus.recordsMoved(write, n); }
    } note{bus_, write, moved};
    for (;;) {
        bool deleted = false;
        if (!medium_.read(head_, head, id, field, deleted)) {
            result(st0 | kSt0Abnormal, kSt1NoData, skipped, id.c, id.h, id.r, id.n);
            return;
        }
        const bool otherMark = (op == kReadData || op == kReadDeleted) && deleted != (op == kReadDeleted);
        const std::size_t left = bus_.transferLeft();
        if (left == 0) break;
        const std::size_t k = std::min(field.size(), left);
        if (write) {
            std::vector<uint8_t> data(k);
            data.resize(bus_.fetch(data.data(), k));
            const DisketteMedium::WriteResult w =
                medium_.write(head_, head, id, data.data(), data.size(), op == kWriteDeleted);
            if (w == DisketteMedium::WriteResult::Protected) {
                result(st0 | kSt0Abnormal, kSt1NotWritable, 0, id.c, id.h, id.r, id.n);
                return;
            }
            if (w != DisketteMedium::WriteResult::Written) {
                result(st0 | kSt0Abnormal, kSt1NoData, 0, id.c, id.h, id.r, id.n);
                return;
            }
            ++moved;
        } else if (skip && otherMark) {
            // The skip flag: the sector does not move and the read goes on
            // with the next one.
            skipped = kSt2ControlMark;
        } else {
            bus_.deliver(field.data(), k);
            ++moved;
            // The other data mark than the command reads: the sector moves,
            // ST2 has the control mark and the command ends there, R not
            // advanced, with ST0 a normal termination (DT-20).  The
            // diagnostic diskette's supervisor reads the label track's
            // deleted HDR1 slots with READ DATA and takes an abnormal ST0
            // without an error bit for an unknown error (INFERRED; the
            // uPD765 behaves so with skip off).  On a flat image every mark
            // is normal data.
            if (otherMark) {
                result(st0, 0, kSt2ControlMark, id.c, id.h, id.r, id.n);
                return;
            }
        }
        if (bus_.transferLeft() == 0) break;   // terminal count
        if (id.r >= endOfTrack) {
            if (multitrack && head == 0) {
                head = 1;
                id.h = static_cast<uint8_t>(id.h | 1);
                id.r = 1;
                st0 = static_cast<uint8_t>(st0 | 0x04);
                continue;
            }
            result(st0 | kSt0Abnormal, kSt1EndOfCylinder, skipped, id.c, id.h, id.r, id.n);
            return;
        }
        ++id.r;
    }
    // A density-flagged read in the card's diagnostic wrap ends with a data
    // CRC error after the data (DT-18, INFERRED: one diagnostic needs it).
    if (!write && (c[0] & kDensityFlag) != 0 && bus_.diagnosticWrap()) {
        const auto r = static_cast<uint8_t>(id.r < endOfTrack ? id.r + 1 : id.r);
        result(st0 | kSt0Abnormal, kSt1DataError, kSt2DataError, id.c, id.h, r, id.n);
        return;
    }
    if (id.r < endOfTrack)
        result(st0, 0, skipped, id.c, id.h, static_cast<uint8_t>(id.r + 1), id.n);
    else if (multitrack && head == 0)
        result(st0, 0, skipped, id.c, static_cast<uint8_t>(id.h | 1), 1, id.n);
    else
        result(st0, 0, skipped, static_cast<uint8_t>(id.c + 1), multitrack ? static_cast<uint8_t>(id.h & ~1) : id.h, 1,
               id.n);
}

std::string FloppyController::describe() const
{
    const char* phase = executing_ ? "execution" : !result_.empty() ? "result" : "command";
    return fmt::format("controller: {} phase, cylinder {} (head at {}), interrupt {}, {} result bytes", phase, pcn_, head_,
                       interrupt_ ? "up" : "down", result_.size());
}

}  // namespace sim36::processors::microcode
