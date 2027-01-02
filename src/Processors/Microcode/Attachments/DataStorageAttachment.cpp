#include "Processors/Microcode/Attachments/DataStorageAttachment.h"

#include <algorithm>

#include <fmt/format.h>

namespace sim36::processors::microcode {

namespace {

constexpr uint8_t kIos8DmaCheck = 0x80;
constexpr uint8_t kIos8Ended = 0x18;      // device end and channel end
constexpr uint8_t kIos8AfterReset = 0x1C;
constexpr uint8_t kIos8ScanEqual = 0x04;
constexpr uint8_t kIos8ScanHit = 0x02;
constexpr uint8_t kIos8ScanLow = 0x01;
constexpr uint8_t kIos8ScanBits = 0x07;
constexpr uint8_t kScanEqual = 0x30;
constexpr uint8_t kScanLowOrEqual = 0x10;
// IOL 8 values.
constexpr uint8_t kBufferReset = 0x60;
constexpr uint8_t kBufferMove = 0x40;
constexpr uint8_t kSerializerStart = 0x20;
constexpr uint8_t kTransferStart = 0x00;
// IOCL C bits.
constexpr uint8_t kStorageToDevice = 0x04;
// IOL 9: a write in step takes the bytes moved into the buffer (section 18.5).
constexpr uint8_t kModeRepeatBuffer = 0x40;
// IOL 9: the buffer gives its bytes to the device (section 18.11).
constexpr uint8_t kModeToDevice = 0x04;

}  // namespace

DataStorageAttachment::DataStorageAttachment(uint8_t address)
    : address_(address), silsbBit_(address == 0xA0 ? 0x02 : 0x01)
{
}

DataStorageAttachment::~DataStorageAttachment() = default;

StorageDevice& DataStorageAttachment::addDevice(int number, const DeviceFactory& make)
{
    devices_[number & 7] = make(*this);
    return *devices_[number & 7];
}

uint64_t DataStorageAttachment::clockTime() const { return host_ != nullptr ? host_->clockTime() : 0; }

void DataStorageAttachment::event(const std::string& text)
{
    if (log_) log_(fmt::format("dsa {:02X}  {}", address_, text));
}

void DataStorageAttachment::note(const std::string& what)
{
    if (eventsOn()) event(what);
}

// ---- interrupts ------------------------------------------------------------------

uint8_t DataStorageAttachment::requests() const
{
    uint8_t r = diagnostic_;
    if (timerRequest_) r |= bit(0);
    for (int d = 0; d < kDevices; ++d)
        if (devices_[d] && devices_[d]->requestLine()) r |= bit(d);
    return r;
}

uint8_t DataStorageAttachment::interruptLines() const
{
    if ((load_[0x6] & 0x01) == 0) return 0;
    const uint8_t up = requests() & enabled_;
    return static_cast<uint8_t>(((up & ~levelOne_) != 0 ? 0x10 : 0) | ((up & levelOne_) != 0 ? 0x02 : 0));
}

uint8_t DataStorageAttachment::interruptStatus(uint8_t interruptAddress) const
{
    if (interruptAddress == 0x40 && interruptLine(4)) return silsbBit_;
    if (interruptAddress == 0x10 && interruptLine(1)) return silsbBit_;
    return 0;
}

void DataStorageAttachment::advance(uint64_t now, uint64_t)
{
    if (timerRunning_ && now - timerStart_ >= kTimeoutTenthNanos) {
        timerRunning_ = false;
        timerFired_ = true;
        timerRequest_ = true;
        note("time-out timer: device 0 request");
    }
    for (auto& d : devices_)
        if (d) d->advance(now);
}

uint64_t DataStorageAttachment::nextDue() const
{
    uint64_t due = timerRunning_ ? timerStart_ + kTimeoutTenthNanos : kNever;
    for (const auto& d : devices_)
        if (d) due = std::min(due, d->nextDue());
    return due;
}

void DataStorageAttachment::resetDevices()
{
    diagnostic_ = 0;
    timerRequest_ = false;
}

// ---- I/O load and sense -------------------------------------------------------

void DataStorageAttachment::ioLoad(uint8_t, uint8_t m, uint8_t value)
{
    m &= 0xF;
    if (eventsOn()) event(fmt::format("IOL {:X} <- {:02X}", m, value));
    load_[m] = value;
    switch (m) {
    case 0x0:
        bank().load[0] = value;
        bank().block = value;
        bank().moved = false;
        bank().exhausted = false;
        break;
    case 0x1: bank().load[1] = value; bank().bytes[0] = value; break;
    case 0x2: bank().load[2] = value; bank().bytes[1] = value; break;
    case 0x3:
        // The level's request latch off: level 4, and level 1 when a device
        // is routed there (ASSUMED: the research model resets level 4 only).
        if (host_ != nullptr) {
            host_->resetInterruptRequest(4);
            if (levelOne_ != 0) host_->resetInterruptRequest(1);
        }
        break;
    case 0x7:
        if ((value & 0x01) != 0) resetDevices();
        break;
    case 0x8:
        bank().serializer.running = false;
        // The next write in step begins with the first of the moved bytes again.
        bank().repeated = 0;
        scan_ = Scan{};
        if (value == kBufferReset) {
            ios8_ = kIos8AfterReset;
            bank().fill = 0;
        } else if (value == kBufferMove) {
            bufferTransfer();
        } else if (value == kSerializerStart) {
            startSerializer(false);
            strobedBuffer_ = selectedBuffer();
        } else if (value == kTransferStart) {
            // A device's transfer, which the device carries out by cycle
            // steal; only the diagnostic strobe moves this serializer.
            startSerializer(true);
        }
        break;
    case 0x9: bank().mode = value; break;
    default: break;
    }
    for (auto& d : devices_)
        if (d) d->attachmentLoad(m, value);
}

uint8_t DataStorageAttachment::ioSense(uint8_t, uint8_t m)
{
    m &= 0xF;
    uint8_t v = 0;
    switch (m) {
    case 0x0: v = bank().block; break;
    case 0x1: v = bank().bytes[0]; break;
    case 0x2: v = bank().bytes[1]; break;
    case 0x9: v = bank().mode; break;
    // After a scan, the buffer offset of the delimiter that ended the
    // argument; else the delimiter IOL A loaded (DK-12).
    case 0xA: v = scan_.done ? scan_.pointer : load_[m]; break;
    case 0x3: v = bank().load[0] & 0x07; break;
    case 0x8: v = ios8_; break;
    // The data storage controller probe: no controller (ASSUMED).
    case 0xE: v = 0x00; break;
    default: v = 0x00; break;
    }
    if (eventsOn()) event(fmt::format("IOS {:X} -> {:02X}", m, v));
    return v;
}

void DataStorageAttachment::ioControlLoad(uint8_t, uint8_t m, uint8_t value)
{
    m &= 0xF;
    const int dev = value >> 5;
    switch (m) {
    case 0x0: select_ = value; break;
    case 0x1: {
        const int d = select_ >> 5;
        const uint8_t reg = select_ & 0x1F;
        if (eventsOn()) event(fmt::format("IOCL 1 <- {:02X}  device {} register {:02X}", value, d, reg));
        if (devices_[d])
            devices_[d]->writeRegister(reg, value);
        else
            unattachedRegisters_[select_] = value;
        return;
    }
    case 0x8:
        if ((value & 0x01) != 0)
            enabled_ |= bit(dev);
        else
            enabled_ &= static_cast<uint8_t>(~bit(dev));
        break;
    case 0x9:
        if ((value & 0x01) != 0)
            levelOne_ |= bit(dev);
        else
            levelOne_ &= static_cast<uint8_t>(~bit(dev));
        break;
    case 0x6:
        control_[m] = value;
        ios8_ &= static_cast<uint8_t>(~kIos8DmaCheck);
        if ((value & 0x08) != 0) dpcParityCheck_ = false;
        if ((value & 0x80) != 0) {
            // The timer's status and device 0's request, a diagnostic one
            // included (the ROS's timer test, INFERRED).
            timerFired_ = false;
            timerRequest_ = false;
            diagnostic_ &= static_cast<uint8_t>(~bit(0));
        }
        break;
    case 0xA:
        control_[m] = value;
        if ((value & 0x01) != 0) {
            // Every IOCL A 01 starts the timer again, running or not: the
            // diagnostic diskette's supervisor arms it for each operation
            // without an IOCL A 00 between, and an earlier start would run
            // out in the middle of a read (INFERRED; the ROS arms it once).
            timerRunning_ = true;
            timerStart_ = clockTime();
        } else {
            timerRunning_ = false;
        }
        break;
    case 0x4: bank().device = value; break;
    case 0xF:
        control_[m] = value;
        diagnosticStrobe(value);
        break;
    case 0xD:
        // The diagnostic request register, one bit per device (DK-17,
        // DK-F1).  A load replaces it: the ROS sets FE, later 81, and then
        // expects the diskette's request down with no device reset between
        // (SRC 2130, INFERRED).
        diagnostic_ = static_cast<uint8_t>(value & 0xFE);
        break;
    default: control_[m] = value; break;
    }
    if (eventsOn()) event(fmt::format("IOCL {:X} <- {:02X}", m, value));
    for (auto& d : devices_)
        if (d) d->attachmentControl(m, value);
}

uint8_t DataStorageAttachment::ioControlSense(uint8_t, uint8_t m)
{
    m &= 0xF;
    uint8_t v = 0;
    switch (m) {
    case 0x0: v = select_; break;
    case 0x1: {
        const int d = select_ >> 5;
        if (devices_[d]) {
            v = devices_[d]->readRegister(select_ & 0x1F);
        } else {
            // Nothing drives the device bus: the read has bad parity, a DPC
            // parity check (IOCS B 20; the ROS's test at SRC 2120,
            // INFERRED).  The byte is what was last written there.
            const auto r = unattachedRegisters_.find(select_);
            v = r == unattachedRegisters_.end() ? 0 : r->second;
            dpcParityCheck_ = true;
        }
        if (eventsOn()) event(fmt::format("IOCS 1 -> {:02X}  device {} register {:02X}", v, d, select_ & 0x1F));
        return v;
    }
    case 0x4: v = bank().device; break;
    case 0x8: v = requests() & enabled_; break;
    case 0xB:
        // Bits 03 are the buffer in use, 01 or 02: buffer 1 until an
        // IOCL B selects buffer 2, so a card nothing has selected on yet
        // reads 01 (section 18.11, W-8).
        v = static_cast<uint8_t>(selectedBuffer() | (control_[0xC] & kStorageToDevice) |
                                 (timerFired_ ? 0x80 : 0) | (dpcParityCheck_ ? 0x20 : 0));
        break;
    case 0xE: v = 0x00; break;   // no data storage controller (ASSUMED)
    default: v = 0x00; break;
    }
    if (eventsOn()) event(fmt::format("IOCS {:X} -> {:02X}", m, v));
    return v;
}

bool DataStorageAttachment::ioCondition(uint8_t, uint8_t) { return false; }

void DataStorageAttachment::ioStorage(uint8_t, uint8_t, bool, uint8_t&) {}

// ---- the data path --------------------------------------------------------------

// The LSR the IOCL E value names: 34 for 00, and the rule that fits the
// ROS's four pairs, E 40 -> bit 20, E 30 -> bits 03 (P-06, INFERRED).
uint8_t DataStorageAttachment::Steal::addressRegister() const
{
    return static_cast<uint8_t>(0x34 ^ ((e & 0x40) >> 1) ^ ((e & 0x30) >> 4));
}

// IOL 0 whole blocks after a first block of IOL 1 + 1 bytes (DK-12: IOL 1
// is the first block's bytes less one).  The reading that multiplies the
// two gives the same for every program that loads IOL 1 with 7F; the 60 MB
// setup's wrap of attachment 2 (IOL 0 06, IOL 1 63) moves and compares 868
// bytes, 100 + 6 x 128 (section 18.11, INFERRED).
std::size_t DataStorageAttachment::transferLength() const
{
    const Counters& c = banks_[selectedBuffer()];
    if (!c.moved) return (c.load[1] & 0x7FU) + 1 + kBlockBytes * c.load[0];
    // A transfer started again with no IOL 0 since blocks moved continues
    // from the block counter: what it has left, none once it went past zero
    // (section 18.1).
    return c.exhausted ? 0 : kBlockBytes * (static_cast<std::size_t>(c.block) + 1);
}

int DataStorageAttachment::selectedBuffer() const
{
    const int b = control_[0xB] & 0x03;
    return b == 0 || b == 3 ? 1 : b;
}

std::size_t DataStorageAttachment::moveIntoStorage(const uint8_t* data, std::size_t length, const Steal& how)
{
    if (host_ == nullptr || length == 0) return 0;
    const uint8_t reg = how.addressRegister();
    const uint16_t at = host_->lsr(reg);
    std::size_t moved = 0;
    if (how.toControlStorage()) {
        for (std::size_t i = 0; i < length; i += 2) {
            uint16_t w = static_cast<uint16_t>(data[i] << 8 | (i + 1 < length ? data[i + 1] : 0));
            if (!host_->cycleStealControl(static_cast<uint16_t>(at + i / 2), true, w)) break;
            moved = std::min(length, i + 2);
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved / 2));
    } else {
        for (; moved < length; ++moved) {
            uint8_t b = data[moved];
            if (!host_->cycleStealMain(static_cast<uint16_t>(at + moved), how.atrGroup(), true, b)) break;
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved));
    }
    if (moved < length) ios8_ |= kIos8DmaCheck;   // ASSUMED: a refused cycle steal is a DMA check
    if (eventsOn())
        event(fmt::format("cycle steal {} bytes -> {} {:04X} (LSR {:02X}){}", moved,
                          how.toControlStorage() ? "CS" : "MS", at, reg, moved < length ? ", refused" : ""));
    return moved;
}

