// The diskette drive's write and format semantics, decoded from the
// Advanced/36's diskette driver (its request handler): write control
// records (D6), format (D7), the alternate cylinders and the end-of-volume
// test, and unformatted media.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "Devices/VirtualDiskette.h"
#include "Storage/DisketteBackend.h"

using namespace sim36;
using devices::DisketteIoBlock;
using storage::DisketteBackend;
using storage::DisketteGeometry;

namespace {

constexpr long long kEightInch2d1024 = 1255168;   // 26 x 128 + 26 x 256 + 76 x 2 x 8 x 1024
constexpr long long kEightInch2d256 = 1021696;
constexpr long long kFiveInch2d1024 = 1258496;
constexpr long long kEightInchDiskette1 = 256256;

struct ImageFile
{
    std::filesystem::path path;

    explicit ImageFile(const std::vector<uint8_t>& bytes)
    {
        // The test's working directory (the build tree), not the shared
        // temporary directory: images are created, resized and reopened.
        path = std::filesystem::current_path() /
               ("sim36-diskette-format-" + std::to_string(std::random_device{}()) + ".img");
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

    std::vector<uint8_t> bytes() const
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
};

// An 8-inch 2D image with 1024-byte data sectors and a VOL1 label: label
// records 8..26 and the whole of head 1 start with the 'D' of a deleted
// label, the way INIT leaves them.
std::vector<uint8_t> labelledImage()
{
    std::vector<uint8_t> img(static_cast<std::size_t>(kEightInch2d1024), 0x00);
    std::fill(img.begin(), img.begin() + 26 * 128 + 26 * 256, 0x40);
    const uint8_t vol1[] = {0xE5, 0xD6, 0xD3, 0xF1};
    std::copy(std::begin(vol1), std::end(vol1), img.begin() + 6 * 128);
    img[6 * 128 + 75] = 0xF3;   // 1024-byte data sectors
    return img;
}

struct Drive
{
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    devices::VirtualDiskette diskette{state, trace};
    static constexpr int iob = 0x1000;
    static constexpr int buffer = 0x2000;

