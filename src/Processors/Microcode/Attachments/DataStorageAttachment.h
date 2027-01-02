// The data storage attachment (DSA) of the microcode CSP's channel: one card
// at A0 or B0 that serves the storage devices behind it by device number,
// with one command set whatever the device (DK-10..DK-20).  On a base 5362
// the attachment at B0 is DSA 1: the diskette is its device 6, the fixed
// disk its device 1 (DT-10a, DK-F1).
//
// The card's own parts:
//   - the select byte (IOCL 0 / IOCS 0): device in bits E0, the device's
//     register in bits 1F; IOCL 1 / IOCS 1 write and read that register;
//   - the block counters and latches (IOL 1, 2, 9, A read back by IOS;
//     IOS 0 is IOL 0 counted down by the blocks a device moves, IOS 1 and 2
//     IOL 1 and 2 by its bytes, down to 7F; IOS 3 =
//     IOL 0 & 07), the buffer control (IOL 8), its status (IOS 8:
//     80 DMA check, 10 device end, 08 channel end);
//   - two buffers of their own (IOCL B selects one), each with its own
//     counters, mode (IOL 9) and device (IOCL 4), a buffer to storage move
//     (IOL 8 40) and a byte serializer to a device (IOL 8 20).  A transfer
//     is IOL 0 whole 128-byte blocks after a first block of IOL 1 + 1 bytes
//     on the system side, IOL 2 + 1 on the device side; the first block
//     ends at the buffer's first 128-byte boundary, so the two sides start
//     IOL 1 - IOL 2 bytes apart (section 18.11);
//   - the diagnostic strobe (IOCL F, a bit per device): one byte from the
//     serializer of a buffer in write mode (IOL 9 04) whose device is
//     strobed to that of a buffer in read mode whose device is strobed, the
//     device bus wrapped (section 18.11);
//   - cycle steal (DK-15, DK-16): the address register is the LSR the IOCL E
//     value names (34 by default); control storage with IOCL C 02, one word
//     address per 2 bytes, else main storage, one byte address per byte,
//     translated through I/O ATR group A0 with IOCL E 40, else E0 (SO-21);
//   - interrupts (DK-17, DK-G1): IOCL 8 dev << 5 | 01 enables a device, IOCS
//     8 shows each enabled device with a request (bit 80 >> dev), IOCL 9
//     dev << 5 | 01 routes that device to level 1, else to level 4; IOL 6 01
//     opens the line; IOL 3 resets the level's request latch; IOCL D loads
//     the diagnostic request register, a bit per device; IOL 7 01 resets the devices'
//     requests;
//   - the time-out timer (IOCL A 01 on, 00 off, DK-19): after 1.0 s
//     (ASSUMED) it raises device 0's request and IOCS B 80; IOCL 6 80 clears
//     both.  An IOCL A 01 while it runs starts it again (INFERRED).
//
// A device number with no device behind it keeps what its registers are
// written and reads it back (ASSUMED, the research model's), with a DPC
// parity check (IOCS B 20, reset by IOCL 6 08; INFERRED from the ROS's
// SRC 2120 test).  `trace disk`
// shows the card's commands and transfers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

// What a device's data path reaches on the attachment.
class StorageDataPath {
public:
    virtual ~StorageDataPath() = default;
    virtual uint64_t clockTime() const = 0;
    // The length the counters give a transfer on the system side: IOL 0
    // whole blocks of 128 bytes after a first block of (IOL 1 & 7F) + 1
    // bytes (DK-12, section 18.11).
    virtual std::size_t transferLength() const = 0;
    // Cycle steal at the address register, which moves on; each returns the
    // bytes moved.
    virtual std::size_t intoStorage(const uint8_t* data, std::size_t length) = 0;
    virtual std::size_t fromStorage(uint8_t* data, std::size_t length) = 0;
    // The transfer's end: device end and channel end (IOS 8 18).
    virtual void transferEnded() = 0;
    // One byte of the serializer (IOL 8 20) between the buffer and the
    // device: false when the serializer is not running.
    virtual bool serializerStrobe(bool toDevice, uint8_t& value) = 0;
    // A line for the event log, when it is on.
    virtual bool eventsOn() const = 0;
    virtual void event(const std::string& text) = 0;
    // A scan (IOL 9 bits 30): whether it is on, and whether a record of the
    // device's would satisfy it, judged as the transfer's end judges it but
    // changing nothing.  A device that reads record after record looking for
    // a hit asks before it moves each one (section 18.5).
    virtual bool scanning() const { return false; }
    virtual bool scanSatisfied(const uint8_t* data, std::size_t length) const
    {
        (void)data;
        (void)length;
        return false;
    }
};