std::size_t DataStorageAttachment::moveFromStorage(uint8_t* data, std::size_t length, const Steal& how)
{
    if (host_ == nullptr || length == 0) return 0;
    const uint8_t reg = how.addressRegister();
    const uint16_t at = host_->lsr(reg);
    std::size_t moved = 0;
    if (how.toControlStorage()) {
        for (std::size_t i = 0; i < length; i += 2) {
            uint16_t w = 0;
            if (!host_->cycleStealControl(static_cast<uint16_t>(at + i / 2), false, w)) break;
            data[i] = static_cast<uint8_t>(w >> 8);
            if (i + 1 < length) data[i + 1] = static_cast<uint8_t>(w & 0xFF);
            moved = std::min(length, i + 2);
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved / 2));
    } else {
        for (; moved < length; ++moved) {
            uint8_t b = 0;
            if (!host_->cycleStealMain(static_cast<uint16_t>(at + moved), how.atrGroup(), false, b)) break;
            data[moved] = b;
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved));
    }
    if (moved < length) ios8_ |= kIos8DmaCheck;
    if (eventsOn())
        event(fmt::format("cycle steal {} bytes <- {} {:04X} (LSR {:02X}){}", moved,
                          how.toControlStorage() ? "CS" : "MS", at, reg, moved < length ? ", refused" : ""));
    return moved;
}

