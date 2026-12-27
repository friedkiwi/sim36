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
// The serializer's first byte is buffer offset 3 (TD232, INFERRED).
constexpr std::size_t kSerializerOrigin = 3;
// IOCL C bits.
constexpr uint8_t kStorageToDevice = 0x04;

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

bool DataStorageAttachment::interruptLine(int level) const
{
    if ((load_[0x6] & 0x01) == 0) return false;
    const uint8_t up = requests() & enabled_;
    if (level == 4) return (up & ~levelOne_) != 0;
    if (level == 1) return (up & levelOne_) != 0;
    return false;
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
    case 0x0: bank().load[0] = value; bank().block = value; break;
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
        serializer_.running = false;
        scan_ = Scan{};
        if (value == kBufferReset) {
            ios8_ = kIos8AfterReset;
            bufferFill_[selectedBuffer()] = 0;
        } else if (value == kBufferMove) {
            bufferTransfer();
        } else if (value == kSerializerStart) {
            serializer_ = Serializer{true, selectedBuffer(), kSerializerOrigin, transferLength()};
        }
        break;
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
    case 0x9: v = load_[m]; break;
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
    case 0x4: v = control_[0x4]; break;
    case 0x8: v = requests() & enabled_; break;
    case 0xB:
        v = static_cast<uint8_t>((control_[0xB] & 0x03) | (control_[0xC] & kStorageToDevice) |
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
uint8_t DataStorageAttachment::addressRegister() const
{
    const uint8_t e = control_[0xE];
    return static_cast<uint8_t>(0x34 ^ ((e & 0x40) >> 1) ^ ((e & 0x30) >> 4));
}

std::size_t DataStorageAttachment::transferLength() const
{
    const Counters& c = banks_[selectedBuffer()];
    return static_cast<std::size_t>(c.load[0] + 1) * static_cast<std::size_t>((c.load[1] & 0x7F) + 1);
}

int DataStorageAttachment::selectedBuffer() const
{
    const int b = control_[0xB] & 0x03;
    return b == 0 || b == 3 ? 1 : b;
}

std::size_t DataStorageAttachment::moveIntoStorage(const uint8_t* data, std::size_t length)
{
    if (host_ == nullptr || length == 0) return 0;
    const uint8_t reg = addressRegister();
    const uint16_t at = host_->lsr(reg);
    std::size_t moved = 0;
    if (toControlStorage()) {
        for (std::size_t i = 0; i < length; i += 2) {
            uint16_t w = static_cast<uint16_t>(data[i] << 8 | (i + 1 < length ? data[i + 1] : 0));
            if (!host_->cycleStealControl(static_cast<uint16_t>(at + i / 2), true, w)) break;
            moved = std::min(length, i + 2);
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved / 2));
    } else {
        for (; moved < length; ++moved) {
            uint8_t b = data[moved];
            if (!host_->cycleStealMain(static_cast<uint16_t>(at + moved), atrGroup(), true, b)) break;
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved));
    }
    if (moved < length) ios8_ |= kIos8DmaCheck;   // ASSUMED: a refused cycle steal is a DMA check
    if (eventsOn())
        event(fmt::format("cycle steal {} bytes -> {} {:04X} (LSR {:02X}){}", moved,
                          toControlStorage() ? "CS" : "MS", at, reg, moved < length ? ", refused" : ""));
    return moved;
}

std::size_t DataStorageAttachment::moveFromStorage(uint8_t* data, std::size_t length)
{
    if (host_ == nullptr || length == 0) return 0;
    const uint8_t reg = addressRegister();
    const uint16_t at = host_->lsr(reg);
    std::size_t moved = 0;
    if (toControlStorage()) {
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
            if (!host_->cycleStealMain(static_cast<uint16_t>(at + moved), atrGroup(), false, b)) break;
            data[moved] = b;
        }
        host_->setLsr(reg, static_cast<uint16_t>(at + moved));
    }
    if (moved < length) ios8_ |= kIos8DmaCheck;
    if (eventsOn())
        event(fmt::format("cycle steal {} bytes <- {} {:04X} (LSR {:02X}){}", moved,
                          toControlStorage() ? "CS" : "MS", at, reg, moved < length ? ", refused" : ""));
    return moved;
}