// One storage device behind the attachment.
class StorageDevice {
public:
    // Its part of a checkpoint (CspArchive.h).  A device that has none refuses.
    virtual void checkpoint(CspArchive& a);
    virtual ~StorageDevice() = default;
    virtual uint8_t readRegister(uint8_t reg) = 0;
    virtual void writeRegister(uint8_t reg, uint8_t value) = 0;
    // The device's own request, before the attachment's enable and routing.
    virtual bool requestLine() = 0;
    // An I/O load to the attachment that the device acts on as well.
    virtual void attachmentLoad(uint8_t m, uint8_t value)
    {
        (void)m;
        (void)value;
    }
    // An I/O control load to the attachment (any but IOCL 1, the device's
    // own register), which the device may act on or note.
    virtual void attachmentControl(uint8_t m, uint8_t value)
    {
        (void)m;
        (void)value;
    }
    virtual void advance(uint64_t clockTime) { (void)clockTime; }
    // As CspAttachment::nextDue, for the device's state and request line.
    virtual uint64_t nextDue() const { return 0; }
    virtual std::vector<std::string> describe() { return {}; }
};

class DataStorageAttachment final : public CspAttachment, private StorageDataPath {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a) override;
    static constexpr int kDevices = 8;
    static constexpr int kDisketteDevice = 6;
    // The block the block counter counts (DK-12).
    static constexpr std::size_t kBlockBytes = 128;
    // The time-out timer, tenths of a nanosecond (DK-19, ASSUMED 1.0 s).
    static constexpr uint64_t kTimeoutTenthNanos = 10'000'000'000ULL;

    // `address`: A0 or B0.  SILSB answers 02 for A0, 01 for B0 (DK-17).
    explicit DataStorageAttachment(uint8_t address);
    ~DataStorageAttachment() override;

    // The device behind device number `number` (0-7).  The factory gets the
    // attachment's data path.
    using DeviceFactory = std::function<std::unique_ptr<StorageDevice>(StorageDataPath&)>;
    StorageDevice& addDevice(int number, const DeviceFactory& make);
    StorageDevice* device(int number) { return devices_[number & 7].get(); }
    uint8_t address() const { return address_; }

    // Where the event log goes; nothing is formatted while `on` says no.
    void setEventLog(std::function<bool()> on, std::function<void(const std::string&)> write)
    {
        logOn_ = std::move(on);
        log_ = std::move(write);
    }

    // CspAttachment
    bool answers(uint8_t device) const override { return device == address_; }
    void connect(CspChannelHost& host) override { host_ = &host; }
    void ioLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioSense(uint8_t device, uint8_t m) override;
    void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) override;
    uint8_t ioControlSense(uint8_t device, uint8_t m) override;
    bool ioCondition(uint8_t device, uint8_t m) override;
    void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) override;
    uint8_t interruptStatus(uint8_t interruptAddress) const override;
    void advance(uint64_t clockTime, uint64_t cspInstructions) override;
    // The time-out timer, or the first device that is due.
    uint64_t nextDue() const override;
    uint8_t interruptLines() const override;
    std::vector<std::string> describe() const override;

    // IOS 8.
    uint8_t bufferStatus() const { return ios8_; }
    // The selected buffer's bytes, from its first byte on the system side
    // (for tests and `show csp`).
    std::vector<uint8_t> bufferContents(int buffer) const;

