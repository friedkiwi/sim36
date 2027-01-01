// D1 and the deleted-data address mark on the label cylinder.  D1 does not
// read a record that carries the mark (SA21-9243-4 8-8); the Advanced/36's
// driver ends such a read on the label cylinder with completion 44, end of
// track (the error-recovery read).  A flat image has no marks: on
// 8-inch media the record's leading EBCDIC 'D' is the mark.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "Devices/MediaSet.h"
#include "Devices/VirtualDiskette.h"
#include "Install/ImageDisk.h"
#include "Processors/Microcode/Attachments/DisketteMedium.h"
#include "Storage/DisketteBackend.h"

using namespace sim36;
using devices::DisketteIoBlock;
using storage::DisketteBackend;

namespace {

constexpr long long kEightInch2d1024 = 1255168;   // 26 x 128 + 26 x 256 + 76 x 2 x 8 x 1024
constexpr long long kFiveInch2d1024 = 1258496;    // 26 x 256 + 26 x 256 + 76 x 2 x 8 x 1024
constexpr uint8_t kD = 0xC4;
constexpr uint8_t kGarbage = 0x5C;

struct ImageFile
{
    std::filesystem::path path;

    explicit ImageFile(const std::vector<uint8_t>& bytes)
    {
        path = std::filesystem::current_path() /
               ("sim36-deleted-label-" + std::to_string(std::random_device{}()) + ".img");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    ImageFile(const ImageFile&) = delete;
    ImageFile& operator=(const ImageFile&) = delete;
    ~ImageFile()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

// The label cylinder of the Release 1 and 2 program diskettes: VOL1 in
// record 7, HDR1 labels in 8..15, deleted labels from 16 to the end of head
// 0 and on the whole of head 1.  Each head-1 record holds a 'D' and then the
// duplicator's leftovers, so its second 128 bytes are no label at all.
std::vector<uint8_t> releaseTwoLabels(int labelSectorBytes, long long length)
{
    std::vector<uint8_t> img(static_cast<std::size_t>(length), 0x00);
    const int head1 = 26 * labelSectorBytes;
    std::fill(img.begin(), img.begin() + head1 + 26 * 256, 0x40);
    const uint8_t vol1[] = {0xE5, 0xD6, 0xD3, 0xF1};
    std::copy(std::begin(vol1), std::end(vol1), img.begin() + 6 * labelSectorBytes);
    img[static_cast<std::size_t>(6 * labelSectorBytes + 75)] = 0xF3;   // 1024-byte data sectors
    const uint8_t hdr1[] = {0xC8, 0xC4, 0xD9, 0xF1};
    for (int r = 8; r <= 15; ++r)
        std::copy(std::begin(hdr1), std::end(hdr1), img.begin() + (r - 1) * labelSectorBytes);
    for (int r = 16; r <= 26; ++r) img[static_cast<std::size_t>((r - 1) * labelSectorBytes)] = kD;
    for (int r = 1; r <= 26; ++r) {
        const std::size_t at = static_cast<std::size_t>(head1 + (r - 1) * 256);
        img[at] = kD;
        std::fill(img.begin() + static_cast<std::ptrdiff_t>(at) + 128, img.begin() + static_cast<std::ptrdiff_t>(at) + 256,
                  kGarbage);
    }
    return img;
}

struct Drive
{
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    devices::VirtualDiskette diskette{state, trace};
    static constexpr int iob = 0x1000;
    static constexpr int buffer = 0x2000;

    explicit Drive(const ImageFile& image)
    {
        std::string why;
        auto medium = DisketteBackend::open(image.path.string(), true, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        diskette.insert(std::move(medium));
        for (int i = 0; i < 2048; ++i) state.writeByte(buffer + i, 0xEE);
    }

    // One CHRNX request as SSP's label reader (#CSVJ) issues it: modifier
    // 2C (head 0, FM) or AC (head 1, MFM).  Returns the completion byte.
    int read(int command, int h, int r, int n, int x)
    {
        for (int i = 0; i < 0x29; ++i) state.writeByte(iob + i, 0);
        state.writeByte(iob + DisketteIoBlock::kOffCommand, static_cast<uint8_t>(command));
        state.writeByte(iob + DisketteIoBlock::kOffCommandModifier, static_cast<uint8_t>(h == 0 ? 0x2C : 0xAC));
        state.writeByte(iob + DisketteIoBlock::kOffDataBuffer + 1, static_cast<uint8_t>(buffer >> 8));
        state.writeByte(iob + DisketteIoBlock::kOffDataBuffer + 2, static_cast<uint8_t>(buffer & 0xFF));
        state.writeByte(iob + DisketteIoBlock::kOffSides, static_cast<uint8_t>(DisketteIoBlock::kSidesTwo));
        state.writeByte(iob + DisketteIoBlock::kOffCylinder, 0);
        state.writeByte(iob + DisketteIoBlock::kOffHead, static_cast<uint8_t>(h));
        state.writeByte(iob + DisketteIoBlock::kOffRecord, static_cast<uint8_t>(r));
        state.writeByte(iob + DisketteIoBlock::kOffRecordLength, static_cast<uint8_t>(n));
        state.writeByte(iob + DisketteIoBlock::kOffRecordCount, static_cast<uint8_t>(x));
        diskette.execute(iob, 0);
        return state.readByte(iob + 6);
    }

    std::vector<int> next()
    {
        return {state.readByte(iob + DisketteIoBlock::kOffNextCylinder), state.readByte(iob + DisketteIoBlock::kOffNextHead),
                state.readByte(iob + DisketteIoBlock::kOffNextRecord)};
    }
    int residual() { return state.readByte(iob + DisketteIoBlock::kOffResidualSectorCount); }
    int at(int offset) { return state.readByte(buffer + offset); }
};

}  // namespace

TEST_CASE("diskette D1: a deleted label on head 0 ends the read 44 with the address of head 1")
{
    ImageFile file(releaseTwoLabels(128, kEightInch2d1024));
    Drive drive(file);

    CHECK(drive.diskette.drive().requests() == 0);
    // The live labels read as before.
    CHECK(drive.read(DisketteIoBlock::kCommandReadData, 0, 15, 0, 0) == 0x40);
    CHECK(drive.at(0) == 0xC8);
    CHECK(drive.next() == std::vector<int>{0, 0, 16});
    CHECK(drive.diskette.drive().requests() == 1);

    // Record 16 carries the mark: nothing is read, completion 44, the next
    // address is the first record of head 1 and the residual is X less the
    // 11 records to the end of the track.
    for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, 0xEE);
    CHECK(drive.read(DisketteIoBlock::kCommandReadData, 0, 16, 0, 0) == 0x44);
    CHECK(drive.at(0) == 0xEE);
    CHECK(drive.next() == std::vector<int>{0, 1, 1});
    CHECK(drive.residual() == 0xF5);
}

TEST_CASE("diskette D1: head 1 of a Release 2 diskette is deleted, so its leftover bytes are never read (SYS-2038)")
{
    // CNFIGSSP's label reader takes the 256-byte head-1 record as two
    // labels.  Read as data, the second half was neither a deleted label nor
    // an HDR1, and SSP refused the diskette with SYS-2038 'Incorrect
    // diskette vol label for this system'.
    ImageFile file(releaseTwoLabels(128, kEightInch2d1024));
    Drive drive(file);
    CHECK(drive.read(DisketteIoBlock::kCommandReadData, 1, 1, 1, 0) == 0x44);
    CHECK(drive.at(128) == 0xEE);
    CHECK(drive.next() == std::vector<int>{1, 0, 1});
    CHECK(drive.residual() == 0xE6);   // X - (52 - 26)
}

TEST_CASE("diskette D1: a multi-record read stops at the first deleted label; D2 reads it")
{
    ImageFile file(releaseTwoLabels(128, kEightInch2d1024));
    Drive drive(file);
    // Records 14..17 asked for: 14 and 15 are read, 16 carries the mark.
    CHECK(drive.read(DisketteIoBlock::kCommandReadData, 0, 14, 0, 3) == 0x44);
    CHECK(drive.at(0) == 0xC8);
    CHECK(drive.at(128) == 0xC8);
    CHECK(drive.at(256) == 0xEE);
    CHECK(drive.next() == std::vector<int>{0, 1, 1});
    CHECK(drive.residual() == 0xF6);   // 3 - (26 - 13)

    // D2 reads data and control records alike.
    CHECK(drive.read(DisketteIoBlock::kCommandReadDataControlAm, 1, 1, 1, 0) == 0x40);
    CHECK(drive.at(0) == kD);
    CHECK(drive.at(128) == kGarbage);
    CHECK(drive.next() == std::vector<int>{0, 1, 2});
}

TEST_CASE("diskette D1: 5 1/4-inch media record their deleted labels without the mark")
{
    // Every 5 1/4-inch capture in the corpus writes its 'D' labels as plain
    // data, so D1 reads them there and SSP skips them by their 'D'.
    ImageFile file(releaseTwoLabels(256, kFiveInch2d1024));
    Drive drive(file);
    CHECK(drive.read(DisketteIoBlock::kCommandReadData, 0, 16, 0, 0) == 0x40);
    CHECK(drive.at(0) == kD);
    CHECK(drive.next() == std::vector<int>{0, 0, 17});
}

// ---- The same rule for the microcode CSP's diskette card

namespace {

using processors::microcode::DisketteMedium;

// The drive as the card's controller sees it.
struct CardDrive
{
    devices::DisketteDrive drive;
    DisketteMedium medium{&drive};

