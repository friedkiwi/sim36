// The hardware CSP's IPL ROS files: the table, the FAT12 reader, the
// extraction from a ZIP -> ImageDisk -> FAT12 diskette, the locator's lookup
// order and verification policy, the download through an injected fetcher,
// and the monitor's `show firmware` / `set firmware` commands.
//
// Everything here is synthetic: fake ROMs of the right sizes, a diskette and
// a ZIP built by the test, and expected hashes computed from them.  No IBM
// bytes, and no network: the fetcher is a function that copies a file.
#include <doctest/doctest.h>

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <mz.h>
#include <mz_os.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include "Configuration/ConfigError.h"
#include "Configuration/EmulatorConfig.h"
#include "Firmware/FirmwareExtract.h"
#include "Firmware/FirmwareLocator.h"
#include "Firmware/FirmwareTable.h"
#include "Host/HostFile.h"
#include "Install/ImageDisk.h"
#include "Install/MediaCache.h"
#include "Install/Sha256.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"

using namespace sim36;
using namespace sim36::firmware;
namespace fs = std::filesystem;

namespace {

struct Scratch {
    fs::path path;
    Scratch()
    {
        path = host::HostFile::temporaryDirectory() / ("sim36-firmware-test-" + host::HostFile::randomHex(12));
        fs::create_directories(path);
    }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// Runs the test with the current folder set to `folder`, and puts the old
// one back afterwards.
struct InFolder {
    fs::path previous;
    explicit InFolder(const fs::path& folder) : previous(fs::current_path()) { fs::current_path(folder); }
    ~InFolder()
    {
        std::error_code ec;
        fs::current_path(previous, ec);
    }
    InFolder(const InFolder&) = delete;
    InFolder& operator=(const InFolder&) = delete;
};

void writeFile(const fs::path& p, const std::vector<uint8_t>& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<uint8_t> readFile(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string sha(const std::vector<uint8_t>& b)
{
    install::Sha256 h;
    h.update(b.data(), b.size());
    return h.finishHex();
}

// A fake ROM: a recognisable pattern, never IBM code.
std::vector<uint8_t> fakeRom(std::size_t bytes, uint8_t seed)
{
    std::vector<uint8_t> b(bytes);
    for (std::size_t i = 0; i < bytes; ++i) b[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
    return b;
}

void writeZip(const fs::path& p, const std::map<std::string, std::vector<uint8_t>>& entries)
{
    void* w = mz_zip_writer_create();
    REQUIRE(w != nullptr);
    REQUIRE(mz_zip_writer_open_file(w, p.u8string().c_str(), 0, 0) == MZ_OK);
    for (const auto& e : entries) {
        mz_zip_file info{};
        info.filename = e.first.c_str();
        info.compression_method = MZ_COMPRESS_METHOD_DEFLATE;
        info.modified_date = std::time(nullptr);
        info.version_madeby = MZ_VERSION_MADEBY;
        REQUIRE(mz_zip_writer_add_buffer(w, const_cast<uint8_t*>(e.second.data()),
                                         static_cast<int32_t>(e.second.size()), &info) == MZ_OK);
    }
    REQUIRE(mz_zip_writer_close(w) == MZ_OK);
    mz_zip_writer_delete(&w);
}

// ---- a 360 KB PC-DOS diskette: 40 x 2 x 9 sectors of 512 bytes, FAT12
// with 2-sector clusters, two FATs of 2 sectors, a 112-entry root.
struct Fat12Builder {
    static constexpr std::size_t kSector = 512, kTotal = 720, kFatAt = 1, kFatSectors = 2, kRootAt = 5,
                                 kDataAt = 12, kCluster = 1024;
    std::vector<uint8_t> image = std::vector<uint8_t>(kSector * kTotal, 0xF6);
    int entries = 0;

    Fat12Builder()
    {
        uint8_t* b = image.data();
        std::fill(b, b + kSector * kDataAt, 0);
        b[0] = 0xEB; b[1] = 0x34; b[2] = 0x90;
        std::copy_n("SYNTH1.0", 8, reinterpret_cast<char*>(b + 3));
        auto le16 = [&](std::size_t at, unsigned v) {
            b[at] = static_cast<uint8_t>(v & 0xFF);
            b[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        };
        le16(11, kSector);
        b[13] = 2;
        le16(14, 1);
        b[16] = 2;
        le16(17, 112);
        le16(19, kTotal);
        b[21] = 0xFD;
        le16(22, kFatSectors);
        le16(24, 9);
        le16(26, 2);
        b[510] = 0x55; b[511] = 0xAA;
        setFat(0, 0xFFD);
        setFat(1, 0xFFF);
    }
    void setFat(unsigned c, unsigned v)
    {
        for (std::size_t copy = 0; copy < 2; ++copy) {
            uint8_t* fat = image.data() + (kFatAt + copy * kFatSectors) * kSector;
            const std::size_t o = c * 3 / 2;
            if (c & 1) {
                fat[o] = static_cast<uint8_t>((fat[o] & 0x0F) | ((v & 0x0F) << 4));
                fat[o + 1] = static_cast<uint8_t>(v >> 4);
            } else {
                fat[o] = static_cast<uint8_t>(v & 0xFF);
                fat[o + 1] = static_cast<uint8_t>((fat[o + 1] & 0xF0) | ((v >> 8) & 0x0F));
            }
        }
    }
    // A root directory entry; `name` and `ext` blank padded.  The file is
    // written to `clusters` in that order, which need not be contiguous.
    void entry(const std::string& name, const std::string& ext, uint8_t attributes, unsigned first, uint32_t bytes)
    {
        uint8_t* e = image.data() + kRootAt * kSector + 32 * entries++;
        std::fill(e, e + 11, ' ');
        std::copy(name.begin(), name.end(), e);
        std::copy(ext.begin(), ext.end(), e + 8);
        e[11] = attributes;
        e[26] = static_cast<uint8_t>(first & 0xFF);
        e[27] = static_cast<uint8_t>((first >> 8) & 0xFF);
        for (int i = 0; i < 4; ++i) e[28 + i] = static_cast<uint8_t>(bytes >> (8 * i));
    }
    void file(const std::string& name, const std::string& ext, const std::vector<uint8_t>& bytes,
              const std::vector<unsigned>& clusters)
    {
        entry(name, ext, 0x20, clusters.empty() ? 0 : clusters[0], static_cast<uint32_t>(bytes.size()));
        for (std::size_t i = 0; i < clusters.size(); ++i) {
            setFat(clusters[i], i + 1 < clusters.size() ? clusters[i + 1] : 0xFFF);
            const std::size_t at = kDataAt * kSector + (clusters[i] - 2) * kCluster;
            const std::size_t from = i * kCluster;
            for (std::size_t k = 0; k < kCluster && from + k < bytes.size(); ++k) image[at + k] = bytes[from + k];
        }
    }
};

// The flat image as an ImageDisk capture: tracks in (cylinder, head) order,
// 9 sectors of 512 bytes (size code 2), every sector stored in full.
std::vector<uint8_t> toImd(const std::vector<uint8_t>& flat)
{
    const std::string comment = "IMD 1.18: 23/12/2026 synthetic PC-DOS diskette\r\n";
    std::vector<uint8_t> b(comment.begin(), comment.end());
    b.push_back(0x1A);
    std::size_t at = 0;
    for (int c = 0; c < 40; ++c)
        for (int h = 0; h < 2; ++h) {
            b.insert(b.end(), {5, static_cast<uint8_t>(c), static_cast<uint8_t>(h), 9, 2});
            for (int s = 1; s <= 9; ++s) b.push_back(static_cast<uint8_t>(s));
            for (int s = 0; s < 9; ++s) {
                b.push_back(1);
                b.insert(b.end(), flat.begin() + static_cast<std::ptrdiff_t>(at),
                         flat.begin() + static_cast<std::ptrdiff_t>(at + 512));
                at += 512;
            }
        }
    return b;
}

// A 5364-shaped entry whose download is a ZIP holding an ImageDisk diskette.
RosImage diskEntry(const std::vector<uint8_t>& rom, const fs::path& zip)
{
    RosImage r;
    r.model = "5364";
    r.fileName = "ROS.CSP";
    r.fileBytes = static_cast<long long>(rom.size());
    r.fileSha256 = sha(rom);
    r.description = "synthetic";
    const std::vector<uint8_t> z = readFile(zip);
    r.download = {"T.zip", "https://example.invalid/T.zip", sha(z), static_cast<long long>(z.size())};
    r.zipMember = "T/DISK.IMD";
    r.diskette = DisketteFormat::ImageDisk;
    r.disketteFile = "ROS.CSP";
    r.rosOffset = 0;
    r.rosBytes = rom.size();
    r.loadAddress = 0;
    return r;
}

// A 5363-shaped entry: a plain file, of which only the upper half is the ROS.
RosImage plainEntry(const std::vector<uint8_t>& rom)
{
    RosImage r;
    r.model = "5363";
    r.fileName = "ROM.bin";
    r.fileBytes = static_cast<long long>(rom.size());
    r.fileSha256 = sha(rom);
    r.description = "synthetic";
    r.download = {"ROM.bin", "https://example.invalid/ROM.bin", r.fileSha256, r.fileBytes};
    r.rosOffset = rom.size() / 2;
    r.rosBytes = rom.size() / 2;
    r.loadAddress = 0x0100;
    return r;
}

void quiet(const std::string&) {}

}  // namespace

// ---------------------------------------------------------------- the table

TEST_CASE("firmware table: every entry is consistent and pinned")
{
    for (const RosImage& r : rosImages()) {
        CAPTURE(r.model);
        CHECK(checkRosImage(r).empty());
        CHECK(r.download.url.rfind("https://www.bitsavers.org/", 0) == 0);
    }
    REQUIRE(findRosImage("5362") != nullptr);
    REQUIRE(findRosImage("5363") != nullptr);
    REQUIRE(findRosImage("5364") != nullptr);
    CHECK(findRosImage("advanced36") == nullptr);
    CHECK(findRosImage("nosuch") == nullptr);

    const RosImage& r5362 = *findRosImage("5362");
    CHECK(r5362.fileName == "8264791.bin");
    CHECK(r5362.fileBytes == 8192);
    CHECK(r5362.rosOffset == 0);
    CHECK(r5362.rosWords() == 0x1000);

    // The 5363 ROM: only bytes 2000-3FFF are CSP code, loaded at CS 0000.
    const RosImage& r5363 = *findRosImage("5363");
    CHECK(r5363.fileName == "92X7338.bin");
    CHECK(r5363.fileBytes == 32768);
    CHECK(r5363.rosOffset == 0x2000);
    CHECK(r5363.rosBytes == 0x2000);
    CHECK(r5363.loadAddress == 0x0000);

    const RosImage& r5364 = *findRosImage("5364");
    CHECK(r5364.fileName == "S36ROS.CSP");
    CHECK(r5364.fileBytes == 10240);
    CHECK(r5364.rosWords() == 0x1400);
    CHECK(r5364.zipMember == "S36-5.25/PCCODE1.IMD");
    CHECK(r5364.diskette == DisketteFormat::ImageDisk);
    CHECK(r5364.disketteFile == "S36ROS.CSP");
    // The same archive autoinstall's SSP 5.1 release downloads: one copy in
    // the media cache serves both.
    CHECK(r5364.download.name == "S36-5.25.zip");
}

TEST_CASE("firmware table: the consistency check finds a bad entry")
{
    RosImage r = plainEntry(fakeRom(64, 1));
    CHECK(checkRosImage(r).empty());
    RosImage odd = r;
    odd.rosOffset = 1;
    CHECK_FALSE(checkRosImage(odd).empty());
    RosImage past = r;
    past.rosBytes = 64;
    CHECK_FALSE(checkRosImage(past).empty());
    RosImage http = r;
    http.download.url = "http://example.invalid/ROM.bin";
    CHECK_FALSE(checkRosImage(http).empty());
    RosImage unsafe = diskEntry(fakeRom(64, 1), {});
    unsafe.zipMember = "../x.IMD";
    CHECK_FALSE(checkRosImage(unsafe).empty());
}

// ---------------------------------------------------------------- FAT12

TEST_CASE("FAT12: root directory files follow their cluster chains, fragmented or not")
{
    Fat12Builder d;
    const std::vector<uint8_t> a = fakeRom(10240, 3);
    const std::vector<uint8_t> small = {'h', 'i'};
    d.entry("SYNTH", "", 0x08, 0, 0);   // volume label: not a file
    d.file("AUTOEXEC", "BAT", small, {2});
    d.file("ROS", "CSP", a, {10, 11, 12, 30, 31, 5, 6, 7, 8, 9});   // 10 clusters, three runs
    d.entry("SUBDIR", "", 0x10, 3, 0);
    d.file("EMPTY", "TXT", {}, {});

    const Fat12Volume v(d.image);
    const std::vector<Fat12Volume::Entry> files = v.files();
    REQUIRE(files.size() == 3);
    CHECK(files[0].name == "AUTOEXEC.BAT");
    CHECK(files[1].name == "ROS.CSP");
    CHECK(files[1].bytes == 10240);
    CHECK(files[2].name == "EMPTY.TXT");
    CHECK(v.read("ros.csp") == a);
    CHECK(v.read("AUTOEXEC.BAT") == small);
    CHECK(v.read("EMPTY.TXT").empty());
    CHECK_THROWS_WITH_AS(v.read("MISSING.CSP"), doctest::Contains("not in the diskette's root"), FirmwareError);
    CHECK_THROWS_AS(v.read("SUBDIR"), FirmwareError);
}

TEST_CASE("FAT12: a damaged volume or chain is refused, never followed out of the image")
{
    CHECK_THROWS_AS(Fat12Volume(std::vector<uint8_t>(100)), FirmwareError);
    CHECK_THROWS_AS(Fat12Volume(std::vector<uint8_t>(368640, 0)), FirmwareError);   // no BPB
    {
        Fat12Builder d;
        d.image.resize(100 * 512);   // the BPB claims 720 sectors
        CHECK_THROWS_WITH_AS(Fat12Volume(d.image), doctest::Contains("claims"), FirmwareError);
    }
    {
        Fat12Builder d;
        d.file("LOOP", "BIN", fakeRom(4096, 1), {2, 3, 4, 5});
        d.setFat(3, 2);   // 2 -> 3 -> 2 ...
        CHECK_THROWS_AS(Fat12Volume(d.image).read("LOOP.BIN"), FirmwareError);
    }
    {
        Fat12Builder d;
        d.file("FAR", "BIN", fakeRom(2048, 1), {2, 3});
        d.setFat(2, 0x500);   // past the volume's 354 clusters
        CHECK_THROWS_WITH_AS(Fat12Volume(d.image).read("FAR.BIN"), doctest::Contains("leaves the volume"),
                             FirmwareError);
    }
    {
        Fat12Builder d;
        d.file("SHORT", "BIN", fakeRom(4096, 1), {2, 3, 4, 5});
        d.setFat(3, 0xFFF);   // ends after 2 of 4 clusters
        CHECK_THROWS_WITH_AS(Fat12Volume(d.image).read("SHORT.BIN"), doctest::Contains("ends early"),
                             FirmwareError);
    }
    {
        Fat12Builder d;
        d.entry("HUGE", "BIN", 0x20, 2, 0x7FFFFFFF);
        CHECK_THROWS_AS(Fat12Volume(d.image).read("HUGE.BIN"), FirmwareError);
    }
}

// ---------------------------------------------------------------- extraction

TEST_CASE("extraction: ZIP -> ImageDisk -> FAT12 gives the intact file, as do the pieces a user holds")
{
    Scratch dir;
    const std::vector<uint8_t> rom = fakeRom(10240, 9);
    Fat12Builder d;
    d.file("README", "TXT", {'x'}, {2});
    d.file("ROS", "CSP", rom, {3, 4, 5, 6, 7, 20, 21, 22, 23, 24});
    const std::vector<uint8_t> imd = toImd(d.image);
    REQUIRE(install::ImageDisk::toFlat(imd, false).image == d.image);
    const fs::path zip = dir.path / "T.zip";
    writeZip(zip, {{"T/DISK.IMD", imd}, {"T/OTHER.IMD", {1, 2, 3}}});
    const RosImage r = diskEntry(rom, zip);

    CHECK(extractIntact(r, zip.u8string()) == rom);
    CHECK(extractFromLocal(r, zip.u8string()) == rom);
    writeFile(dir.path / "DISK.IMD", imd);
    CHECK(extractFromLocal(r, (dir.path / "DISK.IMD").u8string()) == rom);
    writeFile(dir.path / "disk.img", d.image);
    CHECK(extractFromLocal(r, (dir.path / "disk.img").u8string()) == rom);
    writeFile(dir.path / "ROS.CSP", rom);
    CHECK(extractFromLocal(r, (dir.path / "ROS.CSP").u8string()) == rom);

    RosImage wrongMember = r;
    wrongMember.zipMember = "T/MISSING.IMD";
    CHECK_THROWS_AS(extractIntact(wrongMember, zip.u8string()), FirmwareError);
    RosImage wrongFile = r;
    wrongFile.disketteFile = "NOPE.CSP";
    CHECK_THROWS_WITH_AS(extractIntact(wrongFile, zip.u8string()), doctest::Contains("T/DISK.IMD"), FirmwareError);
    // A plain-file entry takes only the file itself.
    const RosImage plain = plainEntry(fakeRom(64, 1));
    CHECK_THROWS_AS(extractFromLocal(plain, zip.u8string()), FirmwareError);
}

// ---------------------------------------------------------------- the locator

TEST_CASE("locator: the configured path, then the folder, then missing")
{
    Scratch dir;
    const std::vector<uint8_t> rom = fakeRom(64, 5);
    const RosImage r = plainEntry(rom);
    const fs::path folder = dir.path / "here";
    fs::create_directories(folder);
    const FirmwareLocator locator(folder.u8string());

    RosLookup l = locator.locate(r, "");
    CHECK(l.source == RosSource::Missing);
    CHECK_FALSE(l.found());
    CHECK(l.problem.empty());
    CHECK(l.path == (folder / "ROM.bin").u8string());
    CHECK_THROWS_AS(FirmwareLocator::load(l), FirmwareError);

    writeFile(folder / "ROM.bin", rom);
    l = locator.locate(r, "");
    CHECK(l.source == RosSource::Folder);
    CHECK(l.found());
    CHECK(l.hashMatches());
    const RosLoad load = FirmwareLocator::load(l);
    CHECK(load.loadAddress == 0x0100);
    REQUIRE(load.words.size() == 16);
    // Big-endian words of bytes 32..63 only.
    CHECK(load.words[0] == (rom[32] << 8 | rom[33]));
    CHECK(load.words[15] == (rom[62] << 8 | rom[63]));

    // A configured path wins, and a missing one is an error, not a fall-back.
    const fs::path other = dir.path / "mine.bin";
    std::vector<uint8_t> own = rom;
    own[40] ^= 0xFF;
    writeFile(other, own);
    l = locator.locate(r, other.u8string());
    CHECK(l.source == RosSource::Configured);
    CHECK(l.found());
    // Another revision or the user's own dump: used, with a note.
    CHECK_FALSE(l.hashMatches());
    CHECK(l.describe().find("differs from the bitsavers copy") != std::string::npos);
    CHECK(FirmwareLocator::load(l).words[4] == (own[40] << 8 | own[41]));

    l = locator.locate(r, (dir.path / "gone.bin").u8string());
    CHECK_FALSE(l.found());
    CHECK(l.problem.find("set firmware 5363 default") != std::string::npos);

    // The wrong size cannot hold the ROS at its byte range: refused.
    writeFile(other, fakeRom(48, 5));
    l = locator.locate(r, other.u8string());
    CHECK_FALSE(l.found());
    CHECK(l.problem.find("48 bytes") != std::string::npos);
    CHECK_THROWS_AS(FirmwareLocator::load(l), FirmwareError);
}

TEST_CASE("locator: require asks before downloading, and a no leaves the network alone")
{
    Scratch dir;
    const std::vector<uint8_t> rom = fakeRom(10240, 11);
    Fat12Builder d;
    d.file("ROS", "CSP", rom, {2, 3, 4, 5, 6, 7, 8, 9, 10, 11});
    const fs::path server = dir.path / "server.zip";
    writeZip(server, {{"T/DISK.IMD", toImd(d.image)}});
    const RosImage r = diskEntry(rom, server);
    const fs::path folder = dir.path / "here";
    fs::create_directories(folder);
    const FirmwareLocator locator(folder.u8string());

    int fetches = 0;
    auto fetcher = [&](const std::string& url, const std::string& part) {
        ++fetches;
        CHECK(url == "https://example.invalid/T.zip");
        fs::copy_file(server, fs::u8path(part), fs::copy_options::overwrite_existing);
    };
    install::MediaCache cache((dir.path / "cache").u8string(), fetcher, quiet);
    std::vector<std::string> lines;
    auto progress = [&](const std::string& l) { lines.push_back(l); };

    std::string asked;
    auto no = [&](const std::string& q) {
        asked = q;
        return false;
    };
    try {
        locator.require(r, "", no, cache, progress);
        FAIL("no error");
    } catch (const FirmwareError& e) {
        const std::string m = e.what();
        CHECK(m.find("ROS.CSP") != std::string::npos);
        CHECK(m.find("https://example.invalid/T.zip") != std::string::npos);
        CHECK(m.find((folder / "ROS.CSP").u8string()) != std::string::npos);
        CHECK(m.find("fetch firmware 5364") != std::string::npos);
    }
    CHECK(asked.find("download https://example.invalid/T.zip") != std::string::npos);
    CHECK(fetches == 0);
    CHECK_FALSE(fs::exists(folder / "ROS.CSP"));

    auto yes = [](const std::string&) { return true; };
    const RosLoad load = locator.require(r, "", yes, cache, progress);
    CHECK(fetches == 1);
    CHECK(load.lookup.source == RosSource::Folder);
    CHECK(load.lookup.hashMatches());
    CHECK(load.words.size() == 0x1400);
    CHECK(load.words[0] == (rom[0] << 8 | rom[1]));
    // The intact file is in the folder, the download in the cache.
    CHECK(readFile(folder / "ROS.CSP") == rom);
    CHECK(fs::exists(dir.path / "cache" / "downloads" / "T.zip"));

    // Found now: nobody is asked again, and nothing is fetched.
    auto never = [](const std::string&) -> bool {
        FAIL("asked");
        return false;
    };
    CHECK(locator.require(r, "", never, cache, progress).words.size() == 0x1400);
    CHECK(fetches == 1);

    // Another folder, the same cache: extracted with no download.
    const FirmwareLocator second((dir.path / "second").u8string());
    install::MediaCache offline((dir.path / "cache").u8string(), nullptr, quiet);
    CHECK(readFile(fs::u8path(second.fetch(r, offline, progress))) == rom);
    // An empty cache with downloads off says where to put the download.
    install::MediaCache empty((dir.path / "empty").u8string(), nullptr, quiet);
    CHECK_THROWS_WITH_AS(FirmwareLocator((dir.path / "third").u8string()).fetch(r, empty, progress),
                         doctest::Contains("downloads are off"), FirmwareError);
}

TEST_CASE("locator: what fetch writes must be the pinned file, and a user's file is never overwritten")
{
    Scratch dir;
    const std::vector<uint8_t> rom = fakeRom(64, 13);
    const fs::path server = dir.path / "server.bin";
    writeFile(server, rom);
    RosImage r = plainEntry(rom);
    auto fetcher = [&](const std::string&, const std::string& part) {
        fs::copy_file(server, fs::u8path(part), fs::copy_options::overwrite_existing);
    };
    const fs::path folder = dir.path / "here";
    const FirmwareLocator locator(folder.u8string());

    // A download that is not the pinned file is discarded by the cache.
    RosImage changed = r;
    changed.download.sha256 = std::string(64, '0');
    changed.fileSha256 = changed.download.sha256;
    install::MediaCache cache((dir.path / "cache").u8string(), fetcher, quiet);
    CHECK_THROWS_WITH_AS(locator.fetch(changed, cache, nullptr), doctest::Contains("SHA-256 mismatch"),
                         FirmwareError);
    CHECK_FALSE(fs::exists(folder / "ROM.bin"));

    // A file of the user's own under the well-known name stays.
    fs::create_directories(folder);
    std::vector<uint8_t> own = rom;
    own[0] ^= 1;
    writeFile(folder / "ROM.bin", own);
    CHECK_THROWS_WITH_AS(locator.fetch(r, cache, nullptr), doctest::Contains("move it away"), FirmwareError);
    CHECK(readFile(folder / "ROM.bin") == own);

    // installFrom checks the pinned hash too.
    fs::remove(folder / "ROM.bin");
    writeFile(dir.path / "copy.bin", own);
    CHECK_THROWS_WITH_AS(locator.installFrom(r, (dir.path / "copy.bin").u8string(), nullptr),
                         doctest::Contains("nothing was written"), FirmwareError);
    CHECK_FALSE(fs::exists(folder / "ROM.bin"));
    writeFile(dir.path / "copy.bin", rom);
    CHECK(locator.installFrom(r, (dir.path / "copy.bin").u8string(), nullptr) == (folder / "ROM.bin").u8string());
    CHECK(readFile(folder / "ROM.bin") == rom);
    // Leftovers of the write are gone.
    int names = 0;
    for (const auto& e : fs::directory_iterator(folder)) names += e.path().filename() == "ROM.bin" ? 1 : 100;
    CHECK(names == 1);
}

// ---------------------------------------------------------------- the monitor

TEST_CASE("firmware command: from a command file a missing ROS is an error naming the file, never a prompt")
{
    Scratch dir;
    const InFolder here(dir.path);
    monitor::SimulatorSession s;
    s.execute("set autoinstall cache \"" + (dir.path / "cache").u8string() + "\"");
    const fs::path script = dir.path / "load.sim";
    {
        std::ofstream out(script);
        out << "load firmware 5364\n";
    }
    try {
        s.executeFile(script.u8string(), false);
        FAIL("no error");
    } catch (const std::exception& e) {
        const std::string m = e.what();
        CHECK(m.find("S36ROS.CSP") != std::string::npos);
        CHECK(m.find("10240 bytes") != std::string::npos);
        CHECK(m.find("https://www.bitsavers.org/bits/IBM/System_36/5363/S36-5.25.zip") != std::string::npos);
        CHECK(m.find("load firmware 5364 --yes") != std::string::npos);
    }
    CHECK_FALSE(fs::exists(dir.path / "cache" / "downloads"));
    CHECK_FALSE(fs::exists(dir.path / "S36ROS.CSP"));

    // The well-known file in the current folder is picked up by default; a
    // copy whose hash is not the bitsavers one is used as supplied.
    const std::vector<uint8_t> fake = fakeRom(10240, 17);
    writeFile(dir.path / "S36ROS.CSP", fake);
    REQUIRE_NOTHROW(s.executeFile(script.u8string(), false));
    const RosLoad load = s.requireRos("5364", false);
    CHECK(load.lookup.source == RosSource::Folder);
    CHECK_FALSE(load.lookup.hashMatches());
    REQUIRE(load.words.size() == 0x1400);
    CHECK(load.words[1] == (fake[2] << 8 | fake[3]));
    CHECK_NOTHROW(s.execute("show firmware"));
    CHECK_NOTHROW(s.execute("show firmware 5364"));

    // 5363: only bytes 2000-3FFF of the ROM.
    const std::vector<uint8_t> rom5363 = fakeRom(32768, 19);
    writeFile(dir.path / "92X7338.bin", rom5363);
    const RosLoad half = s.requireRos("5363", false);
    REQUIRE(half.words.size() == 0x1000);
    CHECK(half.loadAddress == 0);
    CHECK(half.words[0] == (rom5363[0x2000] << 8 | rom5363[0x2001]));

    // A wrong-size file is refused with its size.
    writeFile(dir.path / "8264791.bin", fakeRom(4096, 1));
    CHECK_THROWS_WITH_AS(s.requireRos("5362", false), doctest::Contains("4096 bytes"), monitor::MonitorError);

    CHECK_THROWS_AS(s.execute("load firmware advanced36"), monitor::MonitorError);
    CHECK_THROWS_AS(s.execute("fetch firmware"), monitor::MonitorError);
    CHECK_THROWS_AS(s.execute("firmware frobnicate 5364"), monitor::MonitorError);
}

TEST_CASE("set firmware: a configured path is used first, and save config keeps it")
{
    Scratch dir;
    const InFolder here(dir.path);
    const fs::path roms = dir.path / "roms";
    fs::create_directories(roms);
    const std::vector<uint8_t> fake = fakeRom(8192, 23);
    writeFile(roms / "mine.bin", fake);
    writeFile(dir.path / "8264791.bin", fakeRom(8192, 29));

    monitor::SimulatorSession s;
    s.execute("set firmware 5362 roms/mine.bin");
    REQUIRE(s.definition().firmwarePaths.count("5362") == 1);
    CHECK(fs::u8path(s.definition().firmwarePaths.at("5362")).is_absolute());
    const RosLoad load = s.requireRos("5362", false);
    CHECK(load.lookup.source == RosSource::Configured);
    CHECK(load.words[0] == (fake[0] << 8 | fake[1]));

    const std::string replay = monitor::ConfigurationRenderer::renderReplay(s.definition());
    CHECK(replay.find("set firmware 5362 ") != std::string::npos);
    {
        std::ofstream out(dir.path / "saved.sim");
        out << replay;
    }
    monitor::SimulatorSession again;
    again.executeFile((dir.path / "saved.sim").u8string(), false);
    CHECK(again.definition().firmwarePaths == s.definition().firmwarePaths);

    s.execute("set firmware 5362 default");
    CHECK(s.definition().firmwarePaths.empty());
    CHECK(s.requireRos("5362", false).lookup.source == RosSource::Folder);
    CHECK_THROWS_AS(s.execute("set firmware advanced36 x.bin"), monitor::MonitorError);
    CHECK_THROWS_AS(s.execute("set firmware 5362"), monitor::MonitorError);

    // A configured file that is not there is an error, not a fall-back.
    s.execute("set firmware 5362 roms/gone.bin");
    CHECK_THROWS_WITH_AS(s.requireRos("5362", false), doctest::Contains("is not there"), monitor::MonitorError);
}

TEST_CASE("config ini: csp_ros_<model> configures a ROS path")
{
    Scratch dir;
    const fs::path ini = dir.path / "m.conf";
    auto load = [&](const std::string& machine) {
        {
            std::ofstream out(ini);
            out << "[machine]\nvolume = x.img\n" << machine << "[station 0.0]\nrole = console\ndevice_code = 11\n";
        }
        return configuration::EmulatorConfig::load(ini.u8string());
    };
    const configuration::EmulatorConfig c = load("csp_ros_5364 = /roms/S36ROS.CSP\n");
    REQUIRE(c.firmwarePaths.count("5364") == 1);
    CHECK(c.firmwarePaths.at("5364") == "/roms/S36ROS.CSP");
    CHECK_THROWS_WITH_AS(load("csp_ros_advanced36 = x\n"), doctest::Contains("csp_ros_5363"),
                         configuration::ConfigError);
}