    explicit Drive(const ImageFile& image, bool readOnly = false)
    {
        std::string why;
        auto medium = DisketteBackend::open(image.path.string(), readOnly, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        diskette.insert(std::move(medium));
    }

    // One request; returns the completion byte iob+6.
    int request(int command, int modifier, int c, int h, int r, int n, int x, int flags = 0,
                int sides = DisketteIoBlock::kSidesTwo)
    {
        for (int i = 0; i < 0x29; ++i) state.writeByte(iob + i, 0);
        state.writeByte(iob + DisketteIoBlock::kOffFlags, static_cast<uint8_t>(flags));
        state.writeByte(iob + DisketteIoBlock::kOffCommand, static_cast<uint8_t>(command));
        state.writeByte(iob + DisketteIoBlock::kOffCommandModifier, static_cast<uint8_t>(modifier));
        state.writeByte(iob + DisketteIoBlock::kOffDataBuffer + 1, static_cast<uint8_t>(buffer >> 8));
        state.writeByte(iob + DisketteIoBlock::kOffDataBuffer + 2, static_cast<uint8_t>(buffer & 0xFF));
        state.writeByte(iob + DisketteIoBlock::kOffSides, static_cast<uint8_t>(sides));
        state.writeByte(iob + DisketteIoBlock::kOffCylinder, static_cast<uint8_t>(c));
        state.writeByte(iob + DisketteIoBlock::kOffHead, static_cast<uint8_t>(h));
        state.writeByte(iob + DisketteIoBlock::kOffRecord, static_cast<uint8_t>(r));
        state.writeByte(iob + DisketteIoBlock::kOffRecordLength, static_cast<uint8_t>(n));
        state.writeByte(iob + DisketteIoBlock::kOffRecordCount, static_cast<uint8_t>(x));
        accepted = diskette.execute(iob, 0);
        return state.readByte(iob + 6);
    }

    // Whether the last request was answered (true) or refused (false: the
    // machine would stop).
    bool accepted = false;

    std::vector<int> next()
    {
        return {state.readByte(iob + DisketteIoBlock::kOffNextCylinder), state.readByte(iob + DisketteIoBlock::kOffNextHead),
                state.readByte(iob + DisketteIoBlock::kOffNextRecord)};
    }

    // SSP's INIT ...,FORMAT2 / FORMAT sequence for a two-sided diskette, as
    // SSP 7.5 issues it: the label cylinder's two tracks, then a seek and
    // one request per head for every cylinder 1..76.
    void format2d(int n, int x)
    {
        CHECK(request(DisketteIoBlock::kCommandWriteId, 0x64, 0, 0, 0xB7, 0, 25) == 0x40);
        CHECK(request(DisketteIoBlock::kCommandWriteId, 0xEC, 0, 1, 0xB7, 1, 25) == 0x40);
        for (int c = 1; c <= 76; ++c) {
            CHECK(request(DisketteIoBlock::kCommandSeek, 0x64, c, 0, 1, 0, 0) == 0x40);
            CHECK(request(DisketteIoBlock::kCommandWriteId, 0xEC, c, 0, 0xB7, n, x) == 0x40);
            CHECK(request(DisketteIoBlock::kCommandWriteId, 0xEC, c, 1, 0xB7, n, x) == 0x40);
        }
    }
};

std::vector<uint8_t> slice(const std::vector<uint8_t>& b, long long at, int length)
{
    return std::vector<uint8_t>(b.begin() + at, b.begin() + at + length);
}

}  // namespace

TEST_CASE("diskette layouts: every known layout has its own image length")
{
    std::set<long long> lengths;
    for (const auto& g : DisketteGeometry::knownLayouts()) {
        CHECK(g.cylinders() == DisketteGeometry::kCylinders);
        CHECK(lengths.insert(g.totalBytes()).second);
        DisketteGeometry back;
        REQUIRE(DisketteGeometry::fromLength(g.totalBytes(), back));
        CHECK(back.toString() == g.toString());
    }
    DisketteGeometry g;
    REQUIRE(DisketteGeometry::fromLength(kEightInch2d1024, g));
    CHECK(g.labelSectorBytes() == 128);
    CHECK(g.dataSectorBytes() == 1024);
    CHECK(g.heads() == 2);
    REQUIRE(DisketteGeometry::fromLength(kFiveInch2d1024, g));
    CHECK(g.labelSectorBytes() == 256);
    REQUIRE(DisketteGeometry::fromLength(kEightInchDiskette1, g));
    CHECK(g.heads() == 1);
    CHECK(g.dataSectorBytes() == 128);
    CHECK_FALSE(DisketteGeometry::fromLength(1228800, g));   // a PC 1.2 MB diskette
    CHECK(DisketteGeometry::sectorsPerTrackFor(512, 1) == 8);
    CHECK(DisketteGeometry::sectorsPerTrackFor(512, 2) == 15);
    CHECK(DisketteGeometry::sectorsPerTrackFor(1024, 1) == 0);
}

TEST_CASE("diskette layouts: a 512-byte Diskette 1 (FM 8 x 512, one side) is probed from its length")
{
    DisketteGeometry g;
    REQUIRE(DisketteGeometry::forLayout(128, 512, 1, g));
    std::vector<uint8_t> img(static_cast<std::size_t>(g.totalBytes()), 0x40);
    const uint8_t vol1[] = {0xE5, 0xD6, 0xD3, 0xF1};
    std::copy(std::begin(vol1), std::end(vol1), img.begin() + 6 * 128);
    img[6 * 128 + 75] = 0xF2;
    ImageFile file(img);
    std::string why;
    auto medium = DisketteBackend::open(file.path.string(), true, why);
    REQUIRE_MESSAGE(medium != nullptr, why);
    CHECK(medium->geometry().heads() == 1);
    CHECK(medium->geometry().dataSectorsPerTrack() == 8);
}

TEST_CASE("diskette: an all-zero image mounts unformatted and finds no record until it is formatted")
{
    ImageFile file(std::vector<uint8_t>(static_cast<std::size_t>(kEightInch2d1024), 0));
    {
        std::string why;
        auto medium = DisketteBackend::open(file.path.string(), true, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        CHECK_FALSE(medium->formatted());
        CHECK(medium->geometry().volumeId().empty());
    }
    Drive drive(file);
    // VOL1 read: 41, nothing transferred; a seek still works.
    drive.state.writeByte(Drive::buffer, 0x77);
    CHECK(drive.request(DisketteIoBlock::kCommandReadData, 0x60, 0, 0, 7, 0, 0) == 0x41);
    CHECK(drive.state.readByte(Drive::buffer) == 0x77);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0x60, 0, 0, 7, 0, 0) == 0x41);
    CHECK(drive.request(DisketteIoBlock::kCommandSeek, 0x64, 5, 0, 1, 0, 0) == 0x40);
    const auto untouched = file.bytes();
    CHECK(std::all_of(untouched.begin(), untouched.end(), [](uint8_t b) { return b == 0; }));

