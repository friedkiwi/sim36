// SVC 45, diskette data compression: the record format and the request
// contract decoded from the Advanced/36's NuCompress (DisketteCompression.h).
// Every vector here is built from the decoded rules; none comes from a
// diskette.
#include <doctest/doctest.h>

#include <algorithm>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "Devices/DeviceSet.h"
#include "Devices/DisketteCompression.h"
#include "Devices/VirtualDiskette.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/IControlStorageProcessor.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"

using namespace sim36;
using devices::CompressionIo;
using devices::DisketteCompression;
using devices::DisketteIoBlock;

namespace {

// A diskette and a disk in memory.  Diskette sequential sector 1 is byte 0
// of `floppy` (1024-byte sectors); disk sector 1 is byte 0 of `fixed`
// (256-byte sectors), as the disk IOB numbers them.
class MemoryIo : public CompressionIo {
public:
    std::vector<uint8_t> floppy;
    std::vector<uint8_t> fixed;
    uint8_t diskIob[32] = {};
    std::vector<std::string> log;
    // Answer this completion code for the next diskette request.
    int failNextDiskette = 0;

    int diskette(const DisketteRequest& r) override
    {
        const int sectors = (((r.countHigh & 0xFF) << 8) | (r.countLow & 0xFF)) + 1;
        log.push_back((r.command == DisketteCompression::kWriteData ? "W " : "R ") + std::to_string(r.sequentialSector) +
                      "+" + std::to_string(sectors) + (r.data == nullptr ? " iob-buffer" : ""));
        if (failNextDiskette != 0) {
            const int code = failNextDiskette;
            failNextDiskette = 0;
            return code;
        }
        const std::size_t at = static_cast<std::size_t>(r.sequentialSector - 1) * 1024;
        const std::size_t bytes = static_cast<std::size_t>(sectors) * 1024;
        if (r.data == nullptr || bytes > static_cast<std::size_t>(r.capacity)) return 1;
        if (floppy.size() < at + bytes) floppy.resize(at + bytes, 0);
        if (r.command == DisketteCompression::kWriteData) std::memcpy(floppy.data() + at, r.data, bytes);
        else std::memcpy(r.data, floppy.data() + at, bytes);
        return 0;
    }
    int disk(uint8_t* data, int capacity) override
    {
        const std::size_t sectors = static_cast<std::size_t>(field(DisketteCompression::kDiskOffCount) + 1);
        const std::size_t at = static_cast<std::size_t>(field(DisketteCompression::kDiskOffSector) - 1) * 256;
        const bool writing = diskIob[DisketteCompression::kDiskOffCommand] == DisketteCompression::kDiskWrite;
        log.push_back(std::string(writing ? "A2 " : "A1 ") + std::to_string(field(DisketteCompression::kDiskOffSector)) +
                      "+" + std::to_string(sectors));
        if (sectors * 256 > static_cast<std::size_t>(capacity)) return 0x44;
        if (fixed.size() < at + sectors * 256) fixed.resize(at + sectors * 256, 0);
        if (writing) std::memcpy(fixed.data() + at, data, sectors * 256);
        else std::memcpy(data, fixed.data() + at, sectors * 256);
        return 0x40;
    }
    int field(int off) const { return (diskIob[off] << 16) | (diskIob[off + 1] << 8) | diskIob[off + 2]; }
    int diskField24(int offset) override { return field(offset); }
    void setDiskField24(int offset, int value) override
    {
        diskIob[offset] = static_cast<uint8_t>((value >> 16) & 0xFF);
        diskIob[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
        diskIob[offset + 2] = static_cast<uint8_t>(value & 0xFF);
    }
    void setDiskByte(int offset, uint8_t value) override { diskIob[offset] = value; }
};

CompressionIo::DisketteRequest requestFor(int sequentialSector, int sectors, uint8_t flags)
{
    CompressionIo::DisketteRequest r;
    r.sequentialSector = sequentialSector;
    r.countHigh = ((sectors - 1) >> 8) & 0xFF;
    r.countLow = (sectors - 1) & 0xFF;
    r.flags = flags;
    return r;
}

// Compress `data` (whole 256-byte sectors from disk sector 1) to a file at
// diskette sequential sector 1, with no leading sector.
std::vector<uint8_t> compressAll(const std::vector<uint8_t>& data, MemoryIo* trace = nullptr)
{
    MemoryIo local;
    MemoryIo& io = trace != nullptr ? *trace : local;
    io.fixed = data;
    io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
    io.setDiskField24(DisketteCompression::kDiskOffCount, static_cast<int>(data.size() / 256) - 1);
    DisketteCompression c;
    auto r = requestFor(1, 1, DisketteCompression::kFlagValid | DisketteCompression::kFlagNoHeader);
    REQUIRE(c.compress(io, r) == 0);
    CHECK_FALSE(c.unfinished());
    return io.floppy;
}

// Expand a file of whole 1024-byte sectors at diskette sequential sector 1
// onto the disk from sector 1.
std::vector<uint8_t> expandAll(std::vector<uint8_t> stream, MemoryIo* trace = nullptr)
{
    MemoryIo local;
    MemoryIo& io = trace != nullptr ? *trace : local;
    stream.resize((stream.size() + 1023) / 1024 * 1024, 0);
    io.floppy = stream;
    io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
    DisketteCompression c;
    auto r = requestFor(1, static_cast<int>(stream.size() / 1024),
                        DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand);
    REQUIRE(c.decompress(io, r) == 0);
    return io.fixed;
}

std::vector<uint8_t> bytes(std::initializer_list<int> list)
{
    std::vector<uint8_t> v;
    for (int b : list) v.push_back(static_cast<uint8_t>(b));
    return v;
}

}  // namespace

TEST_CASE("SVC 45 compression: literals, blank runs and repeats, and the 63-byte budget near the end")
{
    // One disk sector: 'ABC', ten blanks, five '*', 'XY', then zeros.
    std::vector<uint8_t> sector(256, 0x00);
    const auto head = bytes({0xC1, 0xC2, 0xC3, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x5C, 0x5C,
                             0x5C, 0x5C, 0x5C, 0xE7, 0xE8});
    std::copy(head.begin(), head.end(), sector.begin());

    const auto file = compressAll(sector);
    // The literal stops where a run of three begins; blanks need no byte;
    // a run is at most 63; within 63 bytes of the end of the piece the
    // budget starts above 0 (209 - 193 = 16), so the last run is 47.
    const auto expected = bytes({0x03, 0xC1, 0xC2, 0xC3,   // literal ABC
                                 0x8A,                     // ten blanks
                                 0xC5, 0x5C,               // five '*'
                                 0x02, 0xE7, 0xE8,         // literal XY
                                 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00,   // 3 x 63 zeros
                                 0xEF, 0x00});             // 47 zeros
    REQUIRE(file.size() == 1024);   // the last piece's partial sector, padded
    CHECK(std::vector<uint8_t>(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(expected.size())) == expected);
    for (std::size_t i = expected.size(); i < file.size(); ++i) CHECK(file[i] == 0x00);

    CHECK(expandAll(file) == sector);
}

TEST_CASE("SVC 45 compression: a literal keeps a run of three it has no budget left to stop for")
{
    // 61 distinct bytes, then three equal ones: after the 61st byte the
    // literal may no longer stop for a run (budget < 61 fails), so it goes
    // on to 63 bytes and takes two of the three; the third starts the next
    // literal.
    std::vector<uint8_t> sector(256, 0);
    for (int i = 0; i < 61; ++i) sector[static_cast<std::size_t>(i)] = static_cast<uint8_t>(0x81 + i);
    sector[61] = sector[62] = sector[63] = 0xF7;
    for (int i = 64; i < 256; ++i) sector[static_cast<std::size_t>(i)] = static_cast<uint8_t>(i);   // no runs
    const auto file = compressAll(sector);
    CHECK(file[0] == 63);
    CHECK(file[61] == 0x81 + 60);
    CHECK(file[62] == 0xF7);
    CHECK(file[63] == 0xF7);
    CHECK(file[64] == 63);   // the next literal starts with the third F7
    CHECK(file[65] == 0xF7);
    CHECK(file[66] == 64);
    CHECK(expandAll(file) == sector);
}

TEST_CASE("SVC 45 expansion: the 01 record and its last-byte rule")
{
    // 01nnnnnn copies the one byte after it; n is not read.
    auto stream = bytes({0x7F, 0xC1, 0xFF, 0x5C, 0xBF, 0xBF, 0xBF, 0x03, 0xF1, 0xF2, 0xF3});
    auto disk = expandAll(stream);
    REQUIRE(disk.size() == 256);
    CHECK(disk[0] == 0xC1);
    for (int i = 1; i < 64; ++i) CHECK(disk[static_cast<std::size_t>(i)] == 0x5C);
    for (int i = 64; i < 253; ++i) CHECK(disk[static_cast<std::size_t>(i)] == 0x40);
    CHECK(disk[253] == 0xF1);
    CHECK(disk[255] == 0xF3);

    // When the copied byte is the next to last of the piece, the last byte
    // is copied too instead of being read as a control byte.  Here the
    // piece is one 1024-byte sector: 01 at 1022, its byte at 1023, and 22
    // at 1024 would otherwise be a 34-byte literal.
    std::vector<uint8_t> piece(1024, 0x00);   // 00: an empty literal
    const auto lead = bytes({0xBF, 0xBF, 0xBF, 0xBF, 0x02, 0xAA, 0xBB});   // 252 blanks + AA BB
    std::copy(lead.begin(), lead.end(), piece.begin());
    piece[1021] = 0x41;
    piece[1022] = 0x11;
    piece[1023] = 0x22;
    disk = expandAll(piece);
    REQUIRE(disk.size() == 256);
    CHECK(disk[252] == 0xAA);
    CHECK(disk[253] == 0xBB);
    CHECK(disk[254] == 0x11);
    CHECK(disk[255] == 0x22);
}

TEST_CASE("SVC 45 round trip: many pieces, tracks and flushes")
{
    // 300 disk sectors of text-like data: words, blank padding, repeated
    // fill and noise.  Compression reads 32 sectors at a time; expansion
    // reads the diskette a track at a time and writes the disk every 0x8000
    // bytes and at the end.
    std::mt19937 rng(36);
    std::vector<uint8_t> data;
    while (data.size() < 300 * 256) {
        const int kind = static_cast<int>(rng() % 4);
        const int n = 1 + static_cast<int>(rng() % 90);
        for (int i = 0; i < n; ++i) {
            uint8_t b = 0;
            if (kind == 0) b = 0x40;
            else if (kind == 1) b = 0xF0;
            else b = static_cast<uint8_t>(0xC1 + rng() % 9);
            data.push_back(b);
        }
    }
    data.resize(300 * 256);

    MemoryIo out;
    const auto file = compressAll(data, &out);
    CHECK(file.size() % 1024 == 0);
    CHECK(file.size() < data.size());
    // 300 sectors: nine pieces of 32 and a last one of 12.
    int reads = 0;
    for (const auto& line : out.log) reads += line.rfind("A1 ", 0) == 0 ? 1 : 0;
    CHECK(reads == 10);
    CHECK(out.log.front() == "A1 1+32");
    CHECK(out.log.back().rfind("W ", 0) == 0);

    MemoryIo in;
    CHECK(expandAll(file, &in) == data);
    // The first diskette read is the rest of the first track.
    CHECK(in.log.front() == "R 1+8");
}

TEST_CASE("SVC 45 expansion: an incomplete record is carried to the next request")
{
    // Two disk sectors written as two SVC 45 requests of one diskette
    // sector each.  The first ends in a literal whose bytes are on the next
    // sector, so its state stays (NuCompress+40 = DA) and the next request
    // goes on with it.
    std::vector<uint8_t> sector1(1024, 0x00), sector2(1024, 0x00);
    sector1[0] = 0xBF;   // 63 blanks
    sector1[1] = 0xBF;
    sector1[2] = 0xBF;
    sector1[3] = 0xBF;   // 252
    sector1[1022] = 0x08;   // a literal of 8, of which one byte is here
    sector1[1023] = 0xD1;
    for (int i = 0; i < 7; ++i) sector2[static_cast<std::size_t>(i)] = static_cast<uint8_t>(0xD2 + i);
    sector2[7] = 0xBF;   // 4 x 63 = 252 more blanks: 512 bytes in all
    sector2[8] = 0xBF;
    sector2[9] = 0xBF;
    sector2[10] = 0xBF;

    MemoryIo io;
    io.floppy = sector1;
    io.floppy.insert(io.floppy.end(), sector2.begin(), sector2.end());
    io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
    DisketteCompression c;
    auto first = requestFor(1, 1, DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand);
    CHECK(c.decompress(io, first) == 0);
    CHECK(c.unfinished());
    // 252 blanks are short of a sector: nothing written yet.
    CHECK(io.fixed.empty());
    CHECK(io.field(DisketteCompression::kDiskOffSector) == 1);

    auto second = requestFor(2, 1, DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand);
    CHECK(c.decompress(io, second) == 0);
    CHECK_FALSE(c.unfinished());
    REQUIRE(io.fixed.size() == 512);
    for (int i = 0; i < 252; ++i) CHECK(io.fixed[static_cast<std::size_t>(i)] == 0x40);
    for (int i = 0; i < 8; ++i) CHECK(io.fixed[static_cast<std::size_t>(252 + i)] == 0xD1 + i);
    for (int i = 260; i < 512; ++i) CHECK(io.fixed[static_cast<std::size_t>(i)] == 0x40);
    // The disk IOB names the sector after the last one written.
    CHECK(io.field(DisketteCompression::kDiskOffSector) == 3);
    CHECK(io.diskIob[DisketteCompression::kDiskOffCommand] == DisketteCompression::kDiskWrite);
    CHECK(io.diskIob[DisketteCompression::kDiskOffStatus] == 0x40);
}

TEST_CASE("SVC 45 compression: the leading sector, a diskette error, and a full diskette")
{
    std::vector<uint8_t> data(2 * 256, 0xC1);
    {
        // iob+08 bit 08 off: the IOB's own buffer goes first, as one sector
        // at the request's sector, and the file follows it.
        MemoryIo io;
        io.fixed = data;
        io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
        io.setDiskField24(DisketteCompression::kDiskOffCount, 1);
        DisketteCompression c;
        auto r = requestFor(10, 1, DisketteCompression::kFlagValid);
        // The memory diskette refuses the IOB buffer (data == nullptr): the
        // driver's code comes back as the result.
        CHECK(c.compress(io, r) == 1);
        REQUIRE(io.log.size() == 1);
        CHECK(io.log[0] == "W 10+1 iob-buffer");
    }
    {
        // A diskette error on the data write: its code is the result.
        MemoryIo io;
        io.fixed = data;
        io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
        io.setDiskField24(DisketteCompression::kDiskOffCount, 1);
        io.failNextDiskette = 0;
        DisketteCompression c;
        auto r = requestFor(10, 1, DisketteCompression::kFlagValid | DisketteCompression::kFlagNoHeader);
        io.failNextDiskette = 3;
        CHECK(c.compress(io, r) == 3);
    }
    {
        // Output that does not fit before sequential sector 1184: the
        // sectors that fit are written, the disk IOB is left naming what is
        // still to be read, and the request answers 42.
        std::mt19937 rng(5);
        std::vector<uint8_t> noise(64 * 256);
        for (auto& b : noise) b = static_cast<uint8_t>(rng());
        MemoryIo io;
        io.fixed = noise;
        io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
        io.setDiskField24(DisketteCompression::kDiskOffCount, 63);
        DisketteCompression c;
        auto r = requestFor(1180, 1, DisketteCompression::kFlagValid | DisketteCompression::kFlagNoHeader);
        CHECK(c.compress(io, r) == DisketteCompression::kEndOfVolume);
        CHECK(c.unfinished());
        CHECK(io.log[1] == "W 1180+5");
        CHECK(io.field(DisketteCompression::kDiskOffSector) == 33);
        CHECK(io.field(DisketteCompression::kDiskOffCount) == 31);
    }
}

TEST_CASE("SVC 45 state survives a checkpoint")
{
    std::vector<uint8_t> sector1(1024, 0x00);
    sector1[0] = 0xBF;
    sector1[1023] = 0x05;   // an incomplete literal
    MemoryIo io;
    io.floppy = sector1;
    io.setDiskField24(DisketteCompression::kDiskOffSector, 1);
    DisketteCompression c;
    auto r = requestFor(1, 1, DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand);
    REQUIRE(c.decompress(io, r) == 0);
    REQUIRE(c.unfinished());
    DisketteCompression back;
    REQUIRE(DisketteCompression::deserialize(c.serialize(), back));
    CHECK(back.unfinished());
    CHECK(back.serialize() == c.serialize());
    CHECK(static_cast<int>(c.serialize().size()) == DisketteCompression::kStateBytes);
    CHECK_FALSE(DisketteCompression::deserialize(std::vector<uint8_t>(10, 0), back));
}

namespace {

// A blank 5 1/4-inch 2D diskette with 1024-byte data sectors, formatted,
// with a VOL1 label: the layout of the SSP 5.1 media.
struct DisketteImage
{
    std::filesystem::path path;
    explicit DisketteImage(const std::string& tag)
    {
        path = std::filesystem::current_path() / ("sim36-svc45-" + tag + "-" + std::to_string(std::random_device{}()) + ".img");
        std::vector<uint8_t> img(1258496, 0x00);
        std::fill(img.begin(), img.begin() + 2 * 26 * 256, 0x40);
        const uint8_t vol1[] = {0xE5, 0xD6, 0xD3, 0xF1};
        std::memcpy(img.data() + 6 * 256, vol1, 4);
        img[6 * 256 + 75] = 0xF3;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }
    DisketteImage(const DisketteImage&) = delete;
    DisketteImage& operator=(const DisketteImage&) = delete;
    ~DisketteImage()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

struct DiskImage
{
    std::filesystem::path path;
    explicit DiskImage(int sectors)
    {
        path = std::filesystem::current_path() / ("sim36-svc45-disk-" + std::to_string(std::random_device{}()) + ".img");
        std::vector<uint8_t> bytes(static_cast<std::size_t>(sectors) * 256, 0);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    DiskImage(const DiskImage&) = delete;
    DiskImage& operator=(const DiskImage&) = delete;
    ~DiskImage()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

// A machine with a writable disk and a diskette in the drive, issuing SVC 45
// the way SSP's restore does: a diskette IOB with command D1, modifier 8B
// (sequential sectors of 1024 bytes) and its chain field naming a disk IOB.
struct Rig
{
    DisketteImage floppy{"floppy"};
    DiskImage volume{512};
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadWrite};
    devices::DeviceSet devices{state, disk, trace};
    static constexpr int iob = 0x1000;
    static constexpr int diskIob = 0x1100;
    static constexpr int buffer = 0x2000;

    explicit Rig(bool readOnly = false)
    {
        std::string why;
        auto medium = storage::DisketteBackend::open(floppy.path.string(), readOnly, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        devices.diskette.insert(std::move(medium));
    }

    int svc45(uint8_t flags, int sequentialSector, int sectors, int diskSector, int diskSectors = 1)
    {
        for (int i = 0; i < 0x29; ++i) state.writeByte(iob + i, 0);
        for (int i = 0; i < 0x30; ++i) state.writeByte(diskIob + i, 0);
        state.writeByte(iob + 0x08, flags);
        state.writeByte(iob + DisketteIoBlock::kOffCommand, DisketteCompression::kReadData);
        state.writeByte(iob + DisketteIoBlock::kOffCommandModifier, 0x8B);
        state.writeAddr24(iob + DisketteIoBlock::kOffDataBuffer, buffer);
        state.writeHalf(iob + DisketteIoBlock::kOffSequentialSectorCount, static_cast<uint16_t>(sectors - 1));
        state.writeAddr24(iob + DisketteIoBlock::kOffChain, diskIob);
        state.writeHalf(iob + DisketteIoBlock::kOffSequentialSector, static_cast<uint16_t>(sequentialSector));
        state.writeAddr24(diskIob + DisketteCompression::kDiskOffSector, diskSector);
        state.writeAddr24(diskIob + DisketteCompression::kDiskOffCount, diskSectors - 1);
        // The request block: XR1 names the IOB, real.
        const int rb = 0x3000;
        for (int i = 0; i < 0x40; ++i) state.writeByte(rb + i, 0);
        processors::controlstorage::RequestBlock::writeXr1(state, rb, iob);
        processors::controlstorage::SvcRequest req;
        req.r = 0x45;
        req.requestBlock = rb;
        REQUIRE(devices.deviceSvc(req));
        return state.readByte(iob + 6);
    }
};

}  // namespace

TEST_CASE("SVC 45 through the device set: compress a disk file to the diskette and restore it")
{
    Rig rig;
    // Disk sectors 11..14 (1-based): a record layout with blank padding.
    std::vector<uint8_t> original(4 * 256, 0x40);
    for (int rec = 0; rec < 8; ++rec) {
        const std::string text = "RECORD " + std::to_string(rec);
        for (std::size_t i = 0; i < text.size(); ++i)
            original[static_cast<std::size_t>(rec * 128) + i] = static_cast<uint8_t>(0xC1 + (text[i] % 9));
    }
    for (int s = 0; s < 4; ++s) REQUIRE(rig.disk.writeSector(10 + s, original.data() + s * 256));

    // The SAVE side: the IOB's own buffer is the file's first sector.
    for (int i = 0; i < 1024; ++i) rig.state.writeByte(Rig::buffer + i, static_cast<uint8_t>(i & 0xFF));
    CHECK(rig.svc45(DisketteCompression::kFlagValid, 1, 1, 11, 4) == 0x40);
    // Sequential sector 1 = C1 H0 R1: the leading sector, then the data.
    std::vector<uint8_t> rec;
    REQUIRE(rig.devices.diskette.medium()->readRecord(1, 0, 1, rec));
    CHECK(rec[0] == 0x00);
    CHECK(rec[255] == 0xFF);
    REQUIRE(rig.devices.diskette.medium()->readRecord(1, 0, 2, rec));
    CHECK((rec[0] & 0xC0) == 0x00);   // a literal: "RECORD"
    // The diskette IOB carries the driver's completion fields of the last
    // write: the sequential sector after it, residual FF.
    CHECK(rig.state.readHalf(Rig::iob + DisketteIoBlock::kOffNextSequentialSector) == 3);
    CHECK(rig.state.readByte(Rig::iob + DisketteIoBlock::kOffResidualSectorCount) == 0xFF);

    // Clear the disk and restore: expand sequential sector 2 onto sectors
    // 21..24.
    CHECK(rig.svc45(DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand, 2, 1, 21) == 0x40);
    std::vector<uint8_t> back(4 * 256);
    for (int s = 0; s < 4; ++s) REQUIRE(rig.disk.readSector(20 + s, back.data() + s * 256));
    CHECK(back == original);
    // The disk IOB: command A2, the last write's count, the next sector,
    // status 40 stored but nothing posted through it.
    CHECK(rig.state.readByte(Rig::diskIob + 10) == DisketteCompression::kDiskWrite);
    CHECK(rig.state.readAddr24(Rig::diskIob + DisketteCompression::kDiskOffSector) == 25);
    CHECK(rig.state.readByte(Rig::diskIob + 6) == 0x40);
    // nurdback leaves the request's count and sector in the IOB; the
    // command stays the caller's.
    CHECK(rig.state.readByte(Rig::iob + DisketteIoBlock::kOffCommand) == DisketteCompression::kReadData);
    CHECK(rig.state.readHalf(Rig::iob + DisketteIoBlock::kOffSequentialSector) == 2);
    CHECK(rig.devices.compressionRequests() == 2);
    CHECK(rig.devices.captureCompression().empty());
}

TEST_CASE("SVC 45 through the device set: compressing to a write-protected diskette completes 45")
{
    // The assist's diskette write goes through the same driver, which
    // answers 45 for a protected diskette; the assist ends the request with
    // that code (NuCompress::compress, ffffffffc184ad80..ad88), and the
    // machine does not stop.
    Rig rig(true);
    std::vector<uint8_t> sector(256, 0xC1);
    for (int s = 0; s < 4; ++s) REQUIRE(rig.disk.writeSector(10 + s, sector.data()));
    for (int i = 0; i < 1024; ++i) rig.state.writeByte(Rig::buffer + i, static_cast<uint8_t>(i & 0xFF));
    CHECK(rig.svc45(DisketteCompression::kFlagValid, 1, 1, 11, 4) == 0x45);
    CHECK(rig.devices.diskette.protectedWrites() >= 1);
    std::vector<uint8_t> rec;
    REQUIRE(rig.devices.diskette.medium()->readRecord(1, 0, 1, rec));
    CHECK(std::all_of(rec.begin(), rec.end(), [](uint8_t b) { return b == 0x00; }));
    // Restoring from it still works: expansion only reads.
    CHECK(rig.svc45(DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand, 1, 1, 21) != 0x45);
}

TEST_CASE("SVC 45 through the device set: iob+08 bit 02 off answers 41; an empty drive answers 43")
{
    Rig rig;
    CHECK(rig.svc45(DisketteCompression::kFlagExpand, 1, 1, 1) == 0x41);
    CHECK(rig.devices.compressionRequests() == 1);
    rig.devices.diskette.eject();
    CHECK(rig.svc45(DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand, 1, 1, 1) == 0x43);
}

TEST_CASE("SVC 45 through the device set: an unfinished request goes on after a checkpoint")
{
    // Diskette sequential sector 1 ends inside a literal of 8 that sector 2
    // finishes: the first request leaves its state, a checkpoint carries it
    // to a second machine, and the second request there completes the file.
    std::vector<uint8_t> sector1(1024, 0x00), sector2(1024, 0x00);
    for (int i = 0; i < 4; ++i) sector1[static_cast<std::size_t>(i)] = 0xBF;   // 252 blanks
    sector1[1022] = 0x08;
    sector1[1023] = 0xD1;
    for (int i = 0; i < 7; ++i) sector2[static_cast<std::size_t>(i)] = static_cast<uint8_t>(0xD2 + i);
    for (int i = 7; i < 11; ++i) sector2[static_cast<std::size_t>(i)] = 0xBF;   // 252 blanks

    Rig first;
    // Sequential sectors 1 and 2 are C1 H0 R1 and R2.
    std::string why;
    REQUIRE(first.devices.diskette.medium()->writeRecord(1, 0, 1, sector1.data(), 1024, why));
    REQUIRE(first.devices.diskette.medium()->writeRecord(1, 0, 2, sector2.data(), 1024, why));
    CHECK(first.svc45(DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand, 1, 1, 1) == 0x40);
    const auto saved = first.devices.capturePendingCheckpoint();
    CHECK(static_cast<int>(saved.diskCompression.size()) == DisketteCompression::kStateBytes);

    Rig second;
    REQUIRE(second.devices.diskette.medium()->writeRecord(1, 0, 2, sector2.data(), 1024, why));
    std::string failure;
    REQUIRE(second.devices.restorePendingCheckpoint(saved, failure));
    // The disk IOB as the first request left it: nothing written yet, so
    // still sector 1.
    CHECK(second.svc45(DisketteCompression::kFlagValid | DisketteCompression::kFlagExpand, 2, 1, 1) == 0x40);
    CHECK(second.devices.captureCompression().empty());
    std::vector<uint8_t> back(512);
    REQUIRE(second.disk.readSector(0, back.data()));
    REQUIRE(second.disk.readSector(1, back.data() + 256));
    for (int i = 0; i < 252; ++i) CHECK(back[static_cast<std::size_t>(i)] == 0x40);
    for (int i = 0; i < 8; ++i) CHECK(back[static_cast<std::size_t>(252 + i)] == 0xD1 + i);
    for (int i = 260; i < 512; ++i) CHECK(back[static_cast<std::size_t>(i)] == 0x40);

    // A malformed state is refused.
    auto broken = saved;
    broken.diskCompression.resize(12);
    CHECK_FALSE(second.devices.restorePendingCheckpoint(broken, failure));
}