// A device's transfer by cycle steal counts its blocks down (below).
std::size_t DataStorageAttachment::intoStorage(const uint8_t* data, std::size_t length)
{
    // A device's scan in step with the serializer (IOL 8 20) passes its
    // data through the buffer only: nothing is stored, the address stays
    // and no block is counted, so the buffer -> storage move after a hit
    // puts the hit sector where the request's buffer starts.  A scan
    // started with IOL 8 00 still stores its data (section 18.5).
    Counters& c = bank();
    const bool inStep = c.serializer.running && !c.serializer.withStorage;
    if (scanning()) {
        scan_.data.insert(scan_.data.end(), data, data + length);
        if (inStep) return length;
    }
    c.preload = 0;   // the data replace the moved bytes (ASSUMED)
    // Any other transfer in step stores nothing either: the microcode reads a
    // track back this way after it formats it, only for the read's status, with
    // the storage address still at the end of its ID table.  The blocks are
    // counted (section 18.5).
    if (inStep) {
        if (eventsOn()) event(fmt::format("read of {} bytes through the buffer, not stored", length));
        countBlocks(length);
        return length;
    }
    const std::size_t moved = moveIntoStorage(data, length);
    countBlocks(moved);
    return moved;
}

std::size_t DataStorageAttachment::fromStorage(uint8_t* data, std::size_t length)
{
    // A write in step (IOL 8 20, the serializer without storage) under
    // IOL 9 bit 40, after one-block moves into the buffer, takes its bytes
    // from the buffer, the moved bytes over and over; there is no cycle
    // steal and the address stays (INFERRED, section 18.5).  The moved bytes
    // stay for the writes after it: SSP's generation moves a pattern in once
    // and then clears its library space with one single-sector write after
    // another, the address never set back.
    Counters& c = bank();
    if (c.serializer.running && !c.serializer.withStorage && c.preload > 0 && (c.mode & kModeRepeatBuffer) != 0) {
        const std::vector<uint8_t>& buffer = buffers_[selectedBuffer()];
        const std::size_t origin = systemOrigin(c);
        for (std::size_t i = 0; i < length; ++i) {
            const std::size_t at = origin + static_cast<std::size_t>((c.repeated + i) % c.preload);
            data[i] = at < buffer.size() ? buffer[at] : 0;
        }
        if (eventsOn()) event(fmt::format("write repeats the {} bytes moved into the buffer, {} bytes", c.preload, length));
        c.repeated += length;
        countBlocks(length);
        return length;
    }
    // Any other device transfer through the buffer replaces the moved bytes
    // (ASSUMED).
    c.preload = 0;
    const std::size_t moved = moveFromStorage(data, length);
    countBlocks(moved);
    return moved;
}