    // A non-zero image of a known length but without a label is formatted.
    std::vector<uint8_t> formatted(static_cast<std::size_t>(kEightInch2d1024), DisketteGeometry::kFormatFill);
    ImageFile second(formatted);
    std::string why;
    auto medium = DisketteBackend::open(second.path.string(), true, why);
    REQUIRE_MESSAGE(medium != nullptr, why);
    CHECK(medium->formatted());

    // Any other length without a label is still not System/36 media.
    ImageFile pc(std::vector<uint8_t>(1228800, 0));
    CHECK(DisketteBackend::open(pc.path.string(), true, why) == nullptr);
    CHECK(why.find("VOL1") != std::string::npos);
}

TEST_CASE("diskette D6: one deleted label repeated to the end of the label track, not the buffer's next bytes")
{
    // The SYS-2038 cause.  SSP deletes the unused data-set labels with D6,
    // R = first unused label, X = 26, iob+07 bit 6 set, and a buffer that
    // holds ONE label.  Read as "X + 1 records from the buffer" the request
    // copied whatever followed the label in storage onto the label track
    // (head 1 got the IOB itself), and the next TOLIBR, RESTORE or FROMLIBR
    // stopped on that track with SYS-2038.
    ImageFile file(labelledImage());
    Drive drive(file);
    for (int i = 0; i < 4096; ++i) drive.state.writeByte(Drive::buffer + i, static_cast<uint8_t>(0xC9 + (i & 1)));
    for (int i = 0; i < 256; ++i) drive.state.writeByte(Drive::buffer + i, static_cast<uint8_t>(i % 128 == 0 ? 0xC4 : 0x40));   // "D" labels

    // Head 0 from record 10: records 10..26, completion 44, next 0/1/1,
    // residual X - 17 = 9.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0x2C, 0, 0, 10, 0, 26,
                        DisketteIoBlock::kFlagRepeatToEndOfTrack) == 0x44);
    CHECK(drive.next() == std::vector<int>{0, 1, 1});
    CHECK(drive.state.readByte(Drive::iob + DisketteIoBlock::kOffResidualSectorCount) == 9);
    // Head 1, 256-byte sectors: records 1..26, next 1/0/1, residual 0.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0xAC, 0, 1, 1, 1, 26,
                        DisketteIoBlock::kFlagRepeatToEndOfTrack) == 0x44);
    CHECK(drive.next() == std::vector<int>{1, 0, 1});
    CHECK(drive.state.readByte(Drive::iob + DisketteIoBlock::kOffResidualSectorCount) == 0);

    const auto img = file.bytes();
    std::vector<uint8_t> label(128, 0x40);
    label[0] = 0xC4;
    for (int r = 10; r <= 26; ++r) CHECK(slice(img, (r - 1) * 128, 128) == label);
    CHECK(slice(img, 8 * 128, 1)[0] == 0x40);   // record 9 untouched
    for (int r = 1; r <= 26; ++r) {
        CHECK(slice(img, 26 * 128 + (r - 1) * 256, 128) == label);
        CHECK(slice(img, 26 * 128 + (r - 1) * 256 + 128, 128) == label);
    }
    // Nothing reached cylinder 1.
    CHECK(img[26 * 128 + 26 * 256] == 0x00);

    // X other than 26: completion 40.  Without iob+07 bit 6, or off the
    // label cylinder, nothing is written at all.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0x2C, 0, 0, 25, 0, 1,
                        DisketteIoBlock::kFlagRepeatToEndOfTrack) == 0x40);
    for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, 0x5C);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0x2C, 0, 0, 9, 0, 26) == 0x44);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0xAB, 1, 0, 1, 3, 0,
                        DisketteIoBlock::kFlagRepeatToEndOfTrack) == 0x40);
    const auto after = file.bytes();
    CHECK(after[8 * 128] == 0x40);
    CHECK(after[26 * 128 + 26 * 256] == 0x00);
}