// A device's transfer by cycle steal counts its blocks down (below).
std::size_t DataStorageAttachment::intoStorage(const uint8_t* data, std::size_t length)
{
    if (scanning()) scan_.data.insert(scan_.data.end(), data, data + length);
    const std::size_t moved = moveIntoStorage(data, length);
    countBlocks(moved);
    return moved;
}

std::size_t DataStorageAttachment::fromStorage(uint8_t* data, std::size_t length)
{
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
    if (scanning()) finishScan();
}

// The scan (DK-13, DK-34): a device -> storage transfer with IOL 9 bits 30
// on compares the device's data with a search argument in the selected
// buffer.  IOS 8 then shows 04 for equal, 01 for the data low, and 02, the
// hit, when the condition IOL 9 names holds: 30 equal, 10 low or equal, 20
// high or equal (the System/3 disk's three scans).  IOS A reads the buffer
// offset of the delimiter that ended the argument judged.  The data still go
// to storage.  How the data meet the argument depends on how the transfer
// was started (section 18.5):
//   - IOL 8 00: the argument is the run of buffer bytes from the first that
//     is not the delimiter (IOL A) up to the next delimiter or the buffer's
//     end, compared first byte first with as many bytes from the start of
//     the device's data (INFERRED: the setup's scan segment; ASSUMED where
//     the data bytes come from, its data being uniform);
//   - IOL 8 20, the byte serializer: the buffer walks in step with the data,
//     buffer byte k against data byte k.  Delimiter bytes compare nothing;
//     each run of other bytes is one argument, judged in turn, and the first
//     whose compare satisfies the condition is the hit (INFERRED: the load
//     module directory search fills the buffer with one 8-byte pattern per
//     directory entry, the module ID and six delimiters, and takes IOS A - 1
//     as the hit entry's offset).  With no hit the last argument's compare
//     is shown and IOS A is the data's length.
DataStorageAttachment::ScanOutcome DataStorageAttachment::judgeScan(const uint8_t* data, std::size_t length) const
{
    const std::vector<uint8_t>& buffer = buffers_[selectedBuffer()];
    const uint8_t delimiter = load_[0xA];
    ScanOutcome out;
    auto compare = [&](std::size_t from, std::size_t to, std::size_t dataFrom) {
        int order = 0;
        for (std::size_t i = from; i < to && order == 0; ++i) {
            const std::size_t k = dataFrom + (i - from);
            if (k >= length) break;
            order = data[k] < buffer[i] ? -1 : data[k] > buffer[i] ? 1 : 0;
        }
        return order;
    };
    if (!serializer_.running) {
        std::size_t from = 0;
        while (from < buffer.size() && buffer[from] == delimiter) ++from;
        std::size_t to = from;
        while (to < buffer.size() && buffer[to] != delimiter) ++to;
        out.order = compare(from, to, 0);
        out.hit = satisfies(out.order);
        out.pointer = to;
        out.from = from;
        return out;
    }
    const std::size_t end = std::min(buffer.size(), length);
    std::size_t at = 0;
    out.pointer = length;
    while (at < end) {
        while (at < end && buffer[at] == delimiter) ++at;
        if (at >= end) break;
        std::size_t to = at;
        while (to < end && buffer[to] != delimiter) ++to;
        out.order = compare(at, to, at);
        out.from = at;
        if (satisfies(out.order)) {
            out.hit = true;
            out.pointer = to;
            return out;
        }
        at = to;
    }
    return out;
}

bool DataStorageAttachment::satisfies(int order) const
{
    switch (load_[0x9] & kScanMask) {
    case kScanEqual: return order == 0;
    case kScanLowOrEqual: return order <= 0;
    default: return order >= 0;   // high or equal
    }
}