// The block counter (DK-12): IOL 0 loads it with the blocks less one, and
// each 128-byte block (or part of one) a device moves by cycle steal counts
// it down; IOS 0 reads it, FF once every block has moved.  The diagnostic
// diskette's supervisor takes 80 x (IOS 0 + 1) as the bytes a read did not
// move and reads those sectors again (INFERRED: one program, where a
// counter that stays put makes it re-read every sector).  The buffer move
// (IOL 8 40) is not counted (ASSUMED: no program we know of reads IOS 0
// after one).
void DataStorageAttachment::countBlocks(std::size_t bytes)
{
    const std::size_t blocks = (bytes + kBlockBytes - 1) / kBlockBytes;
    if (blocks > 0) bank().moved = true;
    if (blocks > static_cast<std::size_t>(bank().block)) bank().exhausted = true;
    bank().block = static_cast<uint8_t>(bank().block - blocks);
    // The first block's byte counters (IOL 1, system side; IOL 2, device
    // side) count its bytes down to 7F, where they stay (INFERRED: the drive
    // test's ID read expects 7F in both afterwards; the bit 80 they were
    // loaded with is kept, ASSUMED).
    for (uint8_t& c : bank().bytes) {
        const std::size_t left = c & 0x7F;
        c = static_cast<uint8_t>((c & 0x80) | (bytes > left ? 0x7F : left - bytes));
    }
}