TEST_CASE("diskette D7: INIT FORMAT2 formats a blank diskette whole, at the first data track")
{
    ImageFile file(std::vector<uint8_t>(static_cast<std::size_t>(kEightInch2d1024), 0));
    Drive drive(file);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0x64, 0, 0, 0xB7, 0, 25) == 0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 0, 1, 0xB7, 1, 25) == 0x40);
    CHECK(drive.diskette.formatsIssued() == 0);
    CHECK_FALSE(drive.diskette.medium()->formatted());
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 1, 0, 0xB7, 3, 7) == 0x40);
    CHECK(drive.diskette.formatsIssued() == 1);
    CHECK(drive.diskette.medium()->formatted());
    // The completion address is the diskette driver's arithmetic on R = B7, as posted.
    CHECK(drive.next() == std::vector<int>{12, 1, 7});
    {
        const auto img = file.bytes();
        CHECK(img.size() == static_cast<std::size_t>(kEightInch2d1024));
        CHECK(std::all_of(img.begin(), img.end(), [](uint8_t b) { return b == DisketteGeometry::kFormatFill; }));
    }
    // The rest of the sequence formats nothing more; cylinders 75 and 76
    // complete 40 untouched.
    for (int c = 1; c <= 76; ++c) {
        if (c > 1) CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, c, 0, 0xB7, 3, 7) == 0x40);
        CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, c, 1, 0xB7, 3, 7) == 0x40);
    }
    CHECK(drive.diskette.formatsIssued() == 1);

    // Readable now: label record 7 is the format fill.
    CHECK(drive.request(DisketteIoBlock::kCommandReadData, 0x60, 0, 0, 7, 0, 0) == 0x40);
    CHECK(drive.state.readByte(Drive::buffer) == DisketteGeometry::kFormatFill);
}

TEST_CASE("diskette D7: a format that changes the data-sector size rewrites the image in the new layout")
{
    ImageFile file(labelledImage());
    {
        Drive drive(file);
        drive.format2d(1, 25);   // INIT ...,FORMAT on a 2D: 26 x 256
        CHECK(drive.diskette.formatsIssued() == 1);
        const auto& g = drive.diskette.medium()->geometry();
        CHECK(g.dataSectorBytes() == 256);
        CHECK(g.dataSectorsPerTrack() == 26);
        CHECK(g.totalBytes() == kEightInch2d256);
        CHECK(std::filesystem::file_size(file.path) == static_cast<std::uintmax_t>(kEightInch2d256));

        // SSP writes the new VOL1, declaring 256-byte data (PRL F1).
        std::vector<uint8_t> vol1(128, 0x40);
        const uint8_t tag[] = {0xE5, 0xD6, 0xD3, 0xF1};
        std::copy(std::begin(tag), std::end(tag), vol1.begin());
        vol1[75] = 0xF1;
        for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, vol1[static_cast<std::size_t>(i)]);
        CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0x60, 0, 0, 7, 0, 0) == 0x40);
        // A data record lands where the new layout puts it.
        for (int i = 0; i < 256; ++i) drive.state.writeByte(Drive::buffer + i, 0xA5);
        CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0xE1, 2, 1, 3, 1, 0) == 0x40);
    }
    // Mounted again, the image probes as the layout it was formatted to.
    std::string why;
    auto medium = DisketteBackend::open(file.path.string(), true, why);
    REQUIRE_MESSAGE(medium != nullptr, why);
    CHECK(medium->geometry().dataSectorBytes() == 256);
    CHECK(medium->geometry().totalBytes() == kEightInch2d256);
    std::vector<uint8_t> rec;
    REQUIRE(medium->readRecord(2, 1, 3, rec));
    CHECK(rec[0] == 0xA5);
    CHECK(medium->geometry().recordOffset(2, 1, 3) == 26 * 128 + 26 * 256 + (2 * 26 + 26 + 2) * 256);
}

