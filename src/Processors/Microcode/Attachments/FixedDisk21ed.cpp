#include "Processors/Microcode/Attachments/FixedDisk21ed.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <fmt/format.h>

#include "Storage/DiskBackend.h"

namespace sim36::processors::microcode {

namespace {

// Adapter registers (select 20 + r).
constexpr uint8_t kRegStatus = 0x00;
constexpr uint8_t kRegCommand = 0x01;
constexpr uint8_t kRegOperation = 0x02;   // 22
constexpr uint8_t kRegByte = 0x03;        // 23
constexpr uint8_t kRegCount = 0x04;       // 24
constexpr uint8_t kRegSector = 0x05;      // 25
constexpr uint8_t kRegResult = 0x06;      // 26
constexpr uint8_t kRegError = 0x07;       // 27
constexpr uint8_t kRegLatch = 0x08;       // 28
constexpr uint8_t kRegWrapControl = 0x11; // 31
constexpr uint8_t kRegWrapMode = 0x12;    // 32
constexpr uint8_t kRegWrapData = 0x13;    // 33
constexpr uint8_t kRegWrapParity = 0x1A;  // 3A
constexpr uint8_t kRegWrapResult = 0x1B;  // 3B

constexpr uint8_t kStatusNotStarted = 0x02;
constexpr uint8_t kStatusRejected = 0x10;
constexpr uint8_t kStatusBadParity = 0x08;

constexpr uint8_t kErrorInvalidCommand = 0x80;
constexpr uint8_t kResultConflictingOperations = 0x02;
constexpr uint8_t kResultIdsOverrun = 0x08;
constexpr uint8_t kResultBadAddress = 0x40;
constexpr uint8_t kResultDataCheck = 0x80;
constexpr uint8_t kSectorRaw = 0x80;   // 25
constexpr uint8_t kCommandReadWrite = 0x30;
constexpr uint8_t kAddressFlag = 0x80;   // 22
constexpr std::size_t kIdBytes = 0x100;  // 13: a transfer this long does not end clean
constexpr uint8_t kCommandBits = 0x3F;
constexpr uint8_t kErrorBadParity = 0x40;

// Drive operations in 22.
constexpr uint8_t kOperationWrite = 0x04;
constexpr uint8_t kOperationBadParity = 0x08;

}  // namespace

// ---- the drive -------------------------------------------------------------

// The 30 MB drive: data cylinders 0-442, the type cylinder 443, the customer
// engineer's 444, the arm reaching 445.  The 60 MB drive has twice the tracks
// per surface: data cylinders 0-885, the type cylinder 886 and the customer
// engineer's 887 (DK-E7), the arm reaching twice as many cylinders.
const FixedDiskCapacity FixedDiskCapacity::kThirtyMegabytes{30, 443, 446, 0x20, 1};
const FixedDiskCapacity FixedDiskCapacity::kSixtyMegabytes{60, 886, 892, 0x00, 2};

FixedDiskDrive::FixedDiskDrive(storage::DiskBackend* source, const FixedDiskCapacity& capacity,
                               long long firstSector, FixedDiskStore* store)
    : source_(source), capacity_(capacity), firstSector_(firstSector), store_(store != nullptr ? store : &ownStore_)
{
}

void FixedDiskDrive::reset(uint64_t now)
{
    (void)now;
    started_ = false;
    fault_ = false;
    seekError_ = false;
    control_ = 0;
    wrap_ = -1;
}

// The sector counter's two low bits in Gray code, in the order the drive
// test expects them to follow one another: 0, 2, 3, 1.
uint8_t FixedDiskDrive::gray(uint64_t now) const
{
    static constexpr uint8_t kOrder[4] = {0, 2, 3, 1};
    return kOrder[slot(now) & 3];
}

uint8_t FixedDiskDrive::status(int rs, uint64_t now)
{
    const int selection = control_ & 0x03;
    switch (rs & 3) {
    case 0: {
        uint8_t v = static_cast<uint8_t>((ready(now) ? 0x10 : 0) | (fault_ ? 0x80 : 0) | (seekError_ ? 0x04 : 0));
        if (!sectorMark(now)) v |= 0x08;
        if (!seeking(now)) v |= 0x20;
        if (index(now)) v |= 0x40;
        return v;
    }
    case 1:
        if (selection == 2)
            return static_cast<uint8_t>(0x49 | (sectorMark(now) ? 0x80 : 0) | ((sub(now, 32) & 1) != 0 ? 0x10 : 0));
        if (selection == 3) return static_cast<uint8_t>(0xC0 | (sub(now, 32) & 0x1F));
        return 0xC9;
    case 2: {
        if (wrap_ >= 0) {
            const uint8_t v = static_cast<uint8_t>(wrap_);
            wrap_ = -1;
            return v;
        }
        uint8_t v = capacity_.typeLine;
        if (!seeking(now)) {
            v |= 0x40 | 0x80;
            if (cylinder_ == 0) v |= 0x04;
            if (sectorMark(now)) v |= 0x08;
        } else if (settling(now)) {
            v |= 0x80;
        }
        if (index(now)) v |= 0x10;
        return static_cast<uint8_t>(v | 0x02);
    }
    default:
        if (selection == 2) return static_cast<uint8_t>(((sub(now, 16) & 0x0F) << 2) | gray(now));
        return static_cast<uint8_t>(0x30 | gray(now));
    }
}

void FixedDiskDrive::command(int rs, uint8_t value, uint64_t now)
{
    switch (rs & 3) {
    case 0:
        seekAddress_ = value;
        head_ = (value >> 2) & 0x03;   // the head is selected at once
        if ((value & 0x40) != 0) seek(0, now, kRecalibrate);
        break;
    case 1:
        seek(((seekAddress_ & 0x03) << 8) | value, now, 0);
        break;
    case 2:
        control_ = value;
        if ((value & 0x80) != 0) {
            fault_ = false;
            started_ = false;
            seek(0, now, kRecalibrate);
        }
        if ((value & 0x40) != 0) fault_ = true;
        if ((value & 0x20) != 0) {
            started_ = true;
            upToSpeedAt_ = now + kSpinUp;
        }
        if ((value & 0x10) != 0) started_ = false;
        break;
    case 3: wrap_ = value; break;
    default: break;
    }
}

void FixedDiskDrive::seek(int cylinder, uint64_t now, uint64_t extra)
{
    if (cylinder >= capacity_.cylinders) {
        seekError_ = true;
        return;
    }
    if (extra != 0) seekError_ = false;   // a recalibration
    const double distance = static_cast<double>(std::abs(cylinder - cylinder_)) / capacity_.pitch;
    seekDoneAt_ = now + extra + kSeekStart + kSettle + static_cast<uint64_t>(kSeekPerRoot * std::sqrt(distance));
    cylinder_ = cylinder;
}

void FixedDiskDrive::readSector(long long linear, uint8_t* data) const
{
    const auto w = store_->sectors.find(linear);
    if (w != store_->sectors.end()) {
        std::memcpy(data, w->second.data(), kSectorBytes);
        return;
    }
    if (linear / (kSectorsPerTrack * kHeads) == capacity_.typeCylinder) {
        // The spare cylinder names the drive's capacity in its first two
        // bytes, EBCDIC "30" or "60", then blanks (DK-F2, DK-E7; the rest
        // ASSUMED).
        std::memset(data, 0x40, kSectorBytes);
        data[0] = static_cast<uint8_t>(0xF0 + capacity_.megabytes / 10);
        data[1] = static_cast<uint8_t>(0xF0 + capacity_.megabytes % 10);
        return;
    }
    const long long at = firstSector_ + linear;
    if (source_ != nullptr && at < source_->sectorCount() && source_->readSector(at, data)) return;
    std::memset(data, 0, kSectorBytes);
}

void FixedDiskDrive::writeSector(long long linear, const uint8_t* data)
{
    store_->written.insert(linear);
    // Below the type cylinder the sector is the volume's, when the volume
    // takes the write (a writable file, or an overlay); the type and customer
    // engineer's cylinders, and what a read-only volume refuses, stay in the
    // store.
    const long long at = firstSector_ + linear;
    const bool dataArea = linear < static_cast<long long>(capacity_.typeCylinder) * kHeads * kSectorsPerTrack;
    if (dataArea && source_ != nullptr && at < source_->sectorCount() && source_->writeSector(at, data)) {
        store_->sectors.erase(linear);
        return;
    }
    store_->sectors[linear].assign(data, data + kSectorBytes);
}

std::string FixedDiskDrive::describe(uint64_t now) const
{
    return fmt::format("drive ({} MB): {}, start latch {}, cylinder {}{}, control {:02X}{}, {} sectors written",
                       capacity_.megabytes, ready(now) ? "ready" : "coming up to speed", started_ ? "on" : "off", cylinder_,
                       seeking(now) ? " (seeking)" : "", control_, fault_ ? ", fault" : "", store_->written.size());
}

// ---- the adapter -----------------------------------------------------------

Disk21edAdapter::Disk21edAdapter(StorageDataPath& path, storage::DiskBackend* source,
                                 const FixedDiskCapacity& capacity, long long firstSector, FixedDiskStore* store)
    : path_(path), drive_(source, capacity, firstSector, store)
{
    reset();
}

void Disk21edAdapter::reset()
{
    for (int r = 0x10; r < 0x20; ++r) reg_[r] = 0;
    reg_[kRegCommand] = 0x02;
    reg_[kRegOperation] = 0x06;
    reg_[kRegByte] = 0x80;
    status_ = 0;
    latch_ = 0;
    liveStatus_ = -1;
    request_ = false;
    tagRequest_ = false;
    drive_.reset(path_.clockTime());
}

void Disk21edAdapter::attachmentLoad(uint8_t m, uint8_t value)
{
    if (m == 0x7 && (value & 0x01) != 0) reset();
}

uint8_t Disk21edAdapter::readRegister(uint8_t reg)
{
    reg &= 0x1F;
    const uint64_t now = path_.clockTime();
    if (reg == kRegStatus) {
        return static_cast<uint8_t>(status_ | (drive_.startLatch() ? 0 : kStatusNotStarted));
    }
    if (reg == kRegLatch) {
        if (liveStatus_ >= 0) latch_ = drive_.status(liveStatus_, now);
        return latch_;
    }
    if (reg < 0x10) {
        liveStatus_ = -1;
        // 22 keeps its bit 80 (the address flag) but does not show it.
        latch_ = reg == kRegOperation || reg == kRegSector ? static_cast<uint8_t>(reg_[reg] & 0x7F) : reg_[reg];
        return latch_;
    }
    if (reg == kRegWrapParity && reg_[reg] == 0) return 0x0A;   // after a reset (DK-E4)
    return reg_[reg];
}

void Disk21edAdapter::writeRegister(uint8_t reg, uint8_t value)
{
    reg &= 0x1F;
    switch (reg) {
    case kRegStatus:
        status_ &= static_cast<uint8_t>(~(kStatusRejected | kStatusBadParity));
        request_ = false;
        return;
    case kRegLatch:
        latch_ = value;
        liveStatus_ = -1;
        if (tagRequest_) {
            request_ = true;
            tagRequest_ = false;
        }
        return;
    case kRegSector: reg_[reg] = value; return;
    case kRegCommand:
        reg_[reg] = value;
        command(value);
        return;
    case kRegWrapControl:
        reg_[reg] = value;
        if ((value & 0x02) != 0) diagnosticWrap();
        if ((value & 0x01) != 0) diagnosticTag();
        return;
    default: reg_[reg] = value; return;
    }
}

void Disk21edAdapter::command(uint8_t c)
{
    if (path_.eventsOn())
        path_.event(fmt::format("21ED: command {:02X}, 22-25 {:02X} {:02X} {:02X} {:02X}", c, reg_[2], reg_[3], reg_[4],
                                reg_[5]));
    reg_[kRegResult] = 0;
    reg_[kRegError] = 0;
    const bool lastDataCheck = dataCheck_;
    dataCheck_ = false;
    if (c == 0x14) dataCheck_ = lastDataCheck;
    switch (c) {
    case 0x10: transfer(false); break;
    case 0x12: transfer(false, true); break;
    case 0x11: verify(); break;
    case 0x13: readId(); break;
    case 0x14:
        // The last command again, as far as its outcome: after a data check
        // the same reject, otherwise nothing (INFERRED: one drive test
        // expects a clean end, another the data check again).
        if (dataCheck_) {
            status_ |= kStatusRejected;
            reg_[kRegResult] = kResultDataCheck;
        }
        break;
    case 0x20: transfer(true); break;
    case 0x02: driveOperation(); break;
    case 0x01:
        // With the address flag, a seek to the address in 22 and 23 (head
        // and cylinder); otherwise nothing.
        if ((reg_[kRegOperation] & kAddressFlag) != 0) {
            drive_.command(0, reg_[kRegOperation] & 0x0F, path_.clockTime());
            drive_.command(1, reg_[kRegByte], path_.clockTime());
        }
        break;
    case 0x03: return;   // no request (DK-E5)
    default:
        // Bits outside the operation bits 33 (or none at all): an invalid
        // command, 27 80; operation bits in a combination that names no
        // command (several at once): 26 02.
        status_ |= kStatusRejected;
        if ((c & kCommandReadWrite) == kCommandReadWrite && (c & ~kCommandBits) == 0)
            reg_[kRegResult] = kResultConflictingOperations;
        else
            reg_[kRegError] = kErrorInvalidCommand;
        break;
    }
    request_ = true;
}

void Disk21edAdapter::driveOperation()
{
    const uint64_t now = path_.clockTime();
    const uint8_t op = reg_[kRegOperation];
    const int rs = op & 0x03;
    if ((op & kOperationBadParity) != 0 && ((op & kOperationWrite) == 0 || oddOnes(reg_[kRegByte]))) {
        // The parity bit forced on: a byte with an odd number of ones goes
        // with bad parity, which the drive ignores and the adapter reports.
        // A status request with it does nothing (ASSUMED).
        if ((op & kOperationWrite) != 0) {
            status_ |= kStatusBadParity;
            reg_[kRegError] = kErrorBadParity;
        }
        liveStatus_ = -1;
    } else if ((op & kOperationWrite) != 0) {
        drive_.command(rs, reg_[kRegByte], now);
        liveStatus_ = -1;
    } else {
        const bool wrapped = rs == 2 && drive_.wrapPending();
        latch_ = drive_.status(rs, now);
        // The wrap's byte stays in the latch; otherwise the latch follows
        // the drive's lines.
        liveStatus_ = wrapped ? -1 : rs;
    }
    if (path_.eventsOn())
        path_.event(fmt::format("21ED: drive {} {} {:02X}{}", (op & kOperationWrite) != 0 ? "command" : "status", rs,
                                (op & kOperationWrite) != 0 ? reg_[kRegByte] : latch_,
                                (op & kOperationBadParity) != 0 ? " (bad parity)" : ""));
}

// A data command's address: with 22's flag 80 the arm seeks to it first;
// without the flag the arm must already be on that cylinder.  A cylinder the
// arm cannot reach, or one it is not on, rejects the command with 26 40
// (INFERRED: the drive tests read a cylinder the arm is not on without the
// flag and expect a reject, and write without it after a verify with it).
bool Disk21edAdapter::addressValid(int cylinder) const
{
    if (cylinder >= drive_.capacity().cylinders) return false;
    return (reg_[kRegOperation] & kAddressFlag) != 0 || cylinder == drive_.cylinder();
}

// Sectors written with 25's bit 80 carry a check field that does not match
// their data (ASSUMED: the drive test writes them so, reads them back with
// the bit, and expects a verify without it to end in a data check, 26 80).
bool Disk21edAdapter::eccChecked(long long first, int count)
{
    for (int i = 0; i < count; ++i) {
        if (drive_.store().badCheck.count(first + i) != 0) {
            status_ |= kStatusRejected;
            reg_[kRegResult] = kResultDataCheck;
            dataCheck_ = true;
            return false;
        }
    }
    return true;
}

// 11: the sectors read without moving their data, 24 counting them as a
// negative number (FF one, FE two); the arm ends on the last one's
// cylinder and head (INFERRED from the drive test that reads the last
// sector of a cylinder and expects the next cylinder's IDs).  Beyond the
// last cylinder, or off the arm's cylinder without the address flag:
// rejected, 26 40.
void Disk21edAdapter::verify()
{
    const int cylinder = ((reg_[kRegOperation] & 0x03) << 8) | reg_[kRegByte];
    const int head = (reg_[kRegOperation] >> 2) & 0x03;
    const int count = 0x100 - reg_[kRegCount];
    const long long first = FixedDiskDrive::linear(cylinder, head, reg_[kRegSector] & 0x7F);
    const long long last = first + count - 1;
    const int lastCylinder = static_cast<int>(last / (FixedDiskDrive::kHeads * FixedDiskDrive::kSectorsPerTrack));
    const int lastHead = static_cast<int>(last / FixedDiskDrive::kSectorsPerTrack % FixedDiskDrive::kHeads);
    if (path_.eventsOn())
        path_.event(fmt::format("21ED: verify {} sectors, cylinder {} head {} sector {}{}", count, cylinder, head,
                                reg_[kRegSector] & 0x7F, !addressValid(lastCylinder) ? ", rejected" : ""));
    if (!addressValid(lastCylinder)) {
        status_ |= kStatusRejected;
        reg_[kRegResult] = kResultBadAddress;
        return;
    }
    drive_.place(lastCylinder, lastHead);
    if (!eccChecked(first, count)) return;
}

// 13: the IDs passing under the drive's selected head from the next one on,
// on the cylinder the arm is on, each flag 00, sector, head << 2 | cylinder
// >> 8, cylinder low.
// A sector's length of them or more ends rejected, 26 08 (ASSUMED: from the
// one adapter test of Release 2.00 that reads 256 bytes of IDs).
void Disk21edAdapter::readId()
{
    const uint64_t now = path_.clockTime();
    const int head = drive_.head();
    const int cylinder = drive_.cylinder();
    const int sector = drive_.nextSector(now);
    // One ID after another, four bytes each, for the transfer's length.
    const std::size_t n = std::max<std::size_t>(4, path_.transferLength());
    std::vector<uint8_t> data(n, 0);
    for (std::size_t i = 0; i + 4 <= n; i += 4) {
        data[i + 1] = static_cast<uint8_t>((sector + i / 4) % FixedDiskDrive::kSectorsPerTrack);
        data[i + 2] = static_cast<uint8_t>(head << 2 | cylinder >> 8);
        data[i + 3] = static_cast<uint8_t>(cylinder & 0xFF);
    }
    path_.intoStorage(data.data(), n);
    path_.transferEnded();
    if (n >= kIdBytes) {
        status_ |= kStatusRejected;
        reg_[kRegResult] = kResultIdsOverrun;
    }
    if (path_.eventsOn())
        path_.event(fmt::format("21ED: read ID, cylinder {} head {} sector {}", cylinder, head, sector));
}

// 10 read, 20 write; 12 reads at the arm's cylinder and head, 22 and 23
// not an address (ASSUMED: the drive test sends 12 with 22 = 01-03 and
// 23 = 00 on a seeked cylinder and expects a read).
void Disk21edAdapter::transfer(bool write, bool here)
{
    const int cylinder = here ? drive_.cylinder() : ((reg_[kRegOperation] & 0x03) << 8) | reg_[kRegByte];
    const int head = here ? drive_.head() : (reg_[kRegOperation] >> 2) & 0x03;
    const int sector = reg_[kRegSector] & 0x7F;
    const bool raw = (reg_[kRegSector] & kSectorRaw) != 0;
    if (!here && !addressValid(cylinder)) {
        status_ |= kStatusRejected;
        reg_[kRegResult] = kResultBadAddress;
        if (path_.eventsOn()) path_.event(fmt::format("21ED: {} cylinder {} rejected", write ? "write" : "read", cylinder));
        return;
    }
    const long long first = FixedDiskDrive::linear(cylinder, head, sector);
    if (!write && !here && path_.scanning()) {
        scan(first, path_.transferLength());
        return;
    }
    // At most as many sectors as 24 counts (negative, but 00 one where the
    // scan has 256), and no more than the attachment's length holds; only
    // those bytes move (INFERRED, section 18.5: SSP clears its
    // library space a sector at a time, with 24 = 00 and IOL 0 FF).
    const std::size_t counted = reg_[kRegCount] == 0 ? 1 : 0x100u - reg_[kRegCount];
    const std::size_t room = path_.transferLength();
    const std::size_t fit = std::max<std::size_t>(1, (room + FixedDiskDrive::kSectorBytes - 1) / FixedDiskDrive::kSectorBytes);
    const std::size_t sectors = std::min(counted, fit);
    const std::size_t n = std::min(room, sectors * FixedDiskDrive::kSectorBytes);
    std::vector<uint8_t> data(sectors * FixedDiskDrive::kSectorBytes, 0);
    if (write) {
        path_.fromStorage(data.data(), n);
        for (std::size_t i = 0; i < sectors; ++i) {
            const long long at = first + static_cast<long long>(i);
            drive_.writeSector(at, data.data() + i * FixedDiskDrive::kSectorBytes);
            if (raw)
                drive_.store().badCheck.insert(at);
            else
                drive_.store().badCheck.erase(at);
        }
    } else {
        if (!raw && !eccChecked(first, static_cast<int>(sectors))) return;
        for (std::size_t i = 0; i < sectors; ++i)
            drive_.readSector(first + static_cast<long long>(i), data.data() + i * FixedDiskDrive::kSectorBytes);
        path_.intoStorage(data.data(), n);
    }
    path_.transferEnded();
    // The arm stays on the last sector's cylinder and head, and the
    // registers name that sector: 22 and 23 (not for 12), 25 its sector
    // (keeping bit 80), and 24 has counted up by one less than the sectors
    // moved, so 00 stays 00 for one and E0 becomes FF after 32 (INFERRED,
    // section 18.5: SSP works out the sectors done from 24 and the next
    // sector from 25).
    const long long last = first + static_cast<long long>(sectors) - 1;
    const int lastCylinder = static_cast<int>(last / (FixedDiskDrive::kHeads * FixedDiskDrive::kSectorsPerTrack));
    const int lastHead = static_cast<int>(last / FixedDiskDrive::kSectorsPerTrack % FixedDiskDrive::kHeads);
    drive_.place(lastCylinder, lastHead);
    if (!here) {
        reg_[kRegOperation] = static_cast<uint8_t>((reg_[kRegOperation] & 0x80) | lastHead << 2 | (lastCylinder >> 8 & 0x03));
        reg_[kRegByte] = static_cast<uint8_t>(lastCylinder & 0xFF);
    }
    reg_[kRegSector] = static_cast<uint8_t>((reg_[kRegSector] & kSectorRaw) | static_cast<int>(last % FixedDiskDrive::kSectorsPerTrack));
    reg_[kRegCount] = static_cast<uint8_t>(reg_[kRegCount] + sectors - 1);
    if (path_.eventsOn())
        path_.event(fmt::format("21ED: {} {} bytes, cylinder {} head {} sector {}", write ? "write" : "read", n,
                                cylinder, head, sector));
}

// 10 while the attachment scans (IOL 9 bits 30): sector after sector from
// the address, at most as many as 24 counts (negative, as for a verify; 00 is
// 256), until one satisfies the scan.  That sector, or the last when none
// does, is the one passed to the attachment and judged; 22, 23 and 25 then name it
// (INFERRED, section 18.5: the load module directory search scans ten
// sectors from the directory's first with one read and finds a module whose
// entry is in the third).  24 has counted up by one less than the sectors
// read, as for a read or write (INFERRED, section 18.5: the microcode works
// out the sectors done, and from them the hit sector it gives SSP, from how
// far 24 moved, plus one).
void Disk21edAdapter::scan(long long first, std::size_t n)
{
    const int count = 0x100 - reg_[kRegCount];
    std::vector<uint8_t> data(std::max<std::size_t>(n, FixedDiskDrive::kSectorBytes), 0);
    long long at = first;
    int read = 0;
    bool hit = false;
    for (; read < count; ++read, ++at) {
        if (!eccChecked(at, 1)) return;
        drive_.readSector(at, data.data());
        hit = path_.scanSatisfied(data.data(), n);
        if (hit || read + 1 == count) break;
    }
    path_.intoStorage(data.data(), n);
    path_.transferEnded();
    const int cylinder = static_cast<int>(at / (FixedDiskDrive::kHeads * FixedDiskDrive::kSectorsPerTrack));
    const int head = static_cast<int>(at / FixedDiskDrive::kSectorsPerTrack % FixedDiskDrive::kHeads);
    const int sector = static_cast<int>(at % FixedDiskDrive::kSectorsPerTrack);
    drive_.place(cylinder, head);
    reg_[kRegOperation] = static_cast<uint8_t>((reg_[kRegOperation] & 0x80) | head << 2 | (cylinder >> 8 & 0x03));
    reg_[kRegByte] = static_cast<uint8_t>(cylinder & 0xFF);
    reg_[kRegSector] = static_cast<uint8_t>((reg_[kRegSector] & kSectorRaw) | sector);
    reg_[kRegCount] = static_cast<uint8_t>(reg_[kRegCount] + read);
    if (path_.eventsOn())
        path_.event(fmt::format("21ED: scan of {} sectors from {}, stopped after {} at cylinder {} head {} sector {}",
                                count, first, std::min(read + 1, count), cylinder, head, sector));
}

bool Disk21edAdapter::oddOnes(uint8_t v)
{
    int ones = 0;
    for (uint8_t b = v; b != 0; b = static_cast<uint8_t>(b & (b - 1))) ++ones;
    return (ones & 1) != 0;
}

// 31 <- 01: 32 out on the tag lines and back.  The request does not come
// with it but at the next write of 28 (INFERRED, section 18.6: an adapter
// test takes a request right after the tag as a failure and then, after it
// writes 28, waits for one; another sends the tag again and again and wants
// no request between).
void Disk21edAdapter::diagnosticTag()
{
    const uint8_t d = reg_[kRegWrapMode];
    reg_[kRegWrapResult] = static_cast<uint8_t>(~d);
    reg_[kRegWrapParity] = static_cast<uint8_t>(0x14 | (oddOnes(d) ? 0 : 1));
    tagRequest_ = true;
}

// 31 <- 02: 33 round the adapter's wrap (DK-E4).
void Disk21edAdapter::diagnosticWrap()
{
    const uint8_t d = reg_[kRegWrapData];
    uint8_t parity = oddOnes(d) ? 0 : 1;
    if (reg_[kRegWrapMode] == 0x06) parity ^= 1;
    reg_[kRegWrapResult] = static_cast<uint8_t>(~d);
    reg_[kRegWrapParity] = static_cast<uint8_t>(0x74 | parity);
}

std::vector<std::string> Disk21edAdapter::describe()
{
    const uint64_t now = path_.clockTime();
    return {fmt::format("21ED adapter: 20 {:02X} 22-25 {:02X} {:02X} {:02X} {:02X} 27 {:02X} 28 {:02X}{}{}",
                        readRegister(kRegStatus), reg_[2], reg_[3], reg_[4], reg_[5], reg_[7], latch_,
                        liveStatus_ >= 0 ? fmt::format(" (status {} live)", liveStatus_) : std::string(),
                        request_ ? ", request" : ""),
            drive_.describe(now)};
}

}  // namespace sim36::processors::microcode