void DataStorageAttachment::transferEnded()
{
    ios8_ = static_cast<uint8_t>((ios8_ & kIos8DmaCheck) | kIos8Ended);
    if (scanning()) {
        const int b = selectedBuffer();
        finishScan(b, scan_.data);
        // A device's scan that hits leaves its data in the buffer from its
        // system origin, not the arguments; one that ends without a hit
        // leaves the arguments, so the next sector's scan meets them again
        // (section 18.5; a scan fed by the wrap keeps them, 18.11 W-7).
        if (!(ios8_ & kIos8ScanHit)) {
            scan_.data.clear();
            return;
        }
        std::vector<uint8_t>& buffer = buffers_[b];
        const std::size_t origin = systemOrigin(banks_[b]);
        buffer.resize(std::max(buffer.size(), origin + scan_.data.size()), 0);
        std::copy(scan_.data.begin(), scan_.data.end(), buffer.begin() + static_cast<std::ptrdiff_t>(origin));
        scan_.data.clear();
    }
}

// The scan (DK-13, DK-34): a device -> storage transfer with IOL 9 bits 30
// on compares the device's data with search arguments in the buffer.  An
// argument is a run of buffer bytes that are not the delimiter (IOL A);
// the buffer's first comes first, and the scan stops at the first that
// meets the condition IOL 9 names: 30 equal, 10 low or equal, 20 high or
// equal (the System/3 disk's three scans).  IOS 8 then shows 02, the hit,
// with 04 for equal and 01 for the data low as that argument compared; IOS
// A reads the buffer offset of the delimiter that ended it.  With no hit
// they show the last argument (ASSUMED).  Started with IOL 8 00 the data
// still go to storage; in step (IOL 8 20) only through the buffer.
// How the data meet an argument depends on how the transfer was started:
//   - IOL 8 20, the serializer (section 18.5): in step, buffer byte k
//     against data byte k; with no hit IOS A is the data's length
//     (ASSUMED).  INFERRED: the load module directory search fills the
//     buffer with one pattern per directory entry and takes IOS A - 1 as
//     the hit entry's offset;
//   - IOL 8 00 (sections 18.1, 18.11): each argument against the data's
//     first bytes.  INFERRED: the diskette diagnostic's scan of 128 bytes
//     of 55 against one argument at A0 (IOS 8 1E, 1B, 1A, IOS A at its
//     end), beyond the data's reach in step; and the 60 MB setup's scan
//     wrap of attachment 2, three arguments, equal at the second when the
//     data are 55 and the first argument's low or high hit for 44 and 77.
//     Both have data uniform over their first 256 bytes, so which data
//     bytes an argument meets here is ASSUMED.
// A data byte the transfer did not reach ends that argument's compare
// (ASSUMED).
DataStorageAttachment::ScanOutcome DataStorageAttachment::judgeScan(int b, const uint8_t* data,
                                                                     std::size_t length) const
{
    const std::vector<uint8_t>& buffer = buffers_[b];
    const Counters& c = banks_[b];
    const std::size_t origin = std::min(systemOrigin(c), buffer.size());
    const uint8_t delimiter = load_[0xA];
    auto satisfies = [&](int order) {
        switch (c.mode & kScanMask) {
        case kScanEqual: return order == 0;
        case kScanLowOrEqual: return order <= 0;
        default: return order >= 0;   // high or equal
        }
    };
    // Buffer bytes [from, to) against data from `dataFrom`, first byte first.
    auto compare = [&](std::size_t from, std::size_t to, std::size_t dataFrom) {
        int order = 0;
        for (std::size_t i = from; i < to && order == 0; ++i) {
            const std::size_t k = dataFrom + (i - from);
            if (k >= length) break;
            order = data[k] < buffer[i] ? -1 : data[k] > buffer[i] ? 1 : 0;
        }
        return order;
    };
    ScanOutcome out;
    // In step (IOL 8 20): buffer byte k against data byte k, so only as far
    // as the data go; with no hit IOS A is the data's length (ASSUMED).
    const bool inStep = c.serializer.running && !c.serializer.withStorage;
    const std::size_t end = inStep ? std::min(buffer.size(), origin + length) : buffer.size();
    std::size_t to = origin;
    if (inStep) out.pointer = length;
    for (std::size_t at = origin; at < end;) {
        while (at < end && buffer[at] == delimiter) ++at;
        if (at >= end) break;
        to = at;
        while (to < end && buffer[to] != delimiter) ++to;
        out.order = compare(at, to, inStep ? at - origin : 0);
        out.from = at - origin;
        out.hit = satisfies(out.order);
        if (!inStep || out.hit) out.pointer = to - origin;
        if (out.hit) break;
        at = to;
    }
    return out;
}