TEST_CASE("diskette D7: an FM format is one-sided, and a request out of sequence formats nothing")
{
    ImageFile file(std::vector<uint8_t>(static_cast<std::size_t>(kEightInch2d1024), 0));
    Drive drive(file);
    // The first data track before the label track: no format.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 1, 0, 0xB7, 3, 7) == 0x40);
    CHECK(drive.diskette.formatsIssued() == 0);
    CHECK_FALSE(drive.diskette.medium()->formatted());
    // Diskette 1: C0 H0 FM, then C1 H0 FM N0: one side of 26 x 128.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0x64, 0, 0, 0xB7, 0, 25, 0, DisketteIoBlock::kSidesOne) ==
          0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0x64, 1, 0, 0xB7, 0, 25, 0, DisketteIoBlock::kSidesOne) ==
          0x40);
    CHECK(drive.diskette.formatsIssued() == 1);
    CHECK(drive.diskette.medium()->geometry().heads() == 1);
    CHECK(std::filesystem::file_size(file.path) == static_cast<std::uintmax_t>(kEightInchDiskette1));
}

TEST_CASE("diskette: cylinders 75 and 76 are never reached, and 1024-byte requests past cylinder 74 end the volume")
{
    ImageFile file(labelledImage());
    Drive drive(file);
    for (int i = 0; i < 2048; ++i) drive.state.writeByte(Drive::buffer + i, 0x11);
    // A write to an alternate cylinder: 40, nothing written.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0xE3, 76, 0, 1, 3, 0) == 0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0xE3, 75, 1, 8, 3, 0) == 0x40);
    // The last record of cylinder 74 is reachable; two records from it are
    // not: completion 42, nothing transferred.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0xE3, 74, 1, 8, 3, 0) == 0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0xE3, 74, 1, 7, 3, 2) == 0x42);
    const auto img = file.bytes();
    DisketteGeometry g;
    REQUIRE(DisketteGeometry::fromLength(kEightInch2d1024, g));
    CHECK(img[static_cast<std::size_t>(g.recordOffset(76, 0, 1))] == 0x00);
    CHECK(img[static_cast<std::size_t>(g.recordOffset(75, 1, 8))] == 0x00);
    CHECK(img[static_cast<std::size_t>(g.recordOffset(74, 1, 8))] == 0x11);
    CHECK(img[static_cast<std::size_t>(g.recordOffset(74, 1, 7))] == 0x00);
}

