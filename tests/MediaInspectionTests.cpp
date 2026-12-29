// The monitor's media inspection: a microcode diskette's labels, data sets,
// sector map and module directory, the fixed disk's control storage
// library, a module disassembled from the medium, and the same commands
// before IPL on the attached images.  Every image is built here, from a few
// bytes of our own: no IBM media is involved.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define SIM36_DUP _dup
#define SIM36_DUP2 _dup2
#define SIM36_CLOSE _close
#define SIM36_FILENO _fileno
#else
#include <unistd.h>
#define SIM36_DUP dup
#define SIM36_DUP2 dup2
#define SIM36_CLOSE close
#define SIM36_FILENO fileno
#endif

#include "Monitor/CommandRegistry.h"
#include "Monitor/MachineSnapshot.h"
#include "Monitor/MediaInspection.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "Storage/Ebcdic.h"
#include "Storage/MicrocodeDiskette.h"
#include "TempPath.h"

using namespace sim36;
using sim36::monitor::MonitorError;
using sim36::storage::DisketteBackend;
using sim36::storage::MicrocodeDiskette;

namespace {

namespace fs = std::filesystem;

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string output(const std::function<void()>& f)
{
    static int serial = 0;
    const fs::path path = fs::temp_directory_path() / ("sim36-media-out-" + sim36::test::processTag() + "-" + std::to_string(serial++) + ".txt");
    std::fflush(stdout);
    const int saved = SIM36_DUP(SIM36_FILENO(stdout));
    std::FILE* file = std::fopen(path.string().c_str(), "wb");
    REQUIRE(file != nullptr);
    SIM36_DUP2(SIM36_FILENO(file), SIM36_FILENO(stdout));
    std::fclose(file);
    {
        struct Restore {
            int saved;
            ~Restore()
            {
                std::fflush(stdout);
                SIM36_DUP2(saved, SIM36_FILENO(stdout));
                SIM36_CLOSE(saved);
            }
        } restore{saved};
        f();
    }
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    fs::remove(path, ec);
    return text;
}

std::vector<uint8_t> fileBytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string refusal(const std::function<void()>& f)
{
    try {
        f();
    } catch (const MonitorError& e) {
        return e.what();
    }
    FAIL("expected a MonitorError");
    return {};
}

// An 8-inch diskette in the microcode layout: label track head 0 26 x 128,
// head 1 26 x 256, cylinders 1-76 15 x 512 on two heads.
constexpr int kLabel0 = 26 * 128;
constexpr int kLabel1 = 26 * 256;
constexpr int kTrack = 15 * 512;
constexpr int kImageBytes = kLabel0 + kLabel1 + 76 * 2 * kTrack;

std::size_t dataOffset(int c, int h, int r)
{
    return static_cast<std::size_t>(kLabel0 + kLabel1 + ((c - 1) * 2 + h) * kTrack + (r - 1) * 512);
}

void putText(std::vector<uint8_t>& b, std::size_t at, const std::string& s)
{
    const auto e = storage::Ebcdic::fromAscii(s);
    std::copy(e.begin(), e.end(), b.begin() + static_cast<std::ptrdiff_t>(at));
}

// A tiny CSP program of our own: two loads, a store, a branch.
const std::vector<uint16_t> kProgram = {0xA812, 0xA034, 0xE810, 0x0003};

// The directory record of one module.
void putModule(std::vector<uint8_t>& b, std::size_t at, const std::string& name, const std::string& description,
               uint8_t link, uint16_t id, uint8_t firstRecord, uint8_t lastRecord, uint8_t symbolOffset, uint16_t origin)
{
    std::fill(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + 64), 0x40);
    putText(b, at, name);
    b[at + 0x08] = 0x00;
    b[at + 0x09] = 0x01;
    putText(b, at + 0x0A, description);
    b[at + 0x2A] = 0x40;
    b[at + 0x2B] = 0x00;
    b[at + 0x2C] = link;
    b[at + 0x2D] = 0x01;
    b[at + 0x2E] = 0x8F;
    b[at + 0x2F] = static_cast<uint8_t>(id >> 8);
    b[at + 0x30] = static_cast<uint8_t>(id);
    b[at + 0x31] = b[at + 0x32] = b[at + 0x33] = b[at + 0x34] = 0;
    b[at + 0x35] = 0x00;                // one text sector
    b[at + 0x36] = 0x01;
    b[at + 0x37] = firstRecord;         // cylinder 1, head 0
    b[at + 0x38] = 0x00;
    b[at + 0x39] = symbolOffset;
    b[at + 0x3A] = 0x01;
    b[at + 0x3B] = lastRecord;
    b[at + 0x3C] = 0x20;
    b[at + 0x3D] = 0x00;
    b[at + 0x3E] = static_cast<uint8_t>(origin >> 8);
    b[at + 0x3F] = static_cast<uint8_t>(origin);
}

