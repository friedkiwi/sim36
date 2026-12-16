// SVC 45, Diskette Data Compression (SA21-9436 3-138): the machine moves a
// run of fixed-disk sectors to a diskette file, compressing it on the way,
// or restores such a file to the disk, expanding it.  XR1 is a real diskette
// IOB whose chain field (+0x15..0x17) is the real address of a disk IOB.
//
// This is the Advanced/36's own implementation, decoded from V4R4 SLIC:
// NuEmul::nusvc's R = 45 arm (ffffffffc18e4670) calls nurdcompress
// (ffffffffc18a9f90), which keeps one NuCompress per machine (NuEmul+208)
// and schedules a NuCompIoAction on it (ffffffffc183f6b0..ffffffffc183fc4c).
// That action copies the diskette IOB into a NuDsktIoAction (nurdsetup,
// ffffffffc186f210) and calls NuCompress::decompress (ffffffffc184a360) when
// iob+08 bit 0x04 is set, NuCompress::compress (ffffffffc184ace0) when it is
// clear.  The two drive the diskette through the ordinary diskette driver
// (NuDsktIoAction::compressSvc ffffffffc186ebc0, then nurdback ffffffffc186efe0)
// and the disk through NuDiskIo::execute (ffffffffc1810c80) on the chained
// disk IOB.  NuCompress::bigger (ffffffffc184a710) expands, NuCompress::smaller
// (ffffffffc184b230) compresses, dasdread / dasdwrite (ffffffffc184b040 /
// ffffffffc184ab90) are the disk legs.
//
// THE FORMAT.  A compressed file is a stream of records, each one control
// byte and what it names; the two high bits are the kind and the low six a
// count n:
//   00nnnnnn  n bytes follow and are copied as they are (n = 0: nothing).
//   10nnnnnn  n EBCDIC blanks (x'40'); nothing follows.
//   11nnnnnn  one byte follows; it is repeated n times.
//   01nnnnnn  one byte follows and is copied once; n is not read.
// The compressor never writes 01 and writes a run only for three or more
// equal bytes.  The output is written in 1024-byte diskette sectors; the
// last one is padded with x'00', which the expander reads as empty literals.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sim36::devices {

// What the compression assist asks of the devices.  One request at a time,
// on the caller's own diskette and disk IOBs.
class CompressionIo {
public:
    virtual ~CompressionIo() = default;

    // A diskette request as NuDsktIoAction hands it to the driver: the
    // action's copy of the diskette IOB with its command, sequential sector
    // and count replaced, and its data address pointing either at one of the
    // assist's own buffers or (data == nullptr) at the IOB's own data buffer
    // (+0x0D), which nurdsetup resolved.  The device's completion fields are
    // copied back into the IOB afterwards (nurdback).  Returns the driver's
    // completion code, 0 for success.
    struct DisketteRequest {
        int command = 0;
        int sequentialSector = 0;   // NuDsktIoAction+182, iob+0x1E..0x1F
        int countHigh = 0;          // +169, iob+0x11
        int countLow = 0;           // +170, iob+0x12: sectors - 1
        uint8_t flags = 0;          // +164, iob+0x08
        uint8_t* data = nullptr;
        int capacity = 0;
    };
    virtual int diskette(const DisketteRequest& request) = 0;

    // NuDiskIo::execute(diskIob, buffer, 0): the disk IOB's own command,
    // count and sector, with `data` in place of its data address.  Returns
    // the status byte, 0x40 for success.
    virtual int disk(uint8_t* data, int capacity) = 0;

    // The chained disk IOB's fields, by offset.
    virtual int diskField24(int offset) = 0;
    virtual void setDiskField24(int offset, int value) = 0;
    virtual void setDiskByte(int offset, uint8_t value) = 0;
};