TEST_CASE("diskette: the record 3 stamp tells a changed diskette from the same one put back")
{
    // Two labelled diskettes that differ only in label record 3.
    ImageFile first(labelledImage());
    ImageFile other(labelledImage());
    Drive drive(first);
    auto insert = [&](const ImageFile& image) {
        drive.diskette.eject();
        std::string why;
        auto medium = DisketteBackend::open(image.path.string(), false, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        drive.diskette.insert(std::move(medium));
    };
    auto writeRecord3 = [&](uint8_t tag) {
        for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, static_cast<uint8_t>(i < 4 ? tag + i : 0x40));
        return drive.request(DisketteIoBlock::kCommandWriteData, 0x60, 0, 0, 3, 0, 0);
    };
    auto readVol1 = [&] { return drive.request(DisketteIoBlock::kCommandReadData, 0x60, 0, 0, 7, 0, 0); };

    // Without a stamp a change goes unremarked: the request runs on the
    // diskette now in the drive.
    insert(other);
    CHECK(readVol1() == 0x40);
    insert(first);
    CHECK(readVol1() == 0x40);

    // SSP's job start: DE, then record 3.  The other diskette carries a
    // different stamp.
    CHECK(drive.request(DisketteIoBlock::kCommandControlStorageDe, 0x00, 0, 0, 0, 0, 0) == 0x40);
    {
        Drive writer(other);
        for (int i = 0; i < 4; ++i) writer.state.writeByte(Drive::buffer + i, static_cast<uint8_t>(0x10 + i));
        CHECK(writer.request(DisketteIoBlock::kCommandWriteData, 0x60, 0, 0, 3, 0, 0) == 0x40);
    }
    CHECK(writeRecord3(0xA0) == 0x40);

    // The same diskette taken out and put back: no remark.
    insert(first);
    CHECK(readVol1() == 0x40);

    // Another diskette: the request that meets the change completes 43 and
    // reads nothing.  Only that one: SVC 41 requests are not re-checked
    // (their action's +0xC8 is 0), so the retry runs on the new diskette.
    insert(other);
    drive.state.writeByte(Drive::buffer, 0x77);
    CHECK(readVol1() == 0x43);
    CHECK(drive.state.readByte(Drive::buffer) == 0x77);
    CHECK(drive.request(DisketteIoBlock::kCommandSeek, 0x64, 5, 0, 1, 0, 0) == 0x40);
    CHECK(readVol1() == 0x40);
    CHECK(drive.state.readByte(Drive::buffer) == 0xE5);
    // With the state marked changed a further change is not checked.
    insert(first);
    CHECK(readVol1() == 0x40);
    insert(other);
    CHECK(readVol1() == 0x40);

    // A new record 3 write keeps a new stamp, and the check is back.
    insert(first);
    CHECK(writeRecord3(0xB0) == 0x40);
    insert(other);
    CHECK(readVol1() == 0x43);
    CHECK(readVol1() == 0x40);
    insert(first);

    // DF ends the job and forgets the stamp.
    CHECK(drive.request(DisketteIoBlock::kCommandControlStorageDf, 0x40, 0, 0, 0, 0, 0) == 0x40);
    insert(other);
    CHECK(readVol1() == 0x40);
}

TEST_CASE("diskette: on a System/36 a changed diskette is not ready until a recalibrate")
{
    // Two labelled diskettes; the second's VOL1 says PPCOMM in place of the
    // first's blanks, so a read shows which one answered.
    ImageFile first(labelledImage());
    auto otherBytes = labelledImage();
    const uint8_t ppcomm[] = {0xD7, 0xD7, 0xC3, 0xD6, 0xD4, 0xD4};
    std::copy(std::begin(ppcomm), std::end(ppcomm), otherBytes.begin() + 6 * 128 + 4);
    ImageFile other(otherBytes);
    Drive drive(first);
    drive.diskette.setChangeDetection(devices::VirtualDiskette::ChangeDetection::ReadyLatch);
    auto insert = [&](const ImageFile& image) {
        drive.diskette.eject();
        std::string why;
        auto medium = DisketteBackend::open(image.path.string(), false, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        drive.diskette.insert(std::move(medium));
    };
    auto readVol1 = [&] { return drive.request(DisketteIoBlock::kCommandReadData, 0x60, 0, 0, 7, 0, 0); };
    // A seek with sequential sector address FFFF, as #CSVJ issues it
    // (modifier 40: return on not ready, no CHRNX).
    auto sequentialRecalibrate = [&] {
        for (int i = 0; i < 0x29; ++i) drive.state.writeByte(Drive::iob + i, 0);
        drive.state.writeByte(Drive::iob + DisketteIoBlock::kOffCommand, DisketteIoBlock::kCommandSeek);
        drive.state.writeByte(Drive::iob + DisketteIoBlock::kOffCommandModifier, 0x40);
        drive.state.writeByte(Drive::iob + DisketteIoBlock::kOffSequentialSector, 0xFF);
        drive.state.writeByte(Drive::iob + DisketteIoBlock::kOffSequentialSector + 1, 0xFF);
        drive.diskette.execute(Drive::iob, 0);
        return drive.state.readByte(Drive::iob + 6);
    };

    // The diskette loaded at power-on is ready.
    CHECK_FALSE(drive.diskette.notReadyLatched());
    CHECK(readVol1() == 0x40);

    // A change: every command to the medium other than a recalibrate is
    // rejected not ready, and reads nothing.  There is no stamp to compare
    // and no job boundary that forgets the change.
    insert(other);
    CHECK(drive.diskette.notReadyLatched());
    CHECK(drive.request(DisketteIoBlock::kCommandControlStorageDf, 0x40, 0, 0, 0, 0, 0) == 0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandControlStorageDe, 0x00, 0, 0, 0, 0, 0) == 0x40);
    drive.state.writeByte(Drive::buffer + 4, 0x77);
    CHECK(readVol1() == 0x43);
    CHECK(drive.state.readByte(Drive::buffer + 4) == 0x77);
    CHECK(readVol1() == 0x43);
    CHECK(drive.request(DisketteIoBlock::kCommandSeek, 0x64, 5, 0, 1, 0, 0) == 0x43);
    for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, 0x11);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0x60, 0, 0, 3, 0, 0) == 0x43);
    CHECK(other.bytes()[2 * 128] == 0x40);

    // The recalibrate makes it ready, and the read finds the new volume.
    CHECK(sequentialRecalibrate() == 0x40);
    CHECK_FALSE(drive.diskette.notReadyLatched());
    CHECK(readVol1() == 0x40);
    CHECK(drive.state.readByte(Drive::buffer + 4) == 0xD7);

    // The same diskette taken out and put back is a change too: the drive
    // cannot tell.  A CHRNX recalibrate (cylinder FF) clears it as well.
    insert(other);
    CHECK(readVol1() == 0x43);
    CHECK(drive.request(DisketteIoBlock::kCommandSeek, 0x60, 0xFF, 0, 1, 0, 0) == 0x40);
    CHECK(readVol1() == 0x40);
}