std::vector<uint8_t> microcodeDiskette()
{
    std::vector<uint8_t> b(kImageBytes, 0xF6);
    std::fill(b.begin(), b.begin() + kLabel0 + kLabel1, 0x40);
    // VOL1 in label record 7, HDR1 in 8, the other slots deleted with a D.
    putText(b, 6 * 128, "VOL1TEST01");
    putText(b, 6 * 128 + 24, "TESTSYSTEM");
    putText(b, 6 * 128 + 37, "TESTOWNER");
    putText(b, 6 * 128 + 75, "2");
    putText(b, 7 * 128, "HDR1 DATA");
    putText(b, 7 * 128 + 22, "00512");
    putText(b, 7 * 128 + 28, "01001");
    putText(b, 7 * 128 + 33, "2");
    putText(b, 7 * 128 + 34, "74115");
    for (int r = 9; r <= 26; ++r) putText(b, static_cast<std::size_t>((r - 1) * 128), "D");
    // The identification module: the directory on 1/0/2 alone.
    const std::size_t id = dataOffset(1, 0, 1);
    std::fill(b.begin() + static_cast<std::ptrdiff_t>(id), b.begin() + static_cast<std::ptrdiff_t>(id + 512), 0);
    b[id + 6] = 0x01;
    b[id + 7] = 0x02;
    b[id + 0x0A] = 0x01;
    b[id + 0x0B] = 0x02;
    putText(b, id + 0x10, "TEST01    1.00  TEST IDENTIFICATION");
    // The directory: the identification module, PROGA, then a blank name.
    const std::size_t dir = dataOffset(1, 0, 2);
    std::fill(b.begin() + static_cast<std::ptrdiff_t>(dir), b.begin() + static_cast<std::ptrdiff_t>(dir + 512), 0);
    putModule(b, dir, "TEST01ID", "TEST ID MODULE", 0x40, 0x4040, 0x01, 0x01, 0x00, 0x0000);
    putModule(b, dir + 64, "PROGA", "TEST PROGRAM A", 0xD5, 0x8123, 0x03, 0x03, 0x08, 0x4C00);
    // PROGA's text and symbols on 1/0/3.
    const std::size_t text = dataOffset(1, 0, 3);
    std::fill(b.begin() + static_cast<std::ptrdiff_t>(text), b.begin() + static_cast<std::ptrdiff_t>(text + 512), 0);
    for (std::size_t i = 0; i < kProgram.size(); ++i) {
        b[text + 2 * i] = static_cast<uint8_t>(kProgram[i] >> 8);
        b[text + 2 * i + 1] = static_cast<uint8_t>(kProgram[i]);
    }
    std::size_t s = text + 8;
    b[s] = 0x40;
    putText(b, s + 1, "ENTRYA  ");
    b[s + 9] = 0x4C;
    b[s + 10] = 0x01;
    s += 12;
    b[s] = 0x81;
    putText(b, s + 1, "OTHER   ");
    b[s + 9] = 0x4C;
    b[s + 10] = 0x03;
    b[s + 12] = 0xFF;
    return b;
}

// An ImageDisk capture of `flat`, with label record 9 recorded with a
// deleted-data mark.  Uniform sectors are stored compressed.
std::vector<uint8_t> capture(const std::vector<uint8_t>& flat)
{
    std::vector<uint8_t> out;
    const std::string head = "IMD 1.18: test capture\x1A";
    out.insert(out.end(), head.begin(), head.end());
    std::size_t at = 0;
    auto track = [&](uint8_t mode, uint8_t c, uint8_t h, int n, int size, uint8_t code) {
        out.push_back(mode);
        out.push_back(c);
        out.push_back(h);
        out.push_back(static_cast<uint8_t>(n));
        out.push_back(code);
        for (int r = 1; r <= n; ++r) out.push_back(static_cast<uint8_t>(r));
        for (int r = 1; r <= n; ++r) {
            const bool deleted = c == 0 && h == 0 && r == 9;
            const auto first = flat.begin() + static_cast<std::ptrdiff_t>(at);
            const bool uniform = std::all_of(first, first + size, [&](uint8_t v) { return v == *first; });
            if (uniform) {
                out.push_back(deleted ? 4 : 2);
                out.push_back(*first);
            } else {
                out.push_back(deleted ? 3 : 1);
                out.insert(out.end(), first, first + size);
            }
            at += static_cast<std::size_t>(size);
        }
    };
    track(0, 0, 0, 26, 128, 0);
    track(3, 0, 1, 26, 256, 1);
    for (int c = 1; c <= 76; ++c)
        for (int h = 0; h < 2; ++h) track(3, static_cast<uint8_t>(c), static_cast<uint8_t>(h), 15, 512, 2);
    return out;
}