private:
    // StorageDataPath
    uint64_t clockTime() const override;
    std::size_t transferLength() const override;
    std::size_t intoStorage(const uint8_t* data, std::size_t length) override;
    std::size_t fromStorage(uint8_t* data, std::size_t length) override;
    void transferEnded() override;
    // What a cycle steal goes by: IOCL C (control storage, direction) and
    // IOCL E (the address LSR, the I/O ATR group).
    struct Steal {
        uint8_t c = 0;
        uint8_t e = 0;
        bool toControlStorage() const { return (c & 0x02) != 0; }
        uint8_t atrGroup() const { return (e & 0x40) != 0 ? 0xA0 : 0xE0; }
        uint8_t addressRegister() const;
    };
    Steal steal() const { return {control_[0xC], control_[0xE]}; }
    // The cycle steal itself, counting nothing.
    std::size_t moveIntoStorage(const uint8_t* data, std::size_t length) { return moveIntoStorage(data, length, steal()); }
    std::size_t moveFromStorage(uint8_t* data, std::size_t length) { return moveFromStorage(data, length, steal()); }
    std::size_t moveIntoStorage(const uint8_t* data, std::size_t length, const Steal& how);
    std::size_t moveFromStorage(uint8_t* data, std::size_t length, const Steal& how);
    void countBlocks(std::size_t bytes);
    // A scan: IOL 9 bits 30 (kScanMask) on a device -> storage transfer.
    static constexpr uint8_t kScanMask = 0x30;
    bool scanning() const override { return (banks_[selectedBuffer()].mode & kScanMask) != 0; }
    bool scanSatisfied(const uint8_t* data, std::size_t length) const override;
    // A scan's result for the device's data: the compare's order (-1 data
    // low, 0 equal, 1 data high), whether IOL 9's condition holds, the
    // buffer offset (from the system side's first byte) of the delimiter
    // that ended the argument judged, and where that argument began.
    struct ScanOutcome {
        int order = 0;
        bool hit = false;
        std::size_t pointer = 0;
        std::size_t from = 0;
    };
    ScanOutcome judgeScan(int buffer, const uint8_t* data, std::size_t length) const;
    void finishScan(int buffer, const std::vector<uint8_t>& data);
    bool serializerStrobe(bool toDevice, uint8_t& value) override;
    bool eventsOn() const override { return logOn_ && logOn_(); }
    void event(const std::string& text) override;

    // Each device with a request, bit 0x80 >> device.
    uint8_t requests() const;
    uint8_t addressRegister() const { return steal().addressRegister(); }
    int selectedBuffer() const;
    void bufferTransfer();
    void diagnosticStrobe(uint8_t devices);
    void startSerializer(bool withStorage);
    bool strobeBuffer(int buffer, bool toDevice, uint8_t& value);
    void resetDevices();
    void note(const std::string& what);
    static uint8_t bit(int device) { return static_cast<uint8_t>(0x80 >> (device & 7)); }

    uint8_t address_;
    uint8_t silsbBit_;
    CspChannelHost* host_ = nullptr;
    std::array<std::unique_ptr<StorageDevice>, kDevices> devices_;
    // Registers of device numbers with nothing behind them.
    std::map<uint8_t, uint8_t> unattachedRegisters_;
    uint8_t select_ = 0;
    std::array<uint8_t, 16> load_{};      // IOL latches
    // The serializer of one buffer (IOL 8 20, and IOL 8 00 for the
    // diagnostic strobe): `next` counts the device side's bytes, from buffer
    // offset `origin`, up to `length`.  Started by IOL 8 00 it is a whole
    // transfer (`withStorage`): the buffer is loaded from storage before
    // its first byte goes out, or stored once its last byte is in, by the
    // cycle steal set up when it started (`how`; section 18.11).
    struct Serializer {
        bool running = false;
        std::size_t origin = 0;
        std::size_t next = 0;
        std::size_t length = 0;
        bool withStorage = false;
        bool loaded = false;
        Steal how;
        std::vector<uint8_t> taken;   // a scan's data (IOL 9 30)
    };
    // IOL 0-2 and the counters they load, IOL 9, IOCL 4 and the serializer,
    // one set per buffer, the one IOCL B selects (DK-E6; INFERRED, sections
    // 18.6 and 18.11): IOS 0 is IOL 0 counted down by the blocks moved, IOS
    // 1 and 2 IOL 1 and 2 by the bytes.
    struct Counters {
        std::array<uint8_t, 3> load{};
        uint8_t block = 0;
        // Whether blocks have moved since IOL 0 loaded the counter, and
        // whether the counter has gone past zero: a transfer started again
        // without IOL 0 continues from the counter.
        bool moved = false;
        bool exhausted = false;
        std::array<uint8_t, 2> bytes{};
        uint8_t mode = 0;     // IOL 9
        uint8_t device = 0;   // IOCL 4
        Serializer serializer;
        // Where the next storage -> buffer move puts its bytes, from the
        // system side's origin: IOL 8 60 sets it back, each move advances
        // it (INFERRED, section 18.5).
        uint64_t fill = 0;
        // The bytes the moves have put in since a write in step last took
        // them (section 18.5).
        uint64_t preload = 0;
        // Bytes of a repeated write given out so far; a device that asks
        // for its data a sector at a time goes on from there.
        uint64_t repeated = 0;
    };
    std::array<Counters, 3> banks_{};   // index 1 and 2, as the buffers
    Counters& bank() { return banks_[selectedBuffer()]; }
    // Where a side's first byte sits in a buffer: its first block ends at
    // offset 128 (section 18.11).
    static std::size_t systemOrigin(const Counters& c) { return kBlockBytes - 1 - (c.load[1] & 0x7F); }
    static std::size_t deviceOrigin(const Counters& c) { return kBlockBytes - 1 - (c.load[2] & 0x7F); }
    static std::size_t systemLength(const Counters& c)
    {
        return (c.load[1] & 0x7FU) + 1 + kBlockBytes * c.load[0];
    }
    static std::size_t deviceLength(const Counters& c)
    {
        return (c.load[2] & 0x7FU) + 1 + kBlockBytes * c.load[0];
    }
    std::array<uint8_t, 16> control_{};   // IOCL latches
    uint8_t ios8_ = 0x1C;
    uint8_t enabled_ = 0;      // by device, bit 0x80 >> device
    uint8_t levelOne_ = 0;     // routed to level 1
    uint8_t diagnostic_ = 0;   // IOCL D requests
    bool timerRunning_ = false;
    uint64_t timerStart_ = 0;
    bool timerFired_ = false;      // IOCS B 80
    bool timerRequest_ = false;    // device 0's request
    bool dpcParityCheck_ = false;  // IOCS B 20
    // The two buffers, 1 and 2 (index 0 unused).
    std::array<std::vector<uint8_t>, 3> buffers_;
    // The buffer whose serializer a device's strobe moves: the last one
    // started.
    int strobedBuffer_ = 1;
    struct Scan {
        std::vector<uint8_t> data;   // the device's bytes so far
        bool done = false;
        uint8_t pointer = 0;
    } scan_;
    std::function<bool()> logOn_;
    std::function<void(const std::string&)> log_;
};

}  // namespace sim36::processors::microcode