// NuCompress: the state one machine keeps for the assist.  It lives from
// one SVC 45 to the next only while a request is unfinished (the marker
// below); otherwise NuCompIoAction::whenDone deletes it (ffffffffc183f700)
// and the next request starts from a fresh one.
class DisketteCompression {
public:
    // NuCompress's two buffers (constructor ffffffffc184bb60): 8256 bytes
    // for the side being read in 8 KB pieces, 0x8040 for the other.
    static constexpr int kSmallBuffer = 8256;
    static constexpr int kLargeBuffer = 0x8040;
    // Slack past each buffer's nominal size (see small_), and the size of
    // serialize()'s record: 19 fields and both buffers.
    static constexpr int kSlack = 8;
    static constexpr int kStateBytes = 19 * 4 + kSmallBuffer + kSlack + kLargeBuffer + kSlack;
    // The expander writes the disk whenever 0x8000 bytes are waiting.
    static constexpr int kFlushBytes = 0x8000;
    // The compressor reads the disk 32 sectors (8 KB) at a time and clears
    // 8328 bytes of output ahead of each piece: the most 8 KB can become.
    static constexpr int kDiskSectorsPerPiece = 32;
    static constexpr int kClearAhead = 8328;
    static constexpr int kDiskSectorBytes = 256;
    static constexpr int kDisketteSectorBytes = 1024;
    // The last sequential sector the assist writes, the driver's own 1184.
    static constexpr int kLastSequentialSector = 1184;
    // NuCompress+40: an unfinished request, carried to the next SVC 45.
    static constexpr uint8_t kUnfinished = 0xDA;
    // The completion the assist answers when the diskette is full and the
    // request goes on on the next one: 42, end of volume.
    static constexpr int kEndOfVolume = 0x42;
    // The commands it issues: diskette read data / write data, disk read /
    // write.
    static constexpr int kReadData = 0xD1, kWriteData = 0xD5;
    static constexpr int kDiskRead = 0xA1, kDiskWrite = 0xA2;
    // Disk IOB fields NuCompress reads and writes.
    static constexpr int kDiskOffStatus = 6, kDiskOffCommand = 10, kDiskOffCount = 16, kDiskOffSector = 19;
    // iob+08: bit 0x02 must be on; 0x04 selects expansion; 0x08 suppresses
    // the compressor's leading write of the IOB's own buffer.
    static constexpr uint8_t kFlagValid = 0x02, kFlagExpand = 0x04, kFlagNoHeader = 0x08;

    DisketteCompression();

    // One SVC 45.  `request` is the NuDsktIoAction copy of the diskette
    // IOB; its data address starts as the IOB's own buffer.  Returns the
    // value NuCompIoAction posts (its low byte is the completion code).
    int decompress(CompressionIo& io, CompressionIo::DisketteRequest& request);
    int compress(CompressionIo& io, CompressionIo::DisketteRequest& request);

    // Whether this state must survive to the next request.
    bool unfinished() const { return state_ == kUnfinished; }

    // The whole object, so a checkpoint can carry an unfinished request.
    std::vector<uint8_t> serialize() const;
    static bool deserialize(const std::vector<uint8_t>& bytes, DisketteCompression& out);

private:
    enum class Mode : int { None = 0, Last = 1, Middle = 2, Done = 3 };

    int bigger(CompressionIo& io);
    int smaller(CompressionIo& io, CompressionIo::DisketteRequest& request);
    int dasdRead(CompressionIo& io);
    int dasdWrite(CompressionIo& io);
    void scan();
    int disketteWrite(CompressionIo& io, CompressionIo::DisketteRequest& request, int countMinusOne);
    void keepCarry();

    // +72 and +80: the two buffers.  Which one is read in pieces depends on
    // the direction: expansion reads the diskette into small_, compression
    // reads the disk into it.  Both carry eight bytes of zero slack: the
    // expander's 01 record looks two bytes past its control byte without a
    // bound (ffffffffc184a9dc), which can reach one byte past the buffer.
    std::vector<uint8_t> small_;
    std::vector<uint8_t> large_;
    uint8_t state_ = 0;      // +40
    int inPos_ = 0;          // +184 - +72
    int outPos_ = 0;         // +192 - +80
    int length_ = 0;         // +90, 16 bits
    int index_ = 0;          // +152
    int budget_ = 0;         // +160
    int count_ = 0;          // +122, 8 bits
    int fill_ = 0;           // +168
    int outLength_ = 0;      // +118, 16 bits
    int carry_ = 0;          // +116, 16 bits
    int chunk_ = 0;          // +108, 8 bits
    int sector_ = 0;         // +104
    int remaining_ = 0;      // +100
    int end_ = 0;            // +98, 16 bits
    int pending_ = 0;        // +136
    int result_ = 0;         // +128
    int written_ = 0;        // +144
    Mode mode_ = Mode::None; // +224
    // Where the next diskette write of an unfinished request would start in
    // large_, as smaller() records it in the (then discarded) request.
    int resumeAt_ = -1;
};

}  // namespace sim36::devices