    explicit CardDrive(const ImageFile& image)
    {
        std::string why;
        auto d = DisketteBackend::open(image.path.string(), false, why);
        REQUIRE_MESSAGE(d != nullptr, why);
        drive.insert(std::move(d));
    }
    static DisketteMedium::SectorId id(int c, int h, int r, int bytes)
    {
        return {static_cast<uint8_t>(c), static_cast<uint8_t>(h), static_cast<uint8_t>(r), DisketteMedium::sizeCode(bytes)};
    }
    bool deleted(int c, int h, int r, int bytes)
    {
        std::vector<uint8_t> out;
        bool mark = false;
        REQUIRE(medium.read(c, h, id(c, h, r, bytes), out, mark));
        return mark;
    }
    void write(int h, int r, int bytes, uint8_t fill, bool mark)
    {
        const std::vector<uint8_t> data(static_cast<std::size_t>(bytes), fill);
        REQUIRE(medium.write(0, h, id(0, h, r, bytes), data.data(), data.size(), mark) ==
                DisketteMedium::WriteResult::Written);
    }
};

}  // namespace

TEST_CASE("diskette card: the deleted labels of a flat 8-inch image have the deleted-data mark")
{
    std::vector<uint8_t> img = releaseTwoLabels(128, kEightInch2d1024);
    img[26 * 128 + 26 * 256] = kD;   // a data sector that starts with 'D'
    ImageFile file(img);
    CardDrive d(file);
    CHECK_FALSE(d.deleted(0, 0, 7, 128));    // VOL1
    CHECK_FALSE(d.deleted(0, 0, 15, 128));   // HDR1
    CHECK(d.deleted(0, 0, 16, 128));
    CHECK(d.deleted(0, 1, 1, 256));
    CHECK(d.deleted(0, 1, 26, 256));
    CHECK_FALSE(d.deleted(1, 0, 1, 1024));

    // 5 1/4-inch media record them without it.
    ImageFile five(releaseTwoLabels(256, kFiveInch2d1024));
    CardDrive f(five);
    CHECK_FALSE(f.deleted(0, 0, 16, 256));
    CHECK_FALSE(f.deleted(0, 1, 1, 256));
}

TEST_CASE("diskette card: an ImageDisk capture has its own marks, whatever its labels start with")
{
    const std::vector<uint8_t> img = releaseTwoLabels(128, kEightInch2d1024);
    std::vector<install::ImageDiskTrack> tracks;
    std::size_t at = 0;
    for (int c = 0; c < 77; ++c)
        for (int h = 0; h < 2; ++h) {
            install::ImageDiskTrack t;
            t.cylinder = c;
            t.head = h;
            t.mfm = c != 0 || h != 0;
            const std::size_t bytes = c == 0 ? (h == 0 ? 128 : 256) : 1024;
            for (int r = 1; r <= (c == 0 ? 26 : 8); ++r, at += bytes) {
                // Only record 17 of head 0, and an HDR1, carry the mark.
                const bool mark = c == 0 && h == 0 && (r == 17 || r == 9);
                const auto from = img.begin() + static_cast<std::ptrdiff_t>(at);
                t.sectors.push_back({c, h, r, mark, {from, from + static_cast<std::ptrdiff_t>(bytes)}});
            }
            tracks.push_back(std::move(t));
        }
    ImageFile file(install::ImageDisk::fromTracks("IMD 1.18: test\r\n", tracks));
    CardDrive d(file);
    REQUIRE(d.drive.medium()->isCapture());
    CHECK_FALSE(d.deleted(0, 0, 16, 128));
    CHECK(d.deleted(0, 0, 17, 128));
    CHECK(d.deleted(0, 0, 9, 128));
    CHECK_FALSE(d.deleted(0, 1, 1, 256));
}

TEST_CASE("diskette card: a label the guest writes keeps the mark it was written with, also over a checkpoint")
{
    ImageFile file(releaseTwoLabels(128, kEightInch2d1024));
    processors::microcode::CspArchive w;
    {
        CardDrive d(file);
        d.write(0, 16, 128, kD, false);     // 'D' recorded as normal data
        d.write(0, 15, 128, 0x40, true);    // a deleted record with no 'D'
        CHECK_FALSE(d.deleted(0, 0, 16, 128));
        CHECK(d.deleted(0, 0, 15, 128));
        d.medium.checkpoint(w);
    }
    CardDrive d(file);
    CHECK(d.deleted(0, 0, 16, 128));        // the image alone has no marks
    processors::microcode::CspArchive r(w.bytes());
    d.medium.checkpoint(r);
    CHECK_FALSE(d.deleted(0, 0, 16, 128));
    CHECK(d.deleted(0, 0, 15, 128));
    CHECK(d.deleted(0, 0, 17, 128));
}