bool DataStorageAttachment::scanSatisfied(const uint8_t* data, std::size_t length) const
{
    return scanning() && judgeScan(data, length).hit;
}

void DataStorageAttachment::finishScan()
{
    const ScanOutcome out = judgeScan(scan_.data.data(), scan_.data.size());
    ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8ScanBits) | (out.order == 0 ? kIos8ScanEqual : 0) |
                                 (out.order < 0 ? kIos8ScanLow : 0) | (out.hit ? kIos8ScanHit : 0));
    scan_.done = true;
    scan_.pointer = static_cast<uint8_t>(out.pointer & 0xFF);
    scan_.data.clear();
    if (eventsOn())
        event(fmt::format("scan {}: argument at buffer offset {:X}, IOS A {:02X}: {}{}",
                          serializer_.running ? "in step" : "from the data's start", out.from, scan_.pointer,
                          out.order == 0 ? "equal" : out.order < 0 ? "data low" : "data high", out.hit ? ", hit" : ""));
}

// IOL 8 40: the selected buffer to or from storage with no device; IOCL C
// 04 is storage -> buffer (the ROS's buffer wrap, INFERRED).
void DataStorageAttachment::bufferTransfer()
{
    const std::size_t n = transferLength();
    std::vector<uint8_t>& buffer = buffers_[selectedBuffer()];
    if ((control_[0xC] & kStorageToDevice) != 0) {
        // Storage -> buffer fills from where the last move ended (section
        // 18.5: the directory search's eight moves after one IOL 8 60).
        const auto at = static_cast<std::size_t>(bufferFill_[selectedBuffer()]);
        if (buffer.size() < at + n) buffer.resize(at + n, 0);
        moveFromStorage(buffer.data() + at, n);
        bufferFill_[selectedBuffer()] = at + n;
    } else {
        buffer.resize(std::max(buffer.size(), n), 0);
        moveIntoStorage(buffer.data(), n);
    }
    ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8DmaCheck) | kIos8Ended);
}

bool DataStorageAttachment::serializerStrobe(bool toDevice, uint8_t& value)
{
    if (!serializer_.running) return false;
    std::vector<uint8_t>& buffer = buffers_[serializer_.buffer];
    if (buffer.size() < serializer_.length) buffer.resize(serializer_.length, 0);
    if (serializer_.next < serializer_.length) {
        if (toDevice)
            value = buffer[serializer_.next];
        else
            buffer[serializer_.next] = value;
        ++serializer_.next;
    }
    if (serializer_.next >= serializer_.length) ios8_ = static_cast<uint8_t>((ios8_ & ~kIos8DmaCheck) | kIos8Ended);
    return true;
}

std::vector<std::string> DataStorageAttachment::describe() const
{
    std::vector<std::string> lines;
    lines.push_back(fmt::format(
        "data storage attachment {:02X}: select {:02X}, IOS 8 {:02X}, requests {:02X}, enabled {:02X}, level 1 {:02X}, "
        "line {}{}",
        address_, select_, ios8_, requests(), enabled_, levelOne_, (load_[0x6] & 0x01) != 0 ? "open" : "closed",
        timerRunning_ ? ", timer running" : timerFired_ ? ", timer fired" : ""));
    lines.push_back(fmt::format("  IOL 0 {:02X} (count {:02X}) 1 {:02X} 2 {:02X} 9 {:02X} A {:02X}; IOCL B {:02X} C {:02X} E {:02X}; "
                                "address LSR {:02X}",
                                banks_[selectedBuffer()].load[0], banks_[selectedBuffer()].block,
                                banks_[selectedBuffer()].load[1], banks_[selectedBuffer()].load[2], load_[0x9], load_[0xA], control_[0xB],
                                control_[0xC], control_[0xE], addressRegister()));
    for (int d = 0; d < kDevices; ++d) {
        if (!devices_[d]) continue;
        for (const std::string& l : devices_[d]->describe()) lines.push_back(fmt::format("  device {}: {}", d, l));
    }
    return lines;
}

}  // namespace sim36::processors::microcode