// A read-only attach is a write-protected diskette.  The Advanced/36's
// driver answers every write that reaches a protected diskette with 45
// (the error-recovery write, control-record write and format: the IOP's
// 02/88), never with a machine
// stop; reads are unaffected.
TEST_CASE("diskette write protect: a write completes 45 and changes nothing; reads still work")
{
    std::vector<uint8_t> original = labelledImage();
    for (int i = 0; i < 1024; ++i) original[static_cast<std::size_t>(26 * 128 + 26 * 256 + i)] = static_cast<uint8_t>(i & 0xFF);
    ImageFile file(original);
    Drive drive(file, true);
    for (int i = 0; i < 2048; ++i) drive.state.writeByte(Drive::buffer + i, 0x5C);

    // A CHRNX data write, two 1024-byte records from C1 H0 R1.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0x23, 1, 0, 1, 3, 1) == 0x45);
    CHECK(drive.accepted);
    // The completion fields are posted as for a write that worked: the
    // address after the request and residual FF.
    CHECK(drive.next() == std::vector<int>{1, 0, 3});
    CHECK(drive.state.readByte(Drive::iob + DisketteIoBlock::kOffResidualSectorCount) == 0xFF);
    CHECK(drive.diskette.protectedWrites() == 1);
    CHECK(drive.diskette.writesIssued() == 0);

    // A sequential-sector write (modifier bit 2 clear): 45, and the next
    // sequential sector posted at iob+1C.
    for (int i = 0; i < 0x29; ++i) drive.state.writeByte(Drive::iob + i, 0);
    drive.state.writeByte(Drive::iob + DisketteIoBlock::kOffCommand, DisketteIoBlock::kCommandWriteData);
    drive.state.writeByte(Drive::iob + DisketteIoBlock::kOffCommandModifier, 0x03);
    drive.state.writeAddr24(Drive::iob + DisketteIoBlock::kOffDataBuffer, Drive::buffer);
    drive.state.writeHalf(Drive::iob + DisketteIoBlock::kOffSequentialSectorCount, 1);
    drive.state.writeHalf(Drive::iob + DisketteIoBlock::kOffSequentialSector, 5);
    CHECK(drive.diskette.execute(Drive::iob, 0));
    CHECK(drive.state.readByte(Drive::iob + 6) == 0x45);
    CHECK(drive.state.readHalf(Drive::iob + DisketteIoBlock::kOffNextSequentialSector) == 7);
    CHECK(drive.state.readByte(Drive::iob + DisketteIoBlock::kOffResidualSectorCount) == 0xFF);

    CHECK(file.bytes() == original);

    // The data reads back unchanged.
    CHECK(drive.request(DisketteIoBlock::kCommandReadData, 0x23, 1, 0, 1, 3, 0) == 0x40);
    CHECK(drive.state.readByte(Drive::buffer + 1) == 0x01);
    CHECK(drive.state.readByte(Drive::buffer + 255) == 0xFF);
}