// A fixed disk of 200 sectors whose load-module directory names PROGA's ID
// at 1-based sector 120, one sector, transient page 4C.
std::vector<uint8_t> fixedDisk()
{
    std::vector<uint8_t> b(200 * 256, 0);
    const std::size_t dir = 64 * 256;
    const uint8_t entries[] = {0x81, 0x23, 0x00, 120, 0x01, 0x4C, 0x08, 0x01,
                               0xFE, 0xFE, 0x1F, 0xFF, 0x00, 0x01, 0x00, 0x00};
    std::copy(std::begin(entries), std::end(entries), b.begin() + static_cast<std::ptrdiff_t>(dir));
    const std::size_t module = 119 * 256;
    for (std::size_t i = 0; i < kProgram.size(); ++i) {
        b[module + 2 * i] = static_cast<uint8_t>(kProgram[i] >> 8);
        b[module + 2 * i + 1] = static_cast<uint8_t>(kProgram[i]);
    }
    return b;
}

struct Media {
    fs::path dir;
    fs::path diskette, imd, disk;

    Media()
    {
        static int serial = 0;
        dir = fs::temp_directory_path() / ("sim36-media-" + std::to_string(serial++) + "-" +
                                           sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir);
        diskette = dir / "micro.img";
        imd = dir / "micro.imd";
        disk = dir / "disk.img";
        const auto flat = microcodeDiskette();
        write(diskette, flat);
        write(imd, capture(flat));
        write(disk, fixedDisk());
    }
    ~Media()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    Media(const Media&) = delete;
    Media& operator=(const Media&) = delete;