bool DataStorageAttachment::scanSatisfied(const uint8_t* data, std::size_t length) const
{
    return scanning() && judgeScan(selectedBuffer(), data, length).hit;
}

void DataStorageAttachment::finishScan(int b, const std::vector<uint8_t>& data)
{
    const ScanOutcome out = judgeScan(b, data.data(), data.size());
    ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8ScanBits) | (out.order == 0 ? kIos8ScanEqual : 0) |
                                 (out.order < 0 ? kIos8ScanLow : 0) | (out.hit ? kIos8ScanHit : 0));
    scan_.done = true;
    scan_.pointer = static_cast<uint8_t>(out.pointer & 0xFF);
    if (eventsOn())
        event(fmt::format("scan of buffer {} {}: argument at offset {:X}, IOS A {:02X}: {}{}", b,
                          banks_[b].serializer.running && !banks_[b].serializer.withStorage ? "in step"
                                                                                             : "from the data's start",
                          out.from, scan_.pointer,
                          out.order == 0 ? "equal" : out.order < 0 ? "data low" : "data high", out.hit ? ", hit" : ""));
}

// IOL 8 40: the selected buffer to or from storage with no device; IOCL C
// 04 is storage -> buffer (the ROS's buffer wrap, INFERRED).  The system
// side's bytes start at its origin (systemOrigin); moves into the buffer
// follow one another from there until the next IOL 8 60, and the buffer
// keeps what the rest of it held (INFERRED, section 18.5).
void DataStorageAttachment::bufferTransfer()
{
    const std::size_t n = transferLength();
    const std::size_t origin = systemOrigin(bank());
    std::vector<uint8_t>& buffer = buffers_[selectedBuffer()];
    if ((control_[0xC] & kStorageToDevice) != 0) {
        // Storage -> buffer fills on from where the last move ended
        // (section 18.5: the directory search's eight moves after one
        // IOL 8 60).  Under IOL 9 0E a move carries one block: the first
        // IOL 1 + 1 bytes, then 128 (INFERRED / ASSUMED, section 18.5).
        const std::size_t one = bank().fill == 0 ? (bank().load[1] & 0x7FU) + 1 : kBlockBytes;
        const std::size_t m = (bank().mode & 0x0E) == 0x0E ? std::min(n, one) : n;
        const std::size_t at = origin + static_cast<std::size_t>(bank().fill);
        buffer.resize(std::max(buffer.size(), at + m), 0);
        moveFromStorage(buffer.data() + at, m);
        bank().fill += m;
        bank().preload = static_cast<std::size_t>(bank().fill);
    } else {
        buffer.resize(std::max(buffer.size(), origin + n), 0);
        moveIntoStorage(buffer.data() + origin, n);
    }
    ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8DmaCheck) | kIos8Ended);
}