TEST_CASE("diskette write protect: SSP's job-start record 3 write is answered 45 and record 3 reads back")
{
    // #CSVJ writes label record 3 at the start of every diskette job and,
    // on 45, reads record 3 back and carries on with the stamp already on
    // the diskette (it sets the write-protected bit in 08B5 for the job).
    std::vector<uint8_t> original = labelledImage();
    const uint8_t stamp[] = {0x00, 0x5C, 0x48, 0x16};
    std::copy(std::begin(stamp), std::end(stamp), original.begin() + 2 * 128);
    ImageFile file(original);
    Drive drive(file, true);
    for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, 0x11);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteData, 0x60, 0, 0, 3, 0, 0) == 0x45);
    CHECK(drive.accepted);
    CHECK(drive.next() == std::vector<int>{0, 0, 4});
    CHECK(drive.request(DisketteIoBlock::kCommandReadData, 0x60, 0, 0, 3, 0, 0) == 0x40);
    for (int i = 0; i < 4; ++i) CHECK(drive.state.readByte(Drive::buffer + i) == stamp[i]);
    CHECK(file.bytes() == original);
}

TEST_CASE("diskette write protect: D6 runs its record loop to the end and completes 45 with nothing written")
{
    ImageFile file(labelledImage());
    const auto original = file.bytes();
    Drive drive(file, true);
    for (int i = 0; i < 128; ++i) drive.state.writeByte(Drive::buffer + i, static_cast<uint8_t>(i == 0 ? 0xC4 : 0x40));
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0x2C, 0, 0, 10, 0, 26,
                        DisketteIoBlock::kFlagRepeatToEndOfTrack) == 0x45);
    CHECK(drive.accepted);
    // The completion address and residual the driver forms before the loop.
    CHECK(drive.next() == std::vector<int>{0, 1, 1});
    CHECK(drive.state.readByte(Drive::iob + DisketteIoBlock::kOffResidualSectorCount) == 9);
    // Without iob+07 bit 6 the loop does not run, so nothing reaches the drive.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteDataControlAm, 0x2C, 0, 0, 9, 0, 26) == 0x44);
    CHECK(drive.diskette.protectedWrites() == 1);
    CHECK(file.bytes() == original);
}

TEST_CASE("diskette write protect: INIT's format fails 45 at the first data track and formats nothing")
{
    ImageFile file(labelledImage());
    const auto original = file.bytes();
    Drive drive(file, true);
    // The label-track steps only move the driver's sequence on.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0x64, 0, 0, 0xB7, 0, 25) == 0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 0, 1, 0xB7, 1, 25) == 0x40);
    // The whole-diskette format is the step that reaches the drive.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 1, 0, 0xB7, 3, 7) == 0x45);
    CHECK(drive.accepted);
    CHECK(drive.diskette.formatsIssued() == 0);
    // The failed sequence matches no later track: 40 and nothing formatted.
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 1, 1, 0xB7, 3, 7) == 0x40);
    CHECK(drive.request(DisketteIoBlock::kCommandWriteId, 0xEC, 2, 0, 0xB7, 3, 7) == 0x40);
    CHECK(drive.diskette.formatsIssued() == 0);
    CHECK(drive.diskette.protectedWrites() == 1);
    CHECK(file.bytes() == original);
    CHECK(drive.diskette.medium()->formatted());
}
