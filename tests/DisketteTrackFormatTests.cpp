// A diskette formatted track by track, as the microcode CSP's controller
// does it: tracks in the image's own layout go to the image, others are
// held until the whole diskette has the new layout, and what is held shows
// in the checkpoint, the export and the warnings.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "Devices/MediaSet.h"
#include "Install/ImageDisk.h"
#include "Monitor/MediaInspection.h"
#include "Processors/Microcode/Attachments/DisketteMedium.h"
#include "Storage/DisketteBackend.h"
#include "TempPath.h"

using namespace sim36;
namespace fs = std::filesystem;
using processors::microcode::CspArchive;
using processors::microcode::DisketteMedium;
using storage::DisketteBackend;
using storage::DisketteGeometry;
using storage::DisketteTrack;
using Result = DisketteMedium::WriteResult;

namespace {

constexpr long long kLayout1024 = 1255168;
constexpr long long kLayout512 = 1177344;
constexpr long long kLayout256 = 1021696;

std::vector<uint8_t> labelled(long long length = kLayout1024, uint8_t size = 0xF3)
{
    std::vector<uint8_t> img(static_cast<std::size_t>(length), 0x00);
    std::fill(img.begin(), img.begin() + 26 * 128 + 26 * 256, uint8_t{0x40});
    const uint8_t vol1[] = {0xE5, 0xD6, 0xD3, 0xF1, 0xC1, 0xC2, 0xC3};   // VOL1ABC
    std::copy(std::begin(vol1), std::end(vol1), img.begin() + 6 * 128);
    img[6 * 128 + 75] = size;
    return img;
}

struct Image {
    fs::path dir, path;
    explicit Image(const std::vector<uint8_t>& bytes, const std::string& name = "d.img")
    {
        static int serial = 0;
        dir = fs::temp_directory_path() / ("sim36-trackformat-" + std::to_string(serial++) + "-" + test::processTag());
        fs::create_directories(dir);
        path = dir / name;
        write(path, bytes);
    }
    ~Image()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    static void write(const fs::path& p, const std::vector<uint8_t>& bytes)
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::vector<uint8_t> bytes() const
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::unique_ptr<DisketteBackend> open(bool readOnly = false) const
    {
        std::string why;
        auto d = DisketteBackend::open(path.string(), readOnly, why);
        REQUIRE_MESSAGE(d != nullptr, why);
        return d;
    }
};

// The drive and the controller's view of it.
struct Drive {
    devices::DisketteDrive drive;
    DisketteMedium medium{&drive};
    explicit Drive(std::unique_ptr<DisketteBackend> d) { drive.insert(std::move(d)); }