    static void write(const fs::path& p, const std::vector<uint8_t>& bytes)
    {
        std::ofstream out(p, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    static std::vector<uint8_t> read(const fs::path& p)
    {
        std::ifstream in(p, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::unique_ptr<DisketteBackend> open(const fs::path& p, bool readOnly = true) const
    {
        std::string why;
        auto d = DisketteBackend::open(p.string(), readOnly, why);
        REQUIRE_MESSAGE(d != nullptr, why);
        return d;
    }
};

}  // namespace

TEST_CASE("media: the module directory is found through the identification module")
{
    Media m;
    auto d = m.open(m.diskette);
    auto id = MicrocodeDiskette::identify(*d);
    REQUIRE(id.has_value());
    CHECK(id->text == "TEST01    1.00  TEST IDENTIFICATION");
    CHECK(id->directoryFirst.toString() == "01/0/02");
    const auto modules = MicrocodeDiskette::directory(*d, *id);
    REQUIRE(modules.size() == 2);
    const auto& p = modules[1];
    CHECK(p.name == "PROGA");
    CHECK(p.description == "TEST PROGRAM A");
    CHECK(p.id == 0x8123);
    CHECK(p.selector == 0x8F);
    CHECK(p.functional());
    CHECK(p.origin == 0x4C00);
    CHECK(p.textBytes() == 8);
    CHECK(MicrocodeDiskette::find(modules, "proga") == &modules[1]);
    CHECK(MicrocodeDiskette::find(modules, "8123") == &modules[1]);
    CHECK(MicrocodeDiskette::find(modules, "NONE") == nullptr);
    const auto syms = MicrocodeDiskette::symbols(*d, p);
    REQUIRE(syms.size() == 2);
    CHECK(syms[0].name == "ENTRYA");
    CHECK(syms[0].isEntry());
    CHECK(syms[0].address == 0x4C01);
    CHECK(syms[1].flag == 0x81);
}

TEST_CASE("media: a diskette with no identification module has no directory")
{
    Media m;
    auto flat = microcodeDiskette();
    std::fill(flat.begin() + static_cast<std::ptrdiff_t>(dataOffset(1, 0, 1)),
              flat.begin() + static_cast<std::ptrdiff_t>(dataOffset(1, 0, 2)), 0xF6);
    const fs::path plain = m.dir / "plain.img";
    Media::write(plain, flat);
    auto d = m.open(plain);
    CHECK_FALSE(MicrocodeDiskette::identify(*d).has_value());
    CHECK(contains(refusal([&] { monitor::media::disketteModules(*d, ""); }), "has no microcode module directory"));
}

TEST_CASE("media: diskette modules lists the directory and shows one module with its symbols")
{
    Media m;
    auto d = m.open(m.diskette);
    const std::string list = monitor::media::disketteModules(*d, "");
    CHECK(contains(list, "microcode modules on TEST01: TEST01    1.00  TEST IDENTIFICATION"));
    CHECK(contains(list, "2 modules"));
    CHECK(contains(list, "TEST01ID  ----  --   -"));
    CHECK(contains(list, "PROGA     8123  8F   N    01   4C00       8  01/0/03-01/0/03  TEST PROGRAM A"));
    const std::string one = monitor::media::disketteModules(*d, "8123");
    CHECK(contains(one, "module PROGA on TEST01"));
    CHECK(contains(one, "origin          4C00 (control storage page 4C, the transient area)"));
    CHECK(contains(one, "symbols         2; entries 1, references 1"));
    CHECK(contains(one, "40  ENTRYA    4C01  entry"));
    CHECK(contains(one, "81  OTHER     4C03  refers"));
    CHECK(contains(refusal([&] { monitor::media::disketteModules(*d, "NOPE"); }), "no module NOPE"));
}

TEST_CASE("media: diskette extract writes the records or the text")
{
    Media m;
    auto d = m.open(m.diskette);
    const fs::path rec = m.dir / "proga.rec", text = m.dir / "proga.bin";
    CHECK(contains(monitor::media::disketteExtract(*d, "PROGA", rec.string(), false), "512 bytes of records"));
    CHECK(contains(monitor::media::disketteExtract(*d, "PROGA", text.string(), true), "8 bytes of text"));
    const auto bytes = Media::read(text);
    REQUIRE(bytes.size() == 8);
    CHECK(bytes[0] == 0xA8);
    CHECK(bytes[7] == 0x03);
    CHECK(Media::read(rec).size() == 512);
}

TEST_CASE("media: dis cs module lists a diskette module at its linked addresses")
{
    Media m;
    auto d = m.open(m.diskette);
    const auto mod = monitor::media::findModule(d.get(), nullptr, "PROGA");
    CHECK(mod.origin == 0x4C00);
    const std::string text = monitor::media::disassembleModule(mod, 0x4C00, 16, processors::microcode::CspConvention::P3);
    CHECK(contains(text, "TEST01 PROGA (8123): 4 words linked at cs 4C00"));
    CHECK(contains(text, "4c00  a812"));
    CHECK(contains(text, "LI r0.high,12"));
    CHECK(contains(text, "4c03  0003"));
    CHECK(contains(refusal([&] {
                       monitor::media::disassembleModule(mod, 0x4C04, 1, processors::microcode::CspConvention::P3);
                   }),
                   "outside TEST01 PROGA"));
}

TEST_CASE("media: diskette vtoc and files read the label track")
{
    Media m;
    auto d = m.open(m.diskette);
    const std::string vtoc = monitor::media::disketteVtoc(*d);
    CHECK(contains(vtoc, "volume id       TEST01"));
    CHECK(contains(vtoc, "owner id        TESTOWNER"));
    CHECK(contains(vtoc, "code '2' = 512 bytes"));
    CHECK(contains(vtoc, "    8  DATA               01/0/01-74/1/15     00512  512"));
    CHECK(contains(vtoc, "    9  (deleted: D)"));
    const std::string files = monitor::media::disketteFiles(*d);
    CHECK(contains(files, "DATA               01/0/01     74/1/15        2220    1136640"));
    CHECK(contains(files, "microcode identification: TEST01"));
}

TEST_CASE("media: diskette map of a flat image and of a capture changed in memory")
{
    Media m;
    {
        auto d = m.open(m.diskette);
        const std::string flat = monitor::media::disketteMap(*d);
        CHECK(contains(flat, "8-inch, 77 cylinders x 2 heads, 1177344 bytes"));
        CHECK(contains(flat, "  image type      raw\n"));
    }
    auto d = m.open(m.imd, false);
    REQUIRE(d->isCapture());
    std::string before = monitor::media::disketteMap(*d);
    CHECK(contains(before, "deleted marks   1\n    00/0/09"));
    CHECK(contains(before, "capture faults  0"));
    CHECK(contains(before, "changed records 0"));
    std::vector<uint8_t> rec(512, 0x11);
    std::string why;
    REQUIRE(d->writeRecord(5, 1, 7, rec.data(), 512, why));
    const std::string after = monitor::media::disketteMap(*d);
    CHECK(contains(after, "changed records 1\n    05/1/07"));
    // The capture file is never written.
    CHECK(Media::read(m.imd) == capture(microcodeDiskette()));
}

TEST_CASE("media: lib cs lists the disk's load-module directory, named from the diskette")
{
    Media m;
    storage::DiskBackend disk(m.disk.string(), storage::VolumeMode::ReadOnly);
    auto d = m.open(m.diskette);
    const std::string list = monitor::media::controlStorageLibrary(disk, d.get(), "");
    CHECK(contains(list, "load-module directory at sector 65, 2 entries"));
    CHECK(contains(list, "8123     120    1  4C    08        1  PROGA     a microcode area"));
    CHECK(contains(list, "FEFE  limit 8191, control record at sector 1"));
    CHECK(contains(monitor::media::controlStorageLibrary(disk, nullptr, "8123"), "8123     120"));
    CHECK(contains(refusal([&] { monitor::media::controlStorageLibrary(disk, nullptr, "9999"); }), "no module 9999"));
    const fs::path out = m.dir / "8123.bin";
    CHECK(contains(monitor::media::controlStorageExtract(disk, "8123", out.string()), "sectors 120-120, 256 bytes"));
    CHECK(Media::read(out)[0] == 0xA8);
    // Without a diskette the module comes from the disk, at its page.
    const auto mod = monitor::media::findModule(nullptr, &disk, "8123");
    CHECK(mod.origin == 0x4C00);
    CHECK(contains(monitor::media::disassembleModule(mod, 0x4C00, 1, processors::microcode::CspConvention::P3),
                   "4c00  a812"));
}

TEST_CASE("media: a disk with no directory says so")
{
    Media m;
    const fs::path blank = m.dir / "blank.img";
    Media::write(blank, std::vector<uint8_t>(200 * 256, 0));
    storage::DiskBackend disk(blank.string(), storage::VolumeMode::ReadOnly);
    CHECK(contains(monitor::media::controlStorageLibrary(disk, nullptr, ""), "holds no load-module directory at sector 65"));
}

TEST_CASE("media: sector map and sector show the 21ED drives' writes, the ones held outside the volume too")
{
    Media m;
    const fs::path blank = m.dir / "blank.img";
    Media::write(blank, std::vector<uint8_t>(200 * 256, 0));
    storage::DiskBackend disk(blank.string(), storage::VolumeMode::ReadOnly);
    using processors::microcode::FixedDiskDrive;
    constexpr long long cylinder = FixedDiskDrive::kHeads * FixedDiskDrive::kSectorsPerTrack;
    monitor::media::FixedDiskStores stores;
    CHECK(contains(monitor::media::fixedDiskWrites(stores), "no 21ED drive has written a sector since power-on"));
    auto& store = stores[{0xB0, 1}];
    // Two data sectors the volume took, one it refused, and the CE cylinder's
    // first sector, written with a bad check field.
    store.written = {10, 11, 12, 444 * cylinder};
    store.sectors[12] = std::vector<uint8_t>(256, 0x5A);
    store.sectors[444 * cylinder] = std::vector<uint8_t>(256, 0xA5);
    store.badCheck = {444 * cylinder};
    const std::string map = monitor::media::fixedDiskWrites(stores);
    CHECK(contains(map, "21ED 30 MB drive, card B0 device 1: 4 sectors written, 2 held outside the volume, 1 with a bad check field"));
    CHECK(contains(map, "  0/0/10 - 0/0/12" + std::string(19, ' ') + "3  data            10-12                   1    0"));
    CHECK(contains(map, "444/0/0                           1  CE cylinder     -                       1    1"));
    CHECK(contains(monitor::media::sectorCommand(disk, {"show", "disk0", "map"}, &stores), "0/0/10 - 0/0/12"));
    CHECK(contains(refusal([&] { monitor::media::sectorCommand(disk, {"show", "disk0", "map"}); }), "needs a constructed microcode CSP"));
    // The refused write shows from the drive; its neighbour from the volume.
    const std::string two = monitor::media::sectorCommand(disk, {"show", "disk0", "sector", "11", "2"}, &stores);
    CHECK(contains(two, "-- sector 11 --\n000000  00"));
    CHECK(contains(two, "-- sector 12: held by the 21ED drive on card B0 device 1 (0/0/12, data), not the volume --\n000000  5a"));
    // The CE cylinder is past the end of the volume, and only the drive has it.
    CHECK(contains(monitor::media::sectorCommand(disk, {"show", "disk0", "sector", std::to_string(444 * cylinder)}, &stores),
                   "(444/0/0, CE cylinder), not the volume --\n000000  a5"));
    CHECK(contains(refusal([&] { monitor::media::sectorCommand(disk, {"show", "disk0", "sector", std::to_string(444 * cylinder)}); }),
                   "outside the volume"));
}

TEST_CASE("media: before IPL the commands read the attached images and construct nothing")
{
    Media m;
    monitor::SimulatorSession session;
    session.execute("set terminal multiplex off");
    CHECK(contains(refusal([&] { session.execute("show diskette0 modules"); }), "no diskette is attached"));
    CHECK(contains(refusal([&] { session.execute("show lib cs"); }), "no disk is attached"));
    session.execute("attach diskette0 " + m.diskette.string() + " ro");
    session.execute("attach disk0 " + m.disk.string() + " ro");
    CHECK(contains(output([&] { session.execute("show diskette0 modules"); }), "PROGA     8123"));
    CHECK(contains(output([&] { session.execute("vtoc diskette0"); }), "volume id       TEST01"));
    CHECK(contains(output([&] { session.execute("show lib cs"); }), "PROGA     a microcode area"));
    CHECK(contains(output([&] { session.execute("dis cs module PROGA"); }), "LI r0.high,12"));
    CHECK(contains(output([&] { session.execute("show disk0 sector 64"); }), "-- sector 64 --"));
    const fs::path out = m.dir / "offline.bin";
    CHECK(contains(output([&] { session.execute("extract diskette0 PROGA " + out.string() + " text"); }), "8 bytes of text"));
    CHECK(fs::file_size(out) == 8);
    const fs::path imd = m.dir / "exported.imd";
    CHECK(contains(output([&] { session.execute("export diskette0 " + imd.string()); }), "export diskette0: 154 tracks"));
    CHECK(contains(refusal([&] { session.execute("export diskette0 " + imd.string()); }), "exists; use --yes to replace it"));
    CHECK(contains(output([&] { session.execute("export diskette0 " + imd.string() + " --yes"); }), "154 tracks"));
    // Still no machine: a machine-only command is refused as before.
    CHECK(contains(refusal([&] { session.execute("dump 0"); }), "requires a constructed machine"));
    // The definition's diskette is ejected without a machine too.
    output([&] { session.execute("eject diskette0"); });
    CHECK(contains(refusal([&] { session.execute("show diskette0 files"); }), "no diskette is attached"));
}

TEST_CASE("diskette0: attach, eject, reset and quit warn about changes that are in memory only")
{
    Media m;
    const fs::path flat = m.dir / "warn.img";
    const fs::path imd = m.dir / "warn.imd";
    const fs::path other = m.dir / "other.img";
    const std::string lost = "diskette0: changes to the ImageDisk capture lost; use 'export diskette0' before eject";
    std::string atQuit;
    {
        auto session = std::make_unique<monitor::SimulatorSession>();
        session->execute("set terminal multiplex off");
        output([&] { session->execute("create disk0 " + (m.dir / "warn-disk.img").string() + " 30M"); });
        output([&] { session->execute("create diskette0 " + other.string() + " 8"); });
        output([&] { session->execute("eject diskette0"); });
        output([&] { session->execute("create diskette0 " + flat.string() + " 8"); });
        output([&] { session->execute("export diskette0 " + imd.string()); });
        output([&] { session->execute("attach diskette0 " + imd.string()); });
        output([&] { session->execute("ipl pause"); });
        // The drive's table names the image type and the access.
        CHECK(contains(output([&] { session->execute("show diskette0"); }),
                       "diskette drive: " + imd.string() + "\n  image type  ImageDisk\n  access      read-write\n"));
        // A write reaches the capture in memory, never its file.
        const auto change = [&] { output([&] { session->execute("write diskette0 2 0 1 C1C2C3"); }); };
        change();
        CHECK(contains(output([&] { session->execute("show diskette0"); }), "changes to the ImageDisk capture"));
        // A refused image leaves the diskette in the drive: nothing is lost yet.
        CHECK(!contains(output([&] { CHECK_THROWS(session->execute("attach diskette0 " + (m.dir / "none.img").string())); }), "lost"));
        CHECK(contains(output([&] { session->execute("attach diskette0 " + other.string()); }), lost));
        CHECK(contains(output([&] { session->execute("show diskette0"); }), "  image type  raw\n"));
        CHECK(!contains(output([&] { session->execute("attach diskette0 " + imd.string()); }), "lost"));
        change();
        CHECK(contains(output([&] { session->execute("eject diskette0"); }), lost));
        output([&] { session->execute("attach diskette0 " + imd.string()); });
        change();
        CHECK(contains(output([&] { session->execute("detach diskette0"); }), lost));
        output([&] { session->execute("attach diskette0 " + imd.string()); });
        change();
        CHECK(contains(output([&] { session->execute("reset --yes"); }), lost));
        output([&] { session->execute("ipl pause"); });
        change();
        atQuit = output([&] {
            session->execute("quit");
            session.reset();
        });
    }
    CHECK(contains(atQuit, lost));
}

TEST_CASE("media: completion offers the inspection forms")
{
    using monitor::CommandRegistry;
    auto has = [](const CommandRegistry::Completion& c, const std::string& w) {
        return std::find(c.words.begin(), c.words.end(), w) != c.words.end();
    };
    CHECK(has(CommandRegistry::complete({"show", "diskette0"}), "modules"));
    CHECK(has(CommandRegistry::complete({"show", "diskette0"}), "map"));
    CHECK(has(CommandRegistry::complete({"show", "lib"}), "cs"));
    CHECK(has(CommandRegistry::complete({"extract", "lib"}), "cs"));
    CHECK(has(CommandRegistry::complete({"dis", "cs"}), "module"));
    CHECK(CommandRegistry::complete({"extract", "diskette0", "PROGA"}).paths);
    CHECK(CommandRegistry::complete({"export", "diskette0"}).paths);
    CHECK(has(CommandRegistry::complete({"export", "diskette0", "x.imd"}), "--yes"));
    CHECK(has(CommandRegistry::complete({"extract"}), "snapshot"));
    CHECK(has(CommandRegistry::complete({"extract", "snapshot", "x.ckpt"}), "tape0.file"));
    CHECK(CommandRegistry::complete({"extract", "snapshot", "x.ckpt", "disk0"}).paths);
}

TEST_CASE("snapshot inspection: info, show and dump read a microcode machine's checkpoint from the file")
{
    Media m;
    // A ROS of our own: two loads, a store into word 0010, a loop.
    const fs::path ros = m.dir / "ros.bin";
    {
        std::vector<uint8_t> bytes;
        for (int i = 0; i < 4096; ++i) {
            const uint16_t w = i < static_cast<int>(kProgram.size()) ? kProgram[static_cast<std::size_t>(i)] : 0xBEA3;
            bytes.push_back(static_cast<uint8_t>(w >> 8));
            bytes.push_back(static_cast<uint8_t>(w));
        }
        Media::write(ros, bytes);
    }
    const fs::path ckpt = m.dir / "machine.ckpt";
    monitor::SimulatorSession session;
    session.execute("set terminal multiplex off");
    session.execute("set machine model 5362");
    session.execute("set machine csp-type microcode");
    session.execute("set machine csp-attachments none");
    session.execute("set firmware 5362 " + ros.string());
    output([&] { session.execute("create disk0 " + (m.dir / "c.img").string() + " 30M --yes"); });
    output([&] { session.execute("save snapshot " + (m.dir / "blank.ckpt").string()); });
    const std::string blank = output([&] { session.execute("show snapshot " + (m.dir / "blank.ckpt").string()); });
    CHECK(contains(blank, "not constructed"));
    CHECK(contains(refusal([&] { session.execute("dump snapshot " + (m.dir / "blank.ckpt").string() + " 0"); }),
                   "holds no constructed machine"));
    output([&] { session.execute("ipl pause"); });
    output([&] { session.execute("step 3"); });
    const std::string live = output([&] { session.execute("show csp"); });
    output([&] { session.execute("save snapshot " + ckpt.string()); });

    const std::string info = output([&] { session.execute("show snapshot " + ckpt.string()); });
    CHECK(contains(info, fmt::format("version {}", monitor::MachineSnapshot::kVersion)));
    CHECK(contains(info, "runtime.microcode"));
    CHECK(contains(info, "machine  model 5362, csp type microcode"));
    CHECK(contains(info, "constructed: microcode CSP (5362)"));
    CHECK(contains(info, "3 instructions"));
    // The registers read from the file are those `show csp` showed live.
    const std::string shown = output([&] { session.execute("show snapshot " + ckpt.string() + " csp"); });
    const auto line = live.find("\nlevel ");
    REQUIRE(line != std::string::npos);
    const auto from = line + 1;
    const auto to = live.find("channel:", from);
    CHECK(contains(shown, live.substr(from, to == std::string::npos ? std::string::npos : to - from)));
    CHECK(contains(shown, "LSR 00: 1234"));
    const std::string cs = output([&] { session.execute("dump snapshot " + ckpt.string() + " cs 0 10"); });
    CHECK(contains(cs, "0000  a812 a034 e810 0003 bea3"));
    CHECK(contains(cs, "0008 "));
    CHECK(contains(output([&] { session.execute("dump snapshot " + ckpt.string() + " 0 10"); }), "000000  00"));
    CHECK(contains(output([&] { session.execute("show snapshot " + ckpt.string() + " cpu"); }), "IAR 0000"));
    CHECK(contains(output([&] { session.execute("show snapshot " + ckpt.string() + " disk"); }),
                   "no 21ED drive has written a sector since power-on"));
    CHECK(contains(refusal([&] { session.execute("show snapshot " + ckpt.string() + " csp:c0"); }),
                   "no controller processor at C0"));
    CHECK(contains(refusal([&] { session.execute("dump snapshot " + ckpt.string() + " cs FFF0 20"); }),
                   "outside 10000 words"));
    // The constructed machine's fixed disk comes out of its checkpoint too.
    const fs::path disk = m.dir / "from-ckpt.img";
    output([&] { session.execute("extract snapshot " + ckpt.string() + " disk0 " + disk.string()); });
    CHECK(fs::file_size(disk) == fs::file_size(m.dir / "c.img"));
    CHECK(fileBytes(disk) == fileBytes(m.dir / "c.img"));
}

namespace {

// One line run from a command file: a confirmation is refused, never asked.
void fromFile(monitor::SimulatorSession& session, const fs::path& dir, const std::string& line)
{
    const fs::path file = dir / "commands.sim";
    {
        std::ofstream out(file, std::ios::binary);
        out << line << "\n";
    }
    session.executeFile(file.string(), false);
}

}  // namespace

TEST_CASE("snapshot extract: a checkpoint's disk, diskette and one-file tape come out as they went in")
{
    Media m;
    // A one-record SIMH tape of our own, then a tape mark.
    const fs::path tape = m.dir / "t.tap";
    Media::write(tape, {4, 0, 0, 0, 'a', 'b', 'c', 'd', 4, 0, 0, 0, 0, 0, 0, 0});
    const fs::path ckpt = m.dir / "media.ckpt";
    monitor::SimulatorSession session;
    session.execute("set terminal multiplex off");
    session.execute("attach disk0 " + m.disk.string());
    session.execute("attach diskette0 " + m.diskette.string());
    session.execute("attach tape0 " + tape.string());
    output([&] { session.execute("save snapshot " + ckpt.string()); });

    // `show snapshot` names the sections that can be written out.
    const std::string info = output([&] { session.execute("show snapshot " + ckpt.string()); });
    for (const char* s : {"disk0", "diskette0", "tape0.file"})
        CHECK(contains(info, std::string("  ") + s + " "));
    CHECK(contains(info, "(extractable)"));
    CHECK(contains(info, "extract snapshot <file> <section> <out>"));
    // The folder-tape section holds only its "no folder" flag here.
    const auto tapeLine = info.find("  tape0  ");
    REQUIRE(tapeLine != std::string::npos);
    CHECK_FALSE(contains(info.substr(tapeLine, info.find('\n', tapeLine) - tapeLine), "extractable"));

    const fs::path disk = m.dir / "out-disk.img";
    const std::string said = output([&] { session.execute("extract snapshot " + ckpt.string() + " disk0 " + disk.string()); });
    CHECK(contains(said, fmt::format("extracted disk0 from {}: {} bytes to", ckpt.string(), fs::file_size(m.disk))));
    CHECK(fileBytes(disk) == fileBytes(m.disk));
    const fs::path floppy = m.dir / "out-diskette.img";
    output([&] { session.execute("extract snapshot " + ckpt.string() + " diskette0 " + floppy.string()); });
    CHECK(fileBytes(floppy) == fileBytes(m.diskette));
    const fs::path tapeOut = m.dir / "out.tap";
    CHECK(contains(output([&] { session.execute("extract snapshot " + ckpt.string() + " tape0.file " + tapeOut.string()); }),
                   "tape0.file (.tap image)"));
    CHECK(fileBytes(tapeOut) == fileBytes(tape));

    // An existing output is kept without --yes, and replaced with it.
    Media::write(floppy, {1, 2, 3});
    CHECK_THROWS_WITH(fromFile(session, m.dir, "extract snapshot " + ckpt.string() + " diskette0 " + floppy.string()),
                      doctest::Contains("exists and will be replaced"));
    CHECK(fileBytes(floppy) == std::vector<uint8_t>{1, 2, 3});
    fromFile(session, m.dir, "extract snapshot " + ckpt.string() + " diskette0 " + floppy.string() + " --yes");
    CHECK(fileBytes(floppy) == fileBytes(m.diskette));
    // Nothing half-written is left beside it.
    for (const auto& e : fs::directory_iterator(m.dir)) CHECK_FALSE(contains(e.path().filename().string(), ".part-"));

    // A section that is not a medium, and a medium the checkpoint lacks.
    CHECK(contains(refusal([&] { session.execute("extract snapshot " + ckpt.string() + " definition " + (m.dir / "x").string()); }),
                   "definition is not a media section"));
    CHECK(contains(refusal([&] { session.execute("extract snapshot " + ckpt.string() + " disk1 " + (m.dir / "x").string()); }),
                   "disk1 is not a media section"));
    CHECK(contains(refusal([&] { session.execute("extract snapshot " + ckpt.string() + " tape0 " + (m.dir / "x").string()); }),
                   "tape is a single-file image; extract tape0.file"));
    CHECK_FALSE(fs::exists(m.dir / "x"));
    CHECK(contains(refusal([&] { session.execute("extract snapshot " + ckpt.string() + " disk0"); }), "extract snapshot <checkpoint>"));
}

TEST_CASE("snapshot extract: a folder tape comes out as a folder")
{
    Media m;
    const fs::path tape = m.dir / "tapedir";
    fs::create_directories(tape / "sub");
    Media::write(tape / "one.bin", {1, 2, 3, 4, 5});
    Media::write(tape / "sub" / "two.bin", {9, 8, 7});
    const fs::path ckpt = m.dir / "folder.ckpt";
    monitor::SimulatorSession session;
    session.execute("set terminal multiplex off");
    session.execute("attach disk0 " + m.disk.string());
    session.execute("attach tape0 " + tape.string());
    output([&] { session.execute("save snapshot " + ckpt.string()); });
    const fs::path out = m.dir / "tape-out";
    CHECK(contains(output([&] { session.execute("extract snapshot " + ckpt.string() + " tape0 " + out.string()); }),
                   "2 files, 8 bytes, to folder"));
    CHECK(fileBytes(out / "one.bin") == fileBytes(tape / "one.bin"));
    CHECK(fileBytes(out / "sub" / "two.bin") == fileBytes(tape / "sub" / "two.bin"));
    CHECK(contains(refusal([&] { session.execute("extract snapshot " + ckpt.string() + " diskette0 " + (m.dir / "f").string()); }),
                   "holds no diskette"));
    CHECK(contains(refusal([&] { session.execute("extract snapshot " + ckpt.string() + " tape0.file " + (m.dir / "f").string()); }),
                   "tape is a folder; extract tape0"));
    // Replacing the folder with --yes leaves only the extracted members.
    Media::write(out / "stale.bin", {0});
    fromFile(session, m.dir, "extract snapshot " + ckpt.string() + " tape0 " + out.string() + " --yes");
    CHECK_FALSE(fs::exists(out / "stale.bin"));
    CHECK(fs::exists(out / "one.bin"));
}