std::vector<uint8_t> DataStorageAttachment::bufferContents(int buffer) const
{
    const int b = buffer == 2 ? 2 : 1;
    const std::vector<uint8_t>& data = buffers_[b];
    const std::size_t origin = std::min(systemOrigin(banks_[b]), data.size());
    return {data.begin() + static_cast<std::ptrdiff_t>(origin), data.end()};
}

// IOL 8 20 (`withStorage` false) or 00 (true) starts the selected buffer's
// serializer.
void DataStorageAttachment::startSerializer(bool withStorage)
{
    Serializer s;
    s.running = true;
    s.origin = deviceOrigin(bank());
    s.length = deviceLength(bank());
    s.withStorage = withStorage;
    s.how = steal();
    bank().serializer = std::move(s);
}

// One byte of a buffer's serializer: the next of the device side's bytes,
// from the buffer's device origin.  The last one ends the transfer.  So a
// first block of IOL 2 + 1 device bytes inside one of IOL 1 + 1 system
// bytes starts IOL 1 - IOL 2 bytes in: the diskette test that loads 12
// bytes (IOL 1 0B) and strobes 9 (IOL 2 08) reads and writes buffer bytes
// 3-11 (section 18.11, INFERRED).
namespace {
bool strobeSerializer(std::vector<uint8_t>& buffer, std::size_t origin, std::size_t& next, std::size_t length,
                      bool toDevice, uint8_t& value)
{
    if (next < length) {
        const std::size_t at = origin + next;
        if (buffer.size() <= at) buffer.resize(at + 1, 0);
        if (toDevice)
            value = buffer[at];
        else
            buffer[at] = value;
        ++next;
    }
    return next >= length;
}
}  // namespace

bool DataStorageAttachment::serializerStrobe(bool toDevice, uint8_t& value)
{
    const Serializer& s = banks_[strobedBuffer_].serializer;
    if (!s.running || s.withStorage) return false;
    strobeBuffer(strobedBuffer_, toDevice, value);
    return true;
}

// One byte through buffer `b`'s serializer.  A whole transfer (IOL 8 00)
// loads the buffer from storage before its first byte goes to the device,
// and stores it once its last byte has come in; either way its end is
// device end and channel end (INFERRED: the 60 MB setup's second wrap of
// attachment 2 wants IOS 8 18 and the data in storage after its strobes;
// the real card steals as it goes, which no program we know of can tell).
// True at the transfer's end.
bool DataStorageAttachment::strobeBuffer(int b, bool toDevice, uint8_t& value)
{
    Counters& c = banks_[b];
    Serializer& s = c.serializer;
    std::vector<uint8_t>& buffer = buffers_[b];
    if (s.withStorage && toDevice && !s.loaded) {
        const std::size_t origin = systemOrigin(c);
        const std::size_t n = systemLength(c);
        buffer.resize(std::max(buffer.size(), origin + n), 0);
        moveFromStorage(buffer.data() + origin, n, s.how);
        s.loaded = true;
    }
    // A scan's data are compared with the buffer, not written into it.
    const bool scan = s.withStorage && !toDevice && (c.mode & kScanMask) != 0;
    bool ended = false;
    if (scan) {
        if (s.next < s.length) {
            s.taken.push_back(value);
            ++s.next;
        }
        ended = s.next >= s.length;
    } else {
        ended = strobeSerializer(buffer, s.origin, s.next, s.length, toDevice, value);
    }
    if (!ended) return false;
    if (s.withStorage && !toDevice && !s.loaded) {
        if (scan) {
            moveIntoStorage(s.taken.data(), s.taken.size(), s.how);
        } else {
            const std::size_t origin = systemOrigin(c);
            const std::size_t n = systemLength(c);
            buffer.resize(std::max(buffer.size(), origin + n), 0);
            moveIntoStorage(buffer.data() + origin, n, s.how);
        }
        s.loaded = true;
    }
    if (scan) {
        ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8DmaCheck) | kIos8Ended);
        finishScan(b, s.taken);
        s.taken.clear();
        return true;
    }
    ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8DmaCheck) | kIos8Ended);
    return true;
}