    // The IDs INIT gives a track of `bytes`-byte sectors.
    static std::vector<DisketteMedium::SectorId> ids(int c, int h, int bytes)
    {
        std::vector<DisketteMedium::SectorId> v;
        const int sectors = c == 0 ? 26 : DisketteGeometry::sectorsPerTrackFor(bytes, 2);
        const int size = c == 0 ? (h == 0 ? 128 : 256) : bytes;
        for (int r = 1; r <= sectors; ++r)
            v.push_back({static_cast<uint8_t>(c), static_cast<uint8_t>(h), static_cast<uint8_t>(r),
                         DisketteMedium::sizeCode(size)});
        return v;
    }
    void format(int c, int h, int bytes, uint8_t fill = 0xB7)
    {
        REQUIRE(medium.format(c, h, ids(c, h, bytes), fill, !(c == 0 && h == 0)) == Result::Written);
    }
    void formatAll(int from, int to, int bytes, uint8_t fill = 0xB7)
    {
        for (int c = from; c <= to; ++c)
            for (int h = 0; h < 2; ++h) format(c, h, bytes, fill);
    }
    uint8_t first(int c, int h, int r, int bytes, bool& deleted)
    {
        std::vector<uint8_t> out;
        REQUIRE(medium.read(c, h, {static_cast<uint8_t>(c), static_cast<uint8_t>(h), static_cast<uint8_t>(r),
                                   DisketteMedium::sizeCode(bytes)}, out, deleted));
        REQUIRE(static_cast<int>(out.size()) == bytes);
        return out.front();
    }
};

template <typename F>
std::string refusal(F f)
{
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

bool contains(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

}  // namespace

TEST_CASE("track format: a track of the image's own layout goes to the image")
{
    Image file(labelled());
    const auto before = file.bytes();
    {
        Drive d(file.open());
        d.format(5, 1, 1024, 0x6D);
        CHECK(d.drive.medium()->heldTracks() == 0);
        CHECK(monitor::media::unsavedOn(*d.drive.medium()).empty());
    }
    auto expected = before;
    const auto at = static_cast<std::ptrdiff_t>(26 * 128 + 26 * 256 + (4 * 2 + 1) * 8192);
    std::fill(expected.begin() + at, expected.begin() + at + 8192, uint8_t{0x6D});
    CHECK(file.bytes() == expected);
}

TEST_CASE("track format: another layout is held until every primary track has it, then the image is rewritten")
{
    // Plain variables: doctest's CAPTURE lambda cannot hold a binding in clang.
    for (const auto& layout : {std::pair<int, long long>{256, kLayout256}, {512, kLayout512}}) {
        const int bytes = layout.first;
        const long long length = layout.second;
        CAPTURE(bytes);
        Image file(labelled());
        const auto before = file.bytes();
        {
            Drive d(file.open());
            d.formatAll(1, 73, bytes);
            d.format(74, 0, bytes);
            CHECK(d.drive.medium()->heldTracks() == 147);
            CHECK(monitor::media::unsavedOn(*d.drive.medium()) == "147 formatted tracks");
            CHECK(file.bytes() == before);
            // A held track answers in the image's place, and takes writes.
            const std::vector<uint8_t> data(static_cast<std::size_t>(bytes), 0x42);
            const auto id = Drive::ids(3, 1, bytes)[6];
            CHECK(d.medium.write(3, 1, id, data.data(), data.size()) == Result::Written);
            bool deleted = false;
            CHECK(d.first(3, 1, 7, bytes, deleted) == 0x42);
            CHECK(d.first(3, 1, 8, bytes, deleted) == 0xB7);
            d.format(74, 1, bytes);
            CHECK(d.drive.medium()->heldTracks() == 0);
            CHECK(d.drive.medium()->geometry().dataSectorBytes() == bytes);
            CHECK(d.first(3, 1, 7, bytes, deleted) == 0x42);
        }
        const auto after = file.bytes();
        CHECK(static_cast<long long>(after.size()) == length);
        // Cylinder 0 is carried over; the spares have the format fill.
        CHECK(std::equal(before.begin(), before.begin() + 26 * 128 + 26 * 256, after.begin()));
        CHECK(after.back() == DisketteGeometry::kFormatFill);
        // The old label still says 1024: the length gives the layout.
        auto again = file.open();
        CHECK(again->geometry().dataSectorBytes() == bytes);
        std::vector<uint8_t> rec;
        REQUIRE(again->readRecord(3, 1, 7, rec));
        CHECK(rec == std::vector<uint8_t>(static_cast<std::size_t>(bytes), 0x42));
    }
}

TEST_CASE("track format: a smaller layout grows back to a larger one")
{
    Image file(labelled(kLayout256, 0xF1));
    {
        Drive d(file.open());
        d.formatAll(0, 76, 1024);
        CHECK(d.drive.medium()->heldTracks() == 0);
    }
    const auto after = file.bytes();
    REQUIRE(static_cast<long long>(after.size()) == kLayout1024);
    CHECK(std::all_of(after.begin(), after.end(), [](uint8_t b) { return b == 0xB7; }));
}

TEST_CASE("track format: an interrupted format leaves the image as it was")
{
    Image file(labelled());
    const auto before = file.bytes();
    {
        Drive d(file.open());
        d.formatAll(1, 20, 256);
        CHECK(contains(monitor::media::disketteMap(*d.drive.medium()), "held tracks     40"));
        d.format(1, 0, 1024, 0x00);   // back in the image's layout: no longer held
        CHECK(d.drive.medium()->heldTracks() == 39);
    }
    CHECK(file.bytes() == before);
}

TEST_CASE("track format: a held spare track of another layout keeps the image from being rewritten")
{
    Image file(labelled());
    Drive d(file.open());
    d.format(75, 0, 512);
    d.formatAll(1, 74, 256);
    CHECK(d.drive.medium()->heldTracks() == 149);
    CHECK(static_cast<long long>(file.bytes().size()) == kLayout1024);
    d.format(75, 0, 256);
    CHECK(d.drive.medium()->heldTracks() == 0);
    CHECK(static_cast<long long>(file.bytes().size()) == kLayout256);
}

TEST_CASE("track format: a blank diskette needs cylinder 0 as well")
{
    Image file(std::vector<uint8_t>(static_cast<std::size_t>(kLayout1024), 0));
    {
        Drive d(file.open());
        REQUIRE_FALSE(d.drive.medium()->formatted());
        CHECK(contains(refusal([&] { monitor::media::disketteExport(*d.drive.medium(), (file.dir / "x.imd").string(), false); }),
                       "the diskette is not formatted"));
        d.formatAll(1, 76, 1024);
        CHECK(d.drive.medium()->heldTracks() == 152);
        CHECK_FALSE(d.drive.medium()->formatted());
        d.format(0, 0, 1024);
        d.format(0, 1, 1024);
        CHECK(d.drive.medium()->heldTracks() == 0);
        CHECK(d.drive.medium()->formatted());
    }
    const auto after = file.bytes();
    CHECK(std::all_of(after.begin(), after.end(), [](uint8_t b) { return b == 0xB7; }));
}

TEST_CASE("track format: a protected diskette and an empty drive refuse it; the wrap has tracks of its own")
{
    Image file(labelled());
    const auto before = file.bytes();
    Drive d(file.open(true));
    CHECK(d.medium.format(1, 0, Drive::ids(1, 0, 1024), 0xB7) == Result::Protected);
    d.medium.setWrap(true);
    CHECK(d.medium.format(1, 0, Drive::ids(1, 0, 256), 0xB7) == Result::Written);
    CHECK(d.drive.medium()->heldTracks() == 0);
    d.medium.setWrap(false);
    CHECK(file.bytes() == before);
    d.drive.eject();
    CHECK(d.medium.format(1, 0, Drive::ids(1, 0, 1024), 0xB7) == Result::NotFound);
}

TEST_CASE("track format: the volume ID follows the label the guest writes")
{
    Image file(labelled());
    auto d = file.open();
    CHECK(d->geometry().volumeId() == "ABC");
    std::vector<uint8_t> label;
    REQUIRE(d->readRecord(0, 0, 7, label));
    label[4] = 0xE7;
    std::string why;
    REQUIRE(d->writeRecord(0, 0, 7, label.data(), 128, why));
    CHECK(d->geometry().volumeId() == "XBC");
}

TEST_CASE("track format: held tracks and data marks survive a checkpoint")
{
    Image file(labelled());
    CspArchive w;
    {
        Drive d(file.open());
        d.formatAll(1, 3, 256, 0x33);
        const std::vector<uint8_t> data(1024, 0x44);
        REQUIRE(d.medium.write(9, 0, {9, 0, 2, 3}, data.data(), data.size(), true) == Result::Written);
        d.medium.checkpoint(w);
    }
    CspArchive r(w.bytes());
    Drive d(file.open());
    d.medium.checkpoint(r);
    CHECK(r.atEnd());
    CHECK(d.drive.medium()->heldTracks() == 6);
    bool deleted = false;
    CHECK(d.first(2, 1, 26, 256, deleted) == 0x33);
    CHECK_FALSE(deleted);
    CHECK(d.first(9, 0, 2, 1024, deleted) == 0x44);
    CHECK(deleted);
    // Not into an empty drive, nor a diskette of another layout.
    d.drive.eject();
    CspArchive empty(w.bytes());
    CHECK(contains(refusal([&] { d.medium.checkpoint(empty); }), "this drive is empty"));
    Image other(labelled(kLayout256, 0xF1));
    d.drive.insert(other.open());
    CspArchive differs(w.bytes());
    CHECK(contains(refusal([&] { d.medium.checkpoint(differs); }), "layout differs"));
}

TEST_CASE("track format: a capture formatted in another layout survives a checkpoint; its file never changes")
{
    Image flat(labelled());
    const fs::path imd = flat.dir / "c.imd";
    {
        auto d = flat.open();
        monitor::media::disketteExport(*d, imd.string(), false);
    }
    std::ifstream in(imd, std::ios::binary);
    Image file(std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()), "c.imd");
    const auto before = file.bytes();
    CspArchive w;
    {
        Drive d(file.open());
        REQUIRE(d.drive.medium()->isCapture());
        CHECK(monitor::media::unsavedOn(*d.drive.medium()).empty());
        d.formatAll(1, 76, 256, 0x55);
        CHECK(d.drive.medium()->geometry().dataSectorBytes() == 256);
        CHECK(monitor::media::unsavedOn(*d.drive.medium()) == "changes to the ImageDisk capture");
        CHECK(contains(monitor::media::disketteMap(*d.drive.medium()), "changed records all"));
        d.medium.checkpoint(w);
    }
    CHECK(file.bytes() == before);
    CspArchive r(w.bytes());
    Drive d(file.open());
    d.medium.checkpoint(r);
    CHECK(d.drive.medium()->geometry().dataSectorBytes() == 256);
    CHECK(d.drive.medium()->capturedWrites());
    bool deleted = false;
    CHECK(d.first(76, 1, 26, 256, deleted) == 0x55);
}

TEST_CASE("export diskette0: the image, its marks and a new layout come back from the ImageDisk file")
{
    Image file(labelled());
    const fs::path imd = file.dir / "out.imd";
    std::vector<uint8_t> expected;
    {
        Drive d(file.open());
        d.formatAll(1, 76, 512, 0x66);
        std::vector<uint8_t> data(512);
        for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i);
        REQUIRE(d.medium.write(7, 1, {7, 1, 15, 2}, data.data(), data.size(), true) == Result::Written);
        const std::string said = monitor::media::disketteExport(*d.drive.medium(), imd.string(), false);
        CHECK(contains(said, "export diskette0: 154 tracks"));
        CHECK_FALSE(contains(said, "not complete"));
        CHECK(contains(refusal([&] { monitor::media::disketteExport(*d.drive.medium(), imd.string(), false); }),
                       "exists; use --yes"));
        CHECK(contains(monitor::media::disketteExport(*d.drive.medium(), imd.string(), true), "154 tracks"));
        CHECK(contains(refusal([&] { monitor::media::disketteExport(*d.drive.medium(), file.path.string(), true); }),
                       "is the diskette in the drive"));
        CHECK(contains(refusal([&] {
                           monitor::media::disketteExport(*d.drive.medium(), (file.dir / "no" / "x.imd").string(), false);
                       }), "cannot write"));
    }
    std::ifstream in(imd, std::ios::binary);
    const std::vector<uint8_t> capture((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const install::FlatDiskette back = install::ImageDisk::toFlat(capture, false);
    CHECK(back.image == file.bytes());
    REQUIRE(back.deletedData.size() == 1);
    CHECK(back.deletedData[0].cylinder == 7);
    CHECK(back.deletedData[0].head == 1);
    CHECK(back.deletedData[0].record == 15);
    CHECK(contains(back.comment, "IMD 1.18: "));
    // The label track is single density, the next double.
    const auto at = static_cast<std::size_t>(std::find(capture.begin(), capture.end(), 0x1A) - capture.begin()) + 1;
    CHECK(capture[at] == 0);
    // No temporary file stays behind.
    CHECK(std::distance(fs::directory_iterator(file.dir), fs::directory_iterator()) == 2);
}

TEST_CASE("export diskette0: an unfinished format is written with its own IDs and said to be unfinished")
{
    Image file(labelled());
    Drive d(file.open());
    auto ids = Drive::ids(4, 0, 256);
    for (auto& id : ids) {
        id.c = 0x3C;
        id.h = 1;
    }
    REQUIRE(d.medium.format(4, 0, ids, 0x77) == Result::Written);
    const fs::path imd = file.dir / "part.imd";
    CHECK(contains(monitor::media::disketteExport(*d.drive.medium(), imd.string(), false), "the format is not complete"));
    std::ifstream in(imd, std::ios::binary);
    const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // Cylinder 4 head 0 with both maps: 26 IDs, 26 cylinders, 26 heads.
    const std::vector<uint8_t> header{3, 4, 0xC0, 26, 1, 1, 2, 3};
    const auto at = std::search(b.begin(), b.end(), header.begin(), header.end());
    REQUIRE(at != b.end());
    CHECK(*(at + 5 + 26) == 0x3C);
    CHECK(*(at + 5 + 52) == 1);
    // One sector size a track.
    ids[3].n = 2;
    REQUIRE(d.medium.format(4, 0, ids, 0x77) == Result::Written);
    CHECK(contains(refusal([&] { monitor::media::disketteExport(*d.drive.medium(), imd.string(), true); }),
                   "cylinder 4 head 0 mixes sector sizes"));
}