// IOCL F, "set diagnostic storage device reads and writes": one strobe of
// the device bus for the devices the value names, a bit per device as IOCL
// D's (80 >> device; the setup's 60 names devices 1 and 2 in either
// reading).  A buffer whose serializer runs and whose device (IOCL 4) is
// strobed puts its next byte on the bus when its mode (IOL 9) has 04, and
// takes the bus byte otherwise; the bus carries the byte from the one to
// the other with no device in between.  The 60 MB setup's wraps of
// attachment 2 give buffer 1 to device 1 with IOL 9 06 and have buffer 2
// take device 2 with IOL 9 00 or 02, strobe once per byte and compare what
// buffer 2 got with what buffer 1 was given: first buffer to buffer (IOL 8
// 20, with the buffer moves IOL 8 40 around it), then storage to storage
// (IOL 8 00) (section 18.11, INFERRED).  A strobe with no buffer giving a
// byte moves nothing (ASSUMED).
void DataStorageAttachment::diagnosticStrobe(uint8_t devices)
{
    auto strobed = [&](int b, bool giving) {
        const Counters& c = banks_[b];
        return c.serializer.running && (devices & bit(c.device >> 5)) != 0 &&
               ((c.mode & kModeToDevice) != 0) == giving;
    };
    uint8_t value = 0;
    bool driven = false;
    std::size_t left = 0;   // the giver's bytes still to go, this one included
    for (int b = 1; b <= 2; ++b) {
        if (!strobed(b, true)) continue;
        const Serializer& s = banks_[b].serializer;
        left = s.length > s.next ? s.length - s.next : 0;
        strobeBuffer(b, true, value);
        driven = true;
    }
    if (!driven) return;
    // A taker with fewer bytes to take than the giver has left lets the
    // byte pass: the two transfers end together, the shorter one taking the
    // last bytes.  The setup's scan wrap gives 1792 bytes to a scan that
    // takes 1280 and wants the last 1280 in storage (section 18.11,
    // INFERRED); in its other wraps the two lengths are the same.
    for (int b = 1; b <= 2; ++b) {
        if (!strobed(b, false)) continue;
        const Serializer& s = banks_[b].serializer;
        if (s.length - std::min(s.length, s.next) < left) continue;
        strobeBuffer(b, false, value);
    }
}

std::vector<std::string> DataStorageAttachment::describe() const
{
    std::vector<std::string> lines;
    lines.push_back(fmt::format(
        "data storage attachment {:02X}: select {:02X}, IOS 8 {:02X}, requests {:02X}, enabled {:02X}, level 1 {:02X}, "
        "line {}{}",
        address_, select_, ios8_, requests(), enabled_, levelOne_, (load_[0x6] & 0x01) != 0 ? "open" : "closed",
        timerRunning_ ? ", timer running" : timerFired_ ? ", timer fired" : ""));
    const Counters& c = banks_[selectedBuffer()];
    lines.push_back(fmt::format("  buffer {}: IOL 0 {:02X} (count {:02X}) 1 {:02X} 2 {:02X} 9 {:02X}, IOCL 4 {:02X}{}; IOL A {:02X}; "
                                "IOCL B {:02X} C {:02X} E {:02X}; address LSR {:02X}",
                                selectedBuffer(), c.load[0], c.block, c.load[1], c.load[2], c.mode, c.device,
                                c.serializer.running
                                    ? fmt::format(", serializer at {} of {}", c.serializer.next, c.serializer.length)
                                    : std::string(),
                                load_[0xA], control_[0xB], control_[0xC], control_[0xE], addressRegister()));
    for (int d = 0; d < kDevices; ++d) {
        if (!devices_[d]) continue;
        for (const std::string& l : devices_[d]->describe()) lines.push_back(fmt::format("  device {}: {}", d, l));
    }
    return lines;
}

}  // namespace sim36::processors::microcode
