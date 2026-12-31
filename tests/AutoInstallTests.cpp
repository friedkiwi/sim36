// The autoinstall pieces: SHA-256, the ImageDisk reader, the ZIP entry-name
// guard, the media cache, the release definitions and the step engine
// against a scripted console.  Everything here is synthetic: no IBM media.
#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <mz.h>
#include <mz_os.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include "Host/HostFile.h"
#include "Install/ImageDisk.h"
#include "Install/InstallEngine.h"
#include "Install/MediaCache.h"
#include "Install/ReleaseDefinition.h"
#include "Install/Sha256.h"
#include "Install/ZipArchive.h"

using namespace sim36;
using namespace sim36::install;
namespace fs = std::filesystem;

namespace {

// A scratch folder removed at the end of the test.
struct Scratch {
    fs::path path;
    Scratch()
    {
        path = host::HostFile::temporaryDirectory() / ("sim36-autoinstall-test-" + host::HostFile::randomHex(12));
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
        static const uint8_t kEmpty = 0;
        const uint8_t* data = e.second.empty() ? &kEmpty : e.second.data();
        REQUIRE(mz_zip_writer_add_buffer(w, data, static_cast<int32_t>(e.second.size()), &info) ==
                MZ_OK);
    }
    REQUIRE(mz_zip_writer_close(w) == MZ_OK);
    mz_zip_writer_delete(&w);
}

// ---- ImageDisk captures built byte by byte
struct ImdSector {
    int id;
    int kind;       // ImageDisk record type
    uint8_t fill;   // the sector's content: every byte the same
};

struct ImdTrack {
    int cylinder, head, sizeCode;
    std::vector<ImdSector> sectors;
    bool cylinderMap = false, headMap = false;
};

std::vector<uint8_t> capture(const std::vector<ImdTrack>& tracks)
{
    const std::string comment = "IMD 1.18: 16/12/2026 synthetic\r\n";
    std::vector<uint8_t> b(comment.begin(), comment.end());
    b.push_back(0x1A);
    for (const ImdTrack& t : tracks) {
        b.push_back(3);   // mode
        b.push_back(static_cast<uint8_t>(t.cylinder));
        b.push_back(static_cast<uint8_t>(t.head | (t.cylinderMap ? 0x80 : 0) | (t.headMap ? 0x40 : 0)));
        b.push_back(static_cast<uint8_t>(t.sectors.size()));
        b.push_back(static_cast<uint8_t>(t.sizeCode));
        for (const ImdSector& s : t.sectors) b.push_back(static_cast<uint8_t>(s.id));
        if (t.cylinderMap)
            for (std::size_t i = 0; i < t.sectors.size(); ++i) b.push_back(static_cast<uint8_t>(t.cylinder));
        if (t.headMap)
            for (std::size_t i = 0; i < t.sectors.size(); ++i) b.push_back(static_cast<uint8_t>(t.head));
        const std::size_t size = std::size_t{128} << t.sizeCode;
        for (const ImdSector& s : t.sectors) {
            b.push_back(static_cast<uint8_t>(s.kind));
            if (s.kind == 0) continue;
            if (s.kind % 2 == 0) b.push_back(s.fill);
            else b.insert(b.end(), size, s.fill);
        }
    }
    return b;
}

// Two cylinders, two heads: a 128-byte label track, then 256-byte tracks.
std::vector<ImdTrack> smallDiskette()
{
    return {
        {0, 0, 0, {{2, 1, 0x02}, {1, 2, 0x01}}},
        {0, 1, 1, {{1, 1, 0x11}, {2, 1, 0x12}}},
        {1, 0, 1, {{1, 1, 0x21}, {2, 2, 0x22}}},
        {1, 1, 1, {{2, 1, 0x32}, {1, 1, 0x31}}},
    };
}

}  // namespace

// ---------------------------------------------------------------- SHA-256

TEST_CASE("SHA-256 matches the FIPS 180-4 test vectors")
{
    CHECK(Sha256::hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha256::hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256::hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(Sha256::hex("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrst"
                      "nopqrstu") == "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
    Sha256 million;
    const std::string chunk(1000, 'a');
    for (int i = 0; i < 1000; ++i) million.update(chunk);
    CHECK(million.finishHex() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("SHA-256 gives the same digest however the input is split")
{
    std::string text;
    for (int i = 0; i < 300; ++i) text.push_back(static_cast<char>(i * 7));
    const std::string whole = Sha256::hex(text);
    for (std::size_t step : {1u, 3u, 55u, 56u, 63u, 64u, 65u, 128u}) {
        Sha256 h;
        for (std::size_t at = 0; at < text.size(); at += step) h.update(text.substr(at, step));
        CHECK(h.finishHex() == whole);
    }
    Scratch dir;
    const fs::path file = dir.path / "x.bin";
    writeFile(file, std::vector<uint8_t>(text.begin(), text.end()));
    CHECK(Sha256::fileHex(file.u8string()) == whole);
}

// ---------------------------------------------------------------- ImageDisk

TEST_CASE("ImageDisk: tracks in cylinder/head order, sectors in id order, each at its track's size")
{
    std::vector<ImdTrack> tracks = smallDiskette();
    std::swap(tracks[1], tracks[3]);   // stored out of order
    tracks[2].cylinderMap = true;
    tracks[2].headMap = true;
    const FlatDiskette flat = ImageDisk::toFlat(capture(tracks), false);
    REQUIRE(flat.image.size() == 2 * 128 + 6 * 256);
    CHECK(flat.tracks == 4);
    CHECK(flat.comment.find("synthetic") != std::string::npos);
    CHECK(flat.image[0] == 0x01);
    CHECK(flat.image[127] == 0x01);
    CHECK(flat.image[128] == 0x02);
    CHECK(flat.image[256] == 0x11);
    CHECK(flat.image[256 + 256] == 0x12);
    CHECK(flat.image[256 + 512] == 0x21);
    CHECK(flat.image[256 + 768] == 0x22);   // compressed record
    CHECK(flat.image[256 + 1024] == 0x31);
    CHECK(flat.image[256 + 1280] == 0x32);
    CHECK(flat.badSectors.empty());
}

TEST_CASE("ImageDisk: unreadable and data-error sectors are refused unless allowed")
{
    std::vector<ImdTrack> tracks = smallDiskette();
    tracks[2].sectors[0].kind = 0;   // 1/0/1 unreadable
    CHECK_THROWS_WITH_AS(ImageDisk::toFlat(capture(tracks), false), "cylinder 1 head 0 sector 1 is unreadable",
                         ImageDiskError);
    const FlatDiskette flat = ImageDisk::toFlat(capture(tracks), true);
    REQUIRE(flat.badSectors.size() == 1);
    CHECK(flat.badSectors[0] == "1/0/1 unreadable, zero filled");
    CHECK(flat.image[256 + 512] == 0x00);

    tracks = smallDiskette();
    tracks[3].sectors[1].kind = 5;   // data error, full record
    CHECK_THROWS_AS(ImageDisk::toFlat(capture(tracks), false), ImageDiskError);
    CHECK(ImageDisk::toFlat(capture(tracks), true).badSectors.at(0) == "1/1/1 data error, kept as read");

    tracks = smallDiskette();
    tracks[0].sectors[0].kind = 3;   // deleted-data mark: converted
    const FlatDiskette marked = ImageDisk::toFlat(capture(tracks), false);
    REQUIRE(marked.deletedData.size() == 1);
    CHECK(marked.deletedData[0].cylinder == 0);
    CHECK(marked.deletedData[0].head == 0);
    CHECK(marked.deletedData[0].record == 2);   // the track lists id 2 first
    CHECK(marked.image[128] == 0x02);
}

TEST_CASE("ImageDisk: a damaged layout is refused")
{
    std::vector<ImdTrack> tracks = smallDiskette();
    tracks[1].sectors[1].id = 3;   // ids 1, 3
    CHECK_THROWS_AS(ImageDisk::toFlat(capture(tracks), true), ImageDiskError);

    tracks = smallDiskette();
    tracks[1].sectors[1].id = 1;   // id twice
    CHECK_THROWS_WITH_AS(ImageDisk::toFlat(capture(tracks), true), "cylinder 0 head 1 records sector id 1 twice",
                         ImageDiskError);

    tracks = smallDiskette();
    tracks.erase(tracks.begin() + 3);   // cylinder 1 head 1 missing
    CHECK_THROWS_WITH_AS(ImageDisk::toFlat(capture(tracks), true),
                         "cylinder 1 head 1 is missing", ImageDiskError);

    tracks = smallDiskette();
    tracks[2].cylinder = tracks[3].cylinder = 2;   // cylinder 1 missing
    CHECK_THROWS_AS(ImageDisk::toFlat(capture(tracks), true), ImageDiskError);

    std::vector<uint8_t> truncated = capture(smallDiskette());
    truncated.resize(truncated.size() - 10);
    CHECK_THROWS_AS(ImageDisk::toFlat(truncated, true), ImageDiskError);
    CHECK_THROWS_WITH_AS(ImageDisk::toFlat({'n', 'o', 'p', 'e'}, true),
                         "no 0x1A comment terminator: not an ImageDisk file", ImageDiskError);
}

// ---------------------------------------------------------------- ZIP

TEST_CASE("ZIP entry names that would leave the extraction folder are refused")
{
    for (const char* bad : {"../evil", "a/../../evil", "/etc/passwd", "C:/Windows/evil", "C:evil", "a\\..\\evil",
                            "a//b", "./a", "a/.", "", "a/\x01"})
        CHECK_THROWS_AS(ZipArchive::safeRelativePath(bad), ZipError);
    CHECK(ZipArchive::safeRelativePath("S36_R01/S36_063.IMD") == "S36_R01/S36_063.IMD");
    CHECK(ZipArchive::safeRelativePath("S36-5.25/SSP-5.1/SSP51-01.IMD") == "S36-5.25/SSP-5.1/SSP51-01.IMD");
    CHECK(ZipArchive::safeRelativePath("a..b/c") == "a..b/c");

    Scratch dir;
    const fs::path zip = dir.path / "t.zip";
    writeZip(zip, {{"../escaped.txt", {'x'}}, {"inside/ok.txt", {'o', 'k'}}});
    const fs::path out = dir.path / "out";
    ZipArchive archive(zip.u8string());
    const std::vector<std::string> names = archive.entries();
    CHECK(std::set<std::string>(names.begin(), names.end()) == std::set<std::string>{"../escaped.txt", "inside/ok.txt"});
    CHECK_THROWS_AS(archive.extract("../escaped.txt", out.u8string()), ZipError);
    CHECK_FALSE(fs::exists(dir.path / "escaped.txt"));
    const std::string written = archive.extract("inside/ok.txt", out.u8string());
    CHECK(readFile(fs::u8path(written)) == std::vector<uint8_t>{'o', 'k'});
    CHECK(archive.read("inside/ok.txt") == std::vector<uint8_t>{'o', 'k'});
    CHECK_THROWS_AS(archive.read("missing"), ZipError);
}

// ---------------------------------------------------------------- media cache

namespace {

ReleaseDefinition cacheRelease(const std::string& zipSha, long long zipBytes)
{
    ReleaseDefinition d;
    d.id = "t1";
    d.title = "test";
    d.model = "5364";
    d.minimumDiskBytes = 1;
    d.files = {{"T.zip", "https://example.invalid/T.zip", zipSha, zipBytes}};
    d.volumes = {{"01", "T.zip", "T/VOL01.IMD", ""}};
    d.iplVolume = "01";
    d.steps = {{StepKind::WaitStopped, "", "", 10, ""}};
    d.successCheck = {{StepKind::WaitScreen, "MAIN", "", 10, ""}};
    return d;
}

}  // namespace

TEST_CASE("media cache: download once, verify, convert, and reuse")
{
    Scratch dir;
    const fs::path source = dir.path / "server.zip";
    const std::vector<uint8_t> imd = capture(smallDiskette());
    writeZip(source, {{"T/VOL01.IMD", imd}});
    const std::string sha = Sha256::fileHex(source.u8string());
    const auto bytes = static_cast<long long>(fs::file_size(source));

    int fetches = 0;
    std::vector<std::string> lines;
    auto fetcher = [&](const std::string& url, const std::string& part) {
        ++fetches;
        CHECK(url == "https://example.invalid/T.zip");
        fs::copy_file(source, fs::u8path(part), fs::copy_options::overwrite_existing);
    };
    MediaCache cache((dir.path / "cache").u8string(), fetcher, [&](const std::string& l) { lines.push_back(l); });
    const ReleaseDefinition d = cacheRelease(sha, bytes);
    std::map<std::string, std::string> volumes = cache.prepare(d);
    CHECK(fetches == 1);
    REQUIRE(volumes.count("01") == 1);
    CHECK(readFile(fs::u8path(volumes["01"])) == ImageDisk::toFlat(imd, false).image);
    CHECK(fs::exists(dir.path / "cache" / "downloads" / "T.zip"));
    CHECK_FALSE(fs::exists(dir.path / "cache" / "downloads" / "T.zip.part"));

    volumes = cache.prepare(d);   // cached: no second download
    CHECK(fetches == 1);

    MediaCache offline((dir.path / "cache").u8string(), nullptr, [](const std::string&) {});
    CHECK(offline.prepare(d).size() == 1);
    MediaCache empty((dir.path / "empty").u8string(), nullptr, [](const std::string&) {});
    CHECK_THROWS_AS(empty.prepare(d), MediaError);
}

TEST_CASE("media cache: a SHA-256 mismatch stops and keeps nothing")
{
    Scratch dir;
    const fs::path source = dir.path / "server.zip";
    writeZip(source, {{"T/VOL01.IMD", capture(smallDiskette())}});
    const auto bytes = static_cast<long long>(fs::file_size(source));
    auto fetcher = [&](const std::string&, const std::string& part) {
        fs::copy_file(source, fs::u8path(part), fs::copy_options::overwrite_existing);
    };
    MediaCache cache((dir.path / "cache").u8string(), fetcher, [](const std::string&) {});
    const ReleaseDefinition d = cacheRelease(std::string(64, '0'), bytes);
    try {
        cache.prepare(d);
        FAIL("no error");
    } catch (const MediaError& e) {
        CHECK(std::string(e.what()).find("SHA-256 mismatch") != std::string::npos);
    }
    CHECK_FALSE(fs::exists(dir.path / "cache" / "downloads" / "T.zip"));
    CHECK_FALSE(fs::exists(dir.path / "cache" / "downloads" / "T.zip.part"));

    // A short transfer keeps its partial file for the next run.
    auto shortFetcher = [&](const std::string&, const std::string& part) { writeFile(fs::u8path(part), {1, 2, 3}); };
    MediaCache partial((dir.path / "cache").u8string(), shortFetcher, [](const std::string&) {});
    CHECK_THROWS_AS(partial.prepare(cacheRelease(Sha256::fileHex(source.u8string()), bytes)), MediaError);
    CHECK(fs::exists(dir.path / "cache" / "downloads" / "T.zip.part"));
}

// ---------------------------------------------------------------- definitions

TEST_CASE("every release definition is consistent")
{
    std::set<std::string> ids;
    for (const ReleaseDefinition& d : releases()) {
        INFO(d.id);
        CHECK(ids.insert(d.id).second);
        const std::vector<std::string> problems = checkDefinition(d);
        for (const std::string& p : problems) MESSAGE(p);
        CHECK(problems.empty());
        for (const MediaFile& f : d.files) CHECK(f.url.rfind("https://www.bitsavers.org/bits/IBM/System_36/", 0) == 0);
    }
    for (const char* id : {"r1", "r2", "r3", "r4", "r5", "r5.1", "R5.1"}) CHECK(findRelease(id) != nullptr);
    // One SSP 5.1 (r5.1): the 5.25-inch set on a 5364, with the programs
    // it lacks from other copies; the old "51" id is gone.
    CHECK(findRelease("51") == nullptr);
    const ReleaseDefinition* ssp51 = findRelease("r5.1");
    REQUIRE(ssp51 != nullptr);
    CHECK(ssp51->model == "5364");
    CHECK(ssp51->iplDate.size() == 6);
    for (const char* v : {"01", "02", "05", "06", "07"}) CHECK(ssp51->volume(v) != nullptr);
    std::size_t substitutions = 0;
    for (const LicensedProgram& p : ssp51->programs) substitutions += p.substitution.empty() ? 0 : 1;
    CHECK(substitutions > 0);
    for (const char* label : {"5727-BA6, 1", "5727-QU6, 3", "5727-WP7/FEAT-6067, 2", "5727-SS6/FEAT-6050, 1",
                              "5727-SS6/FEAT-6090, 1"})
        CHECK(ssp51->volume(label) != nullptr);
    // APING: entered line by line at the BASIC prompt, saved, and loaded by --check.
    auto has = [](const std::vector<Step>& steps, const std::string& text) {
        return std::any_of(steps.begin(), steps.end(), [&](const Step& st) { return st.text == text; });
    };
    CHECK(has(ssp51->steps, "SAVE APING"));
    CHECK(has(ssp51->steps, "0010 OPEN #1: \"SESSION,LOC=PING,RECL=255\" IOERR 900"));
    CHECK(has(ssp51->programChecks, "LOAD APING"));
    CHECK_FALSE(has(findRelease("r5")->steps, "SAVE APING"));
}

TEST_CASE("release ids are unique and found in any case")
{
    std::set<std::string> names;
    for (const ReleaseDefinition& d : releases()) {
        std::string upper = d.id;
        for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        CHECK(names.insert(upper).second);
        CHECK(findRelease(upper) == &d);
    }
    CHECK(findRelease("no-such-release") == nullptr);
}

TEST_CASE("the consistency check refuses a substitution on a skipped program")
{
    ReleaseDefinition d = cacheRelease(std::string(64, 'a'), 1);
    REQUIRE(checkDefinition(d).empty());
    LicensedProgram p;
    p.name = "BASIC";
    p.skipped = "no diskette";
    p.substitution = "from another set";
    d.programs.push_back(p);
    const std::vector<std::string> problems = checkDefinition(d);
    REQUIRE(problems.size() == 1);
    CHECK(problems[0].find("substitut") != std::string::npos);
}

TEST_CASE("autoinstall --check uses the licensed programs Releases 1-4 install")
{
    // The commands each release's program checks type, in order: not the
    // source statements (which start in column 1 with blanks) or the OCL.
    auto commands = [](const ReleaseDefinition& d) {
        std::vector<std::string> c;
        for (const Step& s : d.programChecks)
            if (s.kind == StepKind::TypeAtCursor && s.text[0] != ' ' && s.text.rfind("//", 0) != 0)
                c.push_back(s.text);
        return c;
    };
    const std::vector<std::string> base = {"BLDLIBR SIM36CHK,40,4", "SEU HELLO,R,,,SIM36CHK", "RPGC HELLO,SIM36CHK",
                                           "SDA"};
    for (const char* id : {"r1", "r2"}) {
        INFO(id);
        REQUIRE(findRelease(id) != nullptr);
        CHECK(commands(*findRelease(id)) == base);
    }
    REQUIRE(findRelease("r3") != nullptr);
    CHECK(commands(*findRelease("r3")) == std::vector<std::string>{"BLDLIBR SIM36CHK,40,4", "SEU HELLO,R,,,SIM36CHK",
                                                                  "RPGC HELLO,SIM36CHK", "SEU HELLOC,S,,,SIM36CHK", "COBOLC HELLOC,SIM36CHK",
                                                                  "SDA", "QRY", "IDDUDFN", "TEXTDOC"});
    REQUIRE(findRelease("r4") != nullptr);
    CHECK(commands(*findRelease("r4")) == std::vector<std::string>{"BLDLIBR SIM36CHK,40,4", "SEU HELLO,R,,,SIM36CHK",
                                                                  "RPGC HELLO,SIM36CHK", "SDA", "IDDUDFN"});
    // The COBOL member is saved as subtype 33 (COB), and every SEU session
    // waits for the next statement number after each line.
    const ReleaseDefinition& r3 = *findRelease("r3");
    bool cob = false;
    int cobolLines = 0;
    for (const Step& s : r3.programChecks) {
        cob = cob || (s.kind == StepKind::Answer && s.text == "Library member subtype" && s.value == "33");
        if (s.kind == StepKind::WaitScreen && s.text == "0011.00") ++cobolLines;
    }
    CHECK(cob);
    CHECK(cobolLines == 1);
    // Each started program is ended with Cmd7 back to a menu's command line.
    for (const char* id : {"r1", "r2", "r3", "r4"}) {
        INFO(id);
        const std::vector<Step>& p = findRelease(id)->programChecks;
        REQUIRE(!p.empty());
        CHECK(p.back().kind == StepKind::WaitScreen);
        CHECK(p.back().text == "Ready for option number or command");
    }
}

TEST_CASE("autoinstall --check on R5 and 5.1 compiles COBOL and opens DisplayWrite/36")
{
    auto typed = [](const ReleaseDefinition& d) {
        std::vector<std::string> c;
        for (const Step& s : d.programChecks)
            if (s.kind == StepKind::TypeAtCursor) c.push_back(s.text);
        return c;
    };
    for (const char* id : {"r5", "r5.1"}) {
        INFO(id);
        REQUIRE(findRelease(id) != nullptr);
        const std::vector<std::string> c = typed(*findRelease(id));
        auto at = [&c](const std::string& t) { return std::find(c.begin(), c.end(), t) - c.begin(); };
        // COBOLC's members need the larger library.
        CHECK(c.front() == "BLDLIBR SIM36CHK,40,4");
        CHECK(at("RPGC HELLO,SIM36CHK") < at("COBOLC HELLOC,SIM36CHK"));
        CHECK(at("COBOLC HELLOC,SIM36CHK") < at("QRY"));
        CHECK(at("HELP TEXT") < static_cast<std::ptrdiff_t>(c.size()));
    }
}

TEST_CASE("the consistency check finds a step naming a volume with no source")
{
    ReleaseDefinition d = cacheRelease(std::string(64, 'a'), 1);
    CHECK(checkDefinition(d).empty());
    d.steps.push_back({StepKind::InsertVolume, "07", "", 0, ""});
    d.volumes.push_back({"DSKT12", "MISSING.zip", "x.IMD", ""});
    d.volumes.push_back({"../x", "T.zip", "../x.IMD", ""});
    const std::vector<std::string> problems = checkDefinition(d);
    CHECK(problems.size() == 3);
}

namespace {

// cacheRelease() as a consistent microcode-CSP definition.
ReleaseDefinition microcodeRelease()
{
    ReleaseDefinition d = cacheRelease(std::string(64, 'a'), 1);
    d.model = "5362";
    d.cspType = "microcode";
    d.diskSizes = {60LL << 20, 120LL << 20};
    d.firmware = {"5362"};
    d.volumes.push_back({"DSKT01", "T.zip", "T/D1.IMD", ""});
    d.setup = {"DSKT01", "1000", {{StepKind::WaitSrc, "00AB", "", 60, ""}, {StepKind::PanelLoad, "2", "0000", 0, ""}}};
    return d;
}

bool hasProblem(const ReleaseDefinition& d, const std::string& text)
{
    const std::vector<std::string> problems = checkDefinition(d);
    return std::any_of(problems.begin(), problems.end(),
                       [&](const std::string& p) { return p.find(text) != std::string::npos; });
}

}  // namespace

TEST_CASE("the consistency check covers the CSP, disk sizes, firmware and setup")
{
    for (const std::string& p : checkDefinition(microcodeRelease())) MESSAGE(p);
    REQUIRE(checkDefinition(microcodeRelease()).empty());
    const auto broken = [](const std::function<void(ReleaseDefinition&)>& change, const std::string& text) {
        ReleaseDefinition d = microcodeRelease();
        change(d);
        INFO(text);
        CHECK(hasProblem(d, text));
    };
    using R = ReleaseDefinition;
    broken([](R& d) { d.cspType = "nonesuch"; }, "unknown csp-type 'nonesuch'");
    broken([](R& d) { d.model = "5364"; }, "csp-type microcode does not run model 5364");
    broken([](R& d) { d.diskSizes.clear(); }, "needs exact disk sizes");
    broken([](R& d) { d.diskSizes.push_back(0); }, "disk size 0 is below the minimum");
    broken([](R& d) { d.diskSizes.push_back(60LL << 20); }, "is listed twice");
    broken([](R& d) { d.diskSizes.push_back(200LL << 20); }, "is not 30M, 60M or 120M");
    broken([](R& d) { d.firmware.clear(); }, "needs a firmware item");
    broken([](R& d) { d.firmware = {"9999"}; }, "unknown firmware item '9999'");
    broken([](R& d) { d.firmware = {"5362", "5362"}; }, "firmware item 5362 is listed twice");
    broken([](R& d) { d.setup = {}; }, "needs a setup");
    broken([](R& d) { d.setup.volume = "DSKT09"; }, "the setup volume 'DSKT09' has no source");
    broken([](R& d) { d.setup.volume.clear(); }, "the setup volume '' has no source");
    broken([](R& d) { d.setup.option = "100"; }, "the setup option needs four");
    broken([](R& d) { d.setup.steps.clear(); }, "the setup has no steps");
    broken([](R& d) { d.setup.steps[0].timeoutSeconds = 0; }, "the setup waits without a timeout");
    broken([](R& d) { d.setup.steps[0].text = "00ab"; }, "the setup needs four upper-case hex digits");
    broken([](R& d) { d.setup.steps[1].text = "4"; }, "function '4'");
    broken([](R& d) { d.setup.steps[1].value = ""; }, "the setup needs four upper-case hex digits");

    // A blocked release may have no setup yet, but not half of one.
    ReleaseDefinition blocked = microcodeRelease();
    blocked.status = ReleaseStatus::Blocked;
    blocked.blockedBy = "not confirmed";
    blocked.setup = {};
    CHECK(checkDefinition(blocked).empty());
    blocked.setup.volume = "DSKT01";
    CHECK(hasProblem(blocked, "the setup has no steps"));

    // The microcode-only parts are refused on a native CSP.
    ReleaseDefinition d = microcodeRelease();
    d.cspType = "advanced36";
    CHECK(hasProblem(d, "firmware is for the microcode CSP only"));
    CHECK(hasProblem(d, "a setup is for the microcode CSP only"));
    CHECK(hasProblem(d, "the setup needs the microcode CSP"));
}

namespace {

// A route onto the microcode CSP for cacheRelease().
CspRoute testRoute()
{
    CspRoute r;
    r.volumes = {{"DSKT01", "T.zip", "T/D1.IMD", ""}};
    r.setup = microcodeRelease().setup;
    r.diskSizes = {60LL << 20, 30LL << 20};
    return r;
}

}  // namespace

TEST_CASE("withCsp makes the microcode variant and leaves its base as it was")
{
    ReleaseDefinition base = cacheRelease(std::string(64, 'a'), 1);
    base.steps.push_back({StepKind::WaitScreen, "SIGN ON", "", 100, ""});
    base.steps.push_back({StepKind::Answer, "functional microcode", "Y", 0, ""});
    base.steps.push_back({StepKind::SelectPrograms, "MENU", "", 0, ""});
    LicensedProgram kept, dropped;
    kept.name = "RPG II";
    kept.items = {"RPG II"};
    dropped.name = "COBOL";
    dropped.items = {"COBOL"};
    base.programs = {kept, dropped};
    CspRoute route = testRoute();
    route.microcodeAnswer = "N";
    route.skips = {{"COBOL", "not on this route"}, {"BASIC", "no diskette"}};

    const std::size_t steps = base.steps.size(), volumes = base.volumes.size();
    const std::string id = base.id, title = base.title, model = base.model;
    const long long minimum = base.minimumDiskBytes;
    const ReleaseDefinition d = withCsp(base, route);
    for (const std::string& p : checkDefinition(d)) MESSAGE(p);
    CHECK(checkDefinition(d).empty());
    CHECK(d.id == id + "-csp");
    CHECK(d.title.find("microcode 5362") != std::string::npos);
    CHECK(d.model == "5362");
    CHECK(d.cspType == "microcode");
    CHECK(d.firmware == std::vector<std::string>{"5362"});
    CHECK(d.minimumDiskBytes == 30LL << 20);
    CHECK(d.setup.volume == "DSKT01");
    REQUIRE(d.steps.size() == steps);
    CHECK(d.steps[steps - 3].timeoutSeconds == 300);
    CHECK(d.steps[steps - 2].value == "N");
    REQUIRE(d.programs.size() == 3);
    CHECK(d.programs[0].skipped.empty());
    CHECK(d.programs[1].skipped == "not on this route");
    CHECK(d.programs[2].name == "BASIC");

    CHECK(base.id == id);
    CHECK(base.title == title);
    CHECK(base.model == model);
    CHECK(base.cspType == "advanced36");
    CHECK(base.minimumDiskBytes == minimum);
    CHECK(base.diskSizes.empty());
    CHECK(base.firmware.empty());
    CHECK(base.setup.empty());
    CHECK(base.volumes.size() == volumes);
    CHECK(base.steps[steps - 3].timeoutSeconds == 100);
    CHECK(base.steps[steps - 2].value == "Y");
    CHECK(base.programs[1].skipped.empty());

    route.microcodeAnswer.clear();
    CHECK(withCsp(base, route).steps[steps - 2].value == "Y");
}

TEST_CASE("withCsp shares a volume or file the base has and refuses another source for its key")
{
    ReleaseDefinition base = cacheRelease(std::string(64, 'a'), 1);
    base.volumes.push_back({"DSKT01", "T.zip", "T/D1.IMD", ""});
    CspRoute route = testRoute();
    route.files = {base.files[0]};
    const ReleaseDefinition shared = withCsp(base, route);
    CHECK(shared.files.size() == base.files.size());
    CHECK(shared.volumes.size() == base.volumes.size());
    CHECK(checkDefinition(shared).empty());

    CspRoute other = route;
    other.volumes[0].member = "T/D9.IMD";
    CHECK(hasProblem(withCsp(base, other), "volume DSKT01 is listed twice"));
    other = route;
    other.files[0].sha256 = std::string(64, 'b');
    CHECK(hasProblem(withCsp(base, other), "file T.zip is listed twice"));
}

TEST_CASE("the native releases have no microcode-CSP part")
{
    std::vector<std::string> native;
    for (const ReleaseDefinition& d : releases()) {
        if (d.cspType != "advanced36") continue;
        INFO(d.id);
        native.push_back(d.id);
        CHECK(d.minimumDiskBytes == 200LL << 20);
        CHECK(d.diskSizes.empty());
        CHECK(d.firmware.empty());
        CHECK(d.setup.empty());
        CHECK(requiredFiles(d).size() == d.files.size());
        for (const Step& s : d.steps) {
            CHECK(s.kind != StepKind::PanelLoad);
            CHECK(s.kind != StepKind::WaitSrc);
        }
    }
    CHECK(native == std::vector<std::string>{"r1", "r2", "r3", "r4", "r5", "r5.1"});
}

TEST_CASE("the microcode releases need the 5362 ROS and a disk a 5362 has")
{
    int found = 0;
    for (const ReleaseDefinition& d : releases()) {
        if (d.cspType != "microcode") continue;
        INFO(d.id);
        ++found;
        CHECK(d.id.substr(d.id.size() - 4) == "-csp");
        CHECK(d.title.find("microcode 5362") != std::string::npos);
        CHECK(d.model == "5362");
        const std::vector<MediaFile> files = requiredFiles(d);
        REQUIRE(files.size() == d.files.size() + 1);
        CHECK(files.back().name == "8264791.bin");
        // Only the 5362's 8-inch media.
        for (const MediaFile& f : d.files) CHECK(f.url.find("5_inch") == std::string::npos);
    }
    CHECK(found == 5);

    // r5.1-csp is the 8-inch SSP 5.1, not the 5.25-inch set of r5.1.
    const ReleaseDefinition* d = findRelease("r5.1-csp");
    REQUIRE(d != nullptr);
    CHECK(d->title.find("5727-SS1 R5 M1, 8-inch") != std::string::npos);
    CHECK(d->setup.option == "1000");
    REQUIRE(d->volume("01") != nullptr);
    CHECK(d->volume("01")->member == "S36_R05/S36_144.IMD");
    // The setup's answers and diskettes, in order.
    std::vector<std::string> operatorDid;
    for (const Step& s : d->setup.steps)
        if (s.kind == StepKind::TypeAtCursor || s.kind == StepKind::InsertVolume) operatorDid.push_back(s.text);
    CHECK(operatorDid == std::vector<std::string>{"18", "23", "3", "1", "1", "1", "DSKT02", "DSKT03", "DSKT02",
                                                  "DSKT03", "DSKT01", "2"});
}

TEST_CASE("volume keys and requests")
{
    CHECK(sameVolumeKey("2", "02"));
    CHECK(sameVolumeKey("dskt12", "DSKT12"));
    CHECK_FALSE(sameVolumeKey("02", "DSKT02"));
    using V = std::vector<std::string>;
    CHECK(InstallEngine::requestedVolumes("End of volume. Insert next diskette.\nInsert diskette: 05 of 11\n") == V{"05"});
    CHECK(InstallEngine::requestedVolumes("Insert diskette:     2  of   7            Label -  5727-SS1\n"
                                          "Volume ID        -   PPMRI") == V{"5727-SS1", "PPMRI", "2"});
    CHECK(InstallEngine::requestedVolumes("Insert diskette: 1 of 1    Label - DIAG24") == V{"DIAG24", "1"});
    CHECK(InstallEngine::requestedVolumes("Insert microcode diskette:\n  Volume ID - DSKT12\n") == V{"DSKT12"});
    CHECK(InstallEngine::requestedVolumes("IPL SIGN ON").empty());
    CHECK(InstallEngine::sysMessages("SYS-3908 x\nSYS-3922 y SYS-3908") == std::vector<std::string>{"SYS-3908", "SYS-3922"});
}

// ---------------------------------------------------------------- step engine

namespace {

// A console that plays a scripted SSP installation: each panel says what
// it shows, its input fields, and what happens on Enter.
class FakeConsole : public InstallTarget {
public:
    struct Panel {
        std::vector<std::string> rows;            // row text, from row 1
        std::vector<ScreenField> fields;
        std::function<void(FakeConsole&)> enter;  // what Enter does
        int cursorRow = 1, cursorCol = 1;
    };

    std::map<std::string, Panel> panels;
    std::string current;
    bool running = true;
    int checks = 0;
    double clock = 0;
    std::string src;                               // the microcode CSP's reference code
    processors::microcode::CspStop cspStop = processors::microcode::CspStop::None;
    double busyUntil = 0;                          // the keyboard is locked until then
    std::vector<std::string> log;                  // keys, inserts, typing, IPLs
    std::map<std::pair<int, int>, std::string> typed;
    std::string inserted;

    void show(const std::string& name)
    {
        current = name;
        typed.clear();
    }

    ScreenSnapshot screen() override
    {
        ScreenSnapshot s;
        const Panel& p = panels.at(current);
        for (int r = 0; r < 24; ++r) {
            std::string row = r < static_cast<int>(p.rows.size()) ? p.rows[static_cast<std::size_t>(r)] : "";
            row.resize(80, ' ');
            s.visible.push_back(row);
            s.all.push_back(row);
        }
        s.inputFields = p.fields;
        s.cursorRow = p.cursorRow;
        s.cursorCol = p.cursorCol;
        return s;
    }
    bool typeInto(int row, int col, const std::string& text) override
    {
        for (const ScreenField& f : panels.at(current).fields)
            if (f.row == row && col >= f.col && col < f.col + f.length) {
                typed[{f.row, f.col}] = text;
                log.push_back("type " + text);
                return true;
            }
        return false;
    }
    bool inputInvited() override { return clock >= busyUntil; }
    void sendKey(const std::string& key) override
    {
        log.push_back("key " + key);
        if (key == "Enter" && panels.at(current).enter) panels.at(current).enter(*this);
    }
    void insertDiskette(const std::string& path) override
    {
        inserted = path;
        log.push_back("insert " + path);
    }
    void ejectDiskette() override { log.push_back("eject"); }
    void iplFromDisk() override
    {
        log.push_back("ipl disk");
        running = true;
        show("signon");
    }
    void powerOff() override
    {
        log.push_back("power off");
        running = false;
    }
    void panelLoad(int function, const std::string& data) override
    {
        log.push_back("panel load " + std::to_string(function) + " " + data);
        running = true;
    }
    MachineCondition condition() override
    {
        MachineCondition c;
        c.constructed = true;
        c.running = running;
        c.checks = checks;
        c.lastCheck = "SVC not serviced";
        c.src = src;
        c.cspStop = cspStop;
        return c;
    }
    double now() override { return clock; }
    void pause(int milliseconds) override { clock += milliseconds / 1000.0; }
    void progress(const std::string&) override {}
};

ReleaseDefinition engineRelease()
{
    ReleaseDefinition d;
    d.id = "fake";
    d.title = "fake";
    d.model = "5364";
    d.minimumDiskBytes = 1;
    d.iplDate = "121687";
    d.files = {{"F.zip", "https://example.invalid/F.zip", std::string(64, 'a'), 1}};
    d.volumes = {{"01", "F.zip", "a.IMD", ""}, {"02", "F.zip", "b.IMD", ""}, {"05", "F.zip", "c.IMD", ""}};
    d.iplVolume = "01";
    d.expectedMessages = {"SYS-3908", "SYS-5518", "SYS-5590"};
    d.responders = {{"SYS-5518", "Enter"}};
    d.steps = {
        {StepKind::WaitScreen, "GENERATION - SIGN ON", "", 60, ""},
        {StepKind::Answer, "functional microcode", "N", 0, ""},
        {StepKind::Send, "Enter", "", 0, ""},
        {StepKind::WaitScreen, "SYS-3908", "", 60, ""},
        {StepKind::Send, "Enter", "", 0, ""},
        {StepKind::WaitStopped, "", "", 600, ""},
        {StepKind::EjectDiskette, "", "", 0, ""},
        {StepKind::IplFromDisk, "", "", 0, ""},
        {StepKind::WaitScreen, "IPL SIGN ON", "", 60, ""},
        {StepKind::Answer, "User ID", "OPER", 0, ""},
        {StepKind::Answer, "Date", "{date}", 0, ""},
        {StepKind::Send, "Enter", "", 0, ""},
        {StepKind::WaitScreen, "Ready for option number or command", "", 60, ""},
    };
    d.successCheck = {{StepKind::TypeAtCursor, "STATUS USERS", "", 0, ""},
                      {StepKind::Send, "Enter", "", 0, ""},
                      {StepKind::WaitScreen, "SYS-5590", "", 60, ""}};
    return d;
}

void scriptInstallation(FakeConsole& c)
{
    c.panels["gen"] = {{"SSP GENERATION - SIGN ON", "", "  Load functional microcode? . . . Y"},
                       {{3, 38, 1}},
                       [](FakeConsole& f) { f.show("messages"); }};
    c.panels["messages"] = {{"MESSAGES", "", "SYS-3908 System error--an invalid SSP was found"},
                            {},
                            [](FakeConsole& f) { f.show("ask02"); }};
    c.panels["ask02"] = {{"INPUT/OUTPUT", "Insert diskette: 02 of 11"}, {}, [](FakeConsole& f) {
                             if (f.inserted == "/m/02.img") f.show("ask05");
                         }};
    c.panels["ask05"] = {{"INPUT/OUTPUT", "Insert diskette: 05 of 11"}, {}, [](FakeConsole& f) {
                             if (f.inserted == "/m/05.img") {
                                 f.show("done");
                                 f.running = false;   // SSP stops the machine for the IPL from disk
                             }
                         }};
    c.panels["done"] = {{"SSP generation complete"}, {}, nullptr};
    c.panels["signon"] = {{"IPL SIGN ON", "", "  User ID . . .", "  Date  . . . ."},
                          {{3, 20, 8}, {4, 20, 6}},
                          [](FakeConsole& f) {
                              if (f.typed[{3, 20}] == "OPER" && f.typed[{4, 20}] == "121687") f.show("warning");
                          }};
    c.panels["warning"] = {{"SYS-5518 Earlier date entered"}, {}, [](FakeConsole& f) { f.show("main"); }};
    c.panels["main"] = {{"MAIN  Main System/36 help menu", "", "Ready for option number or command"},
                        {{20, 2, 70}},
                        [](FakeConsole& f) {
                            if (f.typed[{20, 2}] == "STATUS USERS") f.show("status");
                        },
                        20,
                        2};
    c.panels["status"] = {{"SYS-5590 No user jobs currently active"}, {}, nullptr};
    c.show("gen");
}

const std::map<std::string, std::string> kVolumes = {{"01", "/m/01.img"}, {"02", "/m/02.img"}, {"05", "/m/05.img"}};

}  // namespace

TEST_CASE("step engine: a scripted installation from the sign-on to the success check")
{
    FakeConsole c;
    scriptInstallation(c);
    const ReleaseDefinition d = engineRelease();
    InstallEngine engine(d, c, kVolumes);
    const InstallFailure f = engine.run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    const std::vector<std::string> want = {
        "type N",        "key Enter", "key Enter", "insert /m/02.img", "key Enter", "insert /m/05.img",
        "key Enter",     "eject",     "ipl disk",  "type OPER",        "type 121687", "key Enter",
        "key Enter",     "type STATUS USERS",      "key Enter"};
    CHECK(c.log == want);
    CHECK(c.current == "status");
}

TEST_CASE("step engine: autoinstall check signs an installed system on and runs only the checks")
{
    FakeConsole c;
    scriptInstallation(c);
    c.show("signon");
    ReleaseDefinition d = engineRelease();
    // The sign-on is the end of the steps, after the IPL from disk.
    d.signOn.assign(d.steps.end() - 5, d.steps.end());
    d.programChecks = {{StepKind::TypeAtCursor, "STATUS USERS", "", 0, ""},
                       {StepKind::Send, "Enter", "", 0, ""},
                       {StepKind::WaitScreen, "SYS-5590", "", 60, ""}};
    d.successCheck.clear();
    InstallEngine engine(d, c, {});
    const InstallFailure f = engine.runChecks();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    // No generation, diskette or IPL: the sign-on, then the program check.
    const std::vector<std::string> want = {"type OPER", "type 121687", "key Enter", "key Enter", "type STATUS USERS",
                                           "key Enter"};
    CHECK(c.log == want);
    CHECK(c.current == "status");
}

TEST_CASE("step engine: the CSP setup, panel Load and SRC wait fail while they are not implemented")
{
    const auto runs = [](const std::function<void(ReleaseDefinition&)>& change) {
        ReleaseDefinition d = engineRelease();
        change(d);
        FakeConsole console;
        scriptInstallation(console);
        const InstallFailure f = InstallEngine(d, console, kVolumes).run();
        CHECK(f.failed);
        CHECK(console.log.empty());
        return f.reason;
    };
    CHECK(runs([](ReleaseDefinition& d) { d.setup.volume = "01"; }) == "the CSP setup stage is not implemented");
    CHECK(runs([](ReleaseDefinition& d) { d.steps = {{StepKind::PanelLoad, "2", "0000", 0, ""}}; }) ==
          "the panel Load step is not implemented");
    CHECK(runs([](ReleaseDefinition& d) { d.steps = {{StepKind::WaitSrc, "0000", "", 60, ""}}; }) ==
          "the SRC wait step is not implemented");
}

TEST_CASE("step engine: a step types only once W1 invites input, not when the screen is merely quiet")
{
    // RPGC shows its panel with the keyboard locked for minutes; the next
    // command typed then is type-ahead that the compile's own read can take.
    ReleaseDefinition d = engineRelease();
    d.signOn.assign(d.steps.end() - 5, d.steps.end());
    d.successCheck.clear();
    d.programChecks = {{StepKind::TypeAtCursor, "RPGC HELLO", "", 0, ""},
                       {StepKind::Send, "Enter", "", 0, ""},
                       {StepKind::TypeAtCursor, "// LOAD HELLO", "", 0, ""},
                       {StepKind::Send, "Enter", "", 0, ""},
                       {StepKind::WaitScreen, "SYS-5590", "", 60, ""}};
    for (const double compile : {300.0, 1e9}) {
        FakeConsole c;
        scriptInstallation(c);
        double loadTypedAt = -1;
        c.panels["main"].enter = [compile, &loadTypedAt](FakeConsole& f) {
            if (f.typed[{20, 2}] == "RPGC HELLO") {
                f.busyUntil = f.clock + compile;
                f.typed.clear();
            } else if (f.typed[{20, 2}] == "// LOAD HELLO") {
                loadTypedAt = f.clock;
                f.show("status");
            }
        };
        c.show("signon");
        const InstallFailure f = InstallEngine(d, c, {}).runChecks();
        INFO(f.step << ": " << f.reason << "\n" << f.screen);
        if (compile < 1e6) {
            CHECK_FALSE(f.failed);
            CHECK(loadTypedAt >= c.busyUntil);
        } else {
            REQUIRE(f.failed);
            CHECK(f.reason == "W1 never invited input in 900 s");
            CHECK(f.step.find("type '// LOAD HELLO'") != std::string::npos);
            CHECK(loadTypedAt < 0);
        }
    }
}

TEST_CASE("release definitions: every release can sign its installed system on")
{
    for (const ReleaseDefinition& d : releases()) {
        INFO(d.id);
        REQUIRE(d.signOn.size() >= 4);
        CHECK(d.signOn.front().text == "IPL SIGN ON");
        CHECK(d.signOn.back().text == "Ready for option number or command");
        // The installation itself ends with the same sign-on.
        CHECK(std::search(d.steps.begin(), d.steps.end(), d.signOn.begin(), d.signOn.end(),
                          [](const Step& a, const Step& b) {
                              return a.kind == b.kind && a.text == b.text && a.value == b.value;
                          }) != d.steps.end());
    }
}

TEST_CASE("step engine: an unexpected SYS message stops with the step and the screen")
{
    FakeConsole c;
    scriptInstallation(c);
    c.panels["messages"].rows[2] = "SYS-1234 Something unexpected";
    const ReleaseDefinition d = engineRelease();
    const InstallFailure f = InstallEngine(d, c, kVolumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "SSP reported SYS-1234, which this installation does not expect");
    CHECK(f.step.find("step 4 of 16") == 0);
    CHECK(f.screen.find("SYS-1234 Something unexpected") != std::string::npos);
}

TEST_CASE("step engine: a volume the definition cannot supply, a check, a stop and a timeout")
{
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["ask05"].rows[1] = "Insert diskette: 06 of 11";
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "SSP asks for volume 06, which the definition has no source for");
    }
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["ask02"].enter = [](FakeConsole& f) { f.checks = 1; };
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "machine check: SVC not serviced");
    }
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["messages"].enter = [](FakeConsole& f) { f.running = false; };
        c.panels["signon"].enter = [](FakeConsole& f) { f.running = false; };
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.step.find("wait up to 60s for W1 to show 'Ready for option number or command'") != std::string::npos);
        CHECK(f.reason == "the machine stopped");
    }
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["gen"].enter = nullptr;   // the panel never answers
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "timed out after 60s");
        CHECK(f.step.find("SYS-3908") != std::string::npos);
    }
}

TEST_CASE("step engine: a generation that ends waiting at its last panel instead of stopping")
{
    FakeConsole c;
    scriptInstallation(c);
    // SSP leaves the machine running at "MSIPL from disk required".
    c.panels["ask05"].enter = [](FakeConsole& f) {
        if (f.inserted == "/m/05.img") f.show("done");
    };
    c.panels["done"].rows = {"SSP generation complete, MSIPL from disk required."};
    ReleaseDefinition d = engineRelease();
    {
        // Without the panel text the step waits for a stop that never comes.
        const InstallFailure f = InstallEngine(d, c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "timed out after 600s");
    }
    FakeConsole c2;
    scriptInstallation(c2);
    c2.panels["ask05"].enter = c.panels["ask05"].enter;
    c2.panels["done"].rows = c.panels["done"].rows;
    d.steps[5].text = "MSIPL from disk required";
    const double before = c2.clock;
    const InstallFailure f = InstallEngine(d, c2, kVolumes).run();
    INFO(f.step << ": " << f.reason);
    CHECK_FALSE(f.failed);
    CHECK(c2.current == "status");
    CHECK(c2.clock - before >= InstallEngine::kQuietSeconds);
}

TEST_CASE("licensed-program volume keys, requests and pending messages")
{
    CHECK(sameVolumeKey("5727-UT6, 1", "5727-UT6, 01"));
    CHECK(sameVolumeKey("5727-wp7/feat-6067, 2", "5727-WP7/FEAT-6067,2"));
    CHECK_FALSE(sameVolumeKey("5727-UT6, 1", "5727-UT6, 2"));
    CHECK_FALSE(sameVolumeKey("5727-UT6, 1", "1"));
    CHECK(nextVolumeKey("5727-SS6, 2") == "5727-SS6, 3");
    CHECK(nextVolumeKey("07") == "08");
    CHECK(nextVolumeKey("DSKT12").empty());
    const std::string screen = "HELPMRI --Insert the diskette containing this file.\n"
                               "Diskette label and volume number are ............. 5727-SS6, 2\n"
                               "ENGMRI --Insert the diskette containing this file.\n"
                               "Diskette label and volume number are ............. 5727-WP7/FEAT-6067, 1\n"
                               "SYS-2176  Options ( 12  )\n"
                               "SYS-3725  Options (0    )\n"
                               "Pause--when ready, enter 0 to continue\n";
    CHECK(InstallEngine::requestedProgramVolume(screen) == "5727-WP7/FEAT-6067, 1");
    CHECK(InstallEngine::pendingMessage(screen) == "SYS-3725");
    CHECK(InstallEngine::pendingMessage("SYS-3725 Pause").empty());
    CHECK(InstallEngine::requestedVolumes(screen).empty());
}

namespace {

// After the base installation: CNFIGSSP's programming support panels, then
// the apply asking for diskettes.
void scriptPrograms(FakeConsole& c, ReleaseDefinition& d)
{
    d.volumes.push_back({"5727-UT6, 1", "F.zip", "u1.IMD", ""});
    d.volumes.push_back({"5727-UT6, 2", "F.zip", "u2.IMD", ""});
    d.expectedMessages.insert(d.expectedMessages.end(), {"SYS-3725", "SYS-1485", "SYS-2176", "SYS-5677"});
    d.responders.push_back({"SYS-2176  Options", "Enter", "1"});
    d.programs = {{"Utilities", {"Source entry utility"}, {"SEU has been installed"}, "", ""},
                  {"FORTRAN", {}, {}, "no diskette", ""}};
    d.steps = {{StepKind::WaitScreen, "19.0", "", 60, ""},
               {StepKind::SelectPrograms, "MEMBER MENU", "", 0, ""},
               {StepKind::WaitScreen, "Do you want a printout", "", 600, ""}};
    d.successCheck.clear();
    d.shutdown = {{StepKind::TypeAtCursor, "STOP SYSTEM", "", 0, ""},
                  {StepKind::Send, "Enter", "", 0, ""},
                  {StepKind::WaitScreen, "SYS-5677", "", 60, ""},
                  {StepKind::PowerOff, "", "", 0, ""}};
    // The indicator columns are bypass fields; the '+' goes in the last one.
    c.panels["19.0"] = {{"19.0  PROGRAMMING SUPPORT", "  3. Source entry utility (SEU) . . .", "  6. FORTRAN . . . ."},
                        {{2, 50, 1, true}, {2, 60, 1, false}, {3, 50, 1, true}, {3, 60, 1, false}},
                        [](FakeConsole& f) {
                            if (f.typed[{2, 60}] == "+" && f.typed.count({3, 60}) == 0) f.show("menu");
                        }};
    c.panels["menu"] = {{"CONFIGURATION MEMBER MENU"}, {}, nullptr};
    // The apply: volume 1 by label, its end of volume, a not-ready, done.
    const std::vector<std::string> ask = {"DFU --Insert the diskette containing this file.",
                                          "Diskette label and volume number are ..... 5727-UT6, 1"};
    c.panels["ask1"] = {{ask[0], ask[1], "SYS-3725  Options (0    )"}, {{20, 3, 60}}, [](FakeConsole& f) {
                            if (f.inserted == "/m/u1.img" && f.typed[{20, 3}] == "0") f.show("eov");
                        }, 20, 3};
    c.panels["eov"] = {{ask[0], ask[1], "SEU has been installed", "SYS-1485  Options (0123 )"}, {{20, 3, 60}},
                       [](FakeConsole& f) {
                           if (f.inserted == "/m/u2.img" && f.typed[{20, 3}] == "0") f.show("notready");
                       }, 20, 3};
    c.panels["notready"] = {{ask[0], ask[1], "SYS-2176  Options ( 12  )"}, {{20, 3, 60}}, [](FakeConsole& f) {
                                if (f.typed[{20, 3}] == "1") f.show("printout");
                            }, 20, 3};
    // (The shutdown types STOP SYSTEM on the panel the last step waited for.)
    c.panels["printout"] = {{"Do you want a printout of this configuration?"}, {{20, 3, 60}},
                            [](FakeConsole& f) {
                                if (f.typed[{20, 3}] == "STOP SYSTEM") f.show("stopped");
                            }, 20, 3};
    c.panels["stopped"] = {{"SYS-5677 STOP SYSTEM command has completed."}, {}, nullptr};
    c.panels.at("menu").enter = nullptr;
    c.show("19.0");
}

}  // namespace

TEST_CASE("release definitions: the shutdown reads SYS-5677 in console mode")
{
    // Sys Req, STOP SYSTEM, then SYS-5677 from the console's message log.
    for (const ReleaseDefinition& d : releases()) {
        CAPTURE(d.id);
        REQUIRE(d.shutdown.size() == 7);
        CHECK(d.shutdown[0].kind == StepKind::Send);
        CHECK(d.shutdown[0].text == "SysReq");
        CHECK(d.shutdown[1].kind == StepKind::TypeAtCursor);
        CHECK(d.shutdown[1].text == "STOP SYSTEM");
        CHECK(d.shutdown[3].kind == StepKind::WaitScreen);
        CHECK(d.shutdown[3].text == "CONSOLE");
        CHECK(d.shutdown[5].kind == StepKind::WaitScreen);
        CHECK(d.shutdown[5].text == "5677");
        CHECK(d.shutdown[6].kind == StepKind::PowerOff);
    }
}

TEST_CASE("step engine: licensed programs are marked, their diskettes inserted, and the machine powered off")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    // Leaving the member menu starts the apply.
    c.panels["menu"].rows.push_back("x");
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    InstallEngine engine(d, c, volumes);
    const InstallFailure f = engine.run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    const std::vector<std::string> want = {"type +",          "key Enter", "key Enter", "insert /m/u1.img",
                                           "type 0",          "key Enter", "insert /m/u2.img", "type 0",
                                           "key Enter",       "type 1",    "key Enter", "type STOP SYSTEM",
                                           "key Enter",       "power off"};
    CHECK(c.log == want);
    CHECK(engine.installedPrograms() == std::vector<std::string>{"Utilities"});
}

TEST_CASE("step engine: a licensed program SSP never reports installed fails the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    c.panels["eov"].rows[2] = "";
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "Utilities: SSP never reported 'SEU has been installed'");
}

TEST_CASE("step engine: SSP trying the wrong diskette first (SYS-1493) gets the requested one and option 0")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.expectedMessages.push_back("SYS-1493");
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    c.panels["ask1"].rows[2] = "SYS-1493  Options (0123 )";
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    INFO(f.step << ": " << f.reason);
    CHECK_FALSE(f.failed);
    REQUIRE(c.log.size() > 4);
    CHECK(c.log[3] == "insert /m/u1.img");
    CHECK(c.log[4] == "type 0");
}

TEST_CASE("step engine: a diskette SSP keeps refusing stops the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.expectedMessages.push_back("SYS-1494");
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    // Every answer brings the same refusal back, on a fresh screen.
    c.panels["ask1"].rows[2] = "SYS-1494  Options ( 123 )";
    c.panels["ask1"].enter = [](FakeConsole& f) {
        f.panels["ask1"].rows.push_back("again");
        f.show("ask1");
    };
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "SSP still refuses volume 5727-UT6, 1 after 4 answers (SYS-1494)");
}

TEST_CASE("step engine: a release's licensed program CNFIGSSP never offers stops the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.programs.push_back({"Query", {"Query/36 ."}, {}, "", ""});
    const std::map<std::string, std::string> volumes = {{"01", "/m/01.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "CNFIGSSP never offered Query");
}

TEST_CASE("step engine: SSP sitting on an answered diskette request stops the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    c.panels["ask1"].enter = nullptr;   // the answer changes nothing
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "SSP did not go on after SYS-3725 was answered for volume 5727-UT6, 1 (300 s)");
}

TEST_CASE("step engine: only a declared damage symptom is gone past, and it is reported")
{
    auto build = [](FakeConsole& c, ReleaseDefinition& d) {
        d = engineRelease();
        scriptPrograms(c, d);
        d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
        c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
        c.panels["ask1"].rows.push_back("SYS-5542 #CPML--MIC number 5676 not found in MSG1");
    };
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    {
        FakeConsole c;
        ReleaseDefinition d;
        build(c, d);
        const InstallFailure f = InstallEngine(d, c, volumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "SSP reported SYS-5542, which this installation does not expect");
    }
    {
        FakeConsole c;
        ReleaseDefinition d;
        build(c, d);
        d.knownDamage = {{"01", "SYS-5542", "MIC number 5676 not found", "its text is lost"}};
        InstallEngine engine(d, c, volumes);
        const InstallFailure f = engine.run();
        INFO(f.reason);
        CHECK_FALSE(f.failed);
        REQUIRE(engine.workarounds().size() == 1);
        CHECK(engine.workarounds()[0] ==
              "SYS-5542 (MIC number 5676 not found) went past: volume 01 is damaged; its text is lost");
    }
    {
        // The same message with another text is still an error.
        FakeConsole c;
        ReleaseDefinition d;
        build(c, d);
        d.knownDamage = {{"01", "SYS-5542", "MIC number 1234 not found", "its text is lost"}};
        const InstallFailure f = InstallEngine(d, c, volumes).run();
        CHECK(f.failed);
    }
}

TEST_CASE("step engine: a question in the rolling display is answered once, while it is the last line written")
{
    // Release 1 and 2 BLDLIBR ask "Do you wish to install the SEU format
    // source members?" in the Input-Output display.  The answered line stays
    // on the screen as later output rolls it up; it must not be answered
    // again.
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    d.steps = {{StepKind::WaitScreen, "BLDLIBR", "", 60, ""}, {StepKind::WaitScreen, "RPG --Insert", "", 60, ""}};
    d.successCheck.clear();
    d.responders = {{"install the SEU format source members", "Enter", "Y", true}};
    const std::string q = " Do you wish to install the SEU format source members? Enter 'Y' or 'N'.";
    c.panels["q"] = {{" BLDLIBR procedure is running", q}, {{23, 3, 60}}, [](FakeConsole& f) {
                         if (f.typed[{23, 3}] == "Y") f.show("rolled");
                     }, 23, 3};
    c.panels["rolled"] = {{" BLDLIBR procedure is running", q, " BLDLIBR procedure is running",
                           "RPG --Insert diskette containing this program product."},
                          {{23, 3, 60}},
                          nullptr,
                          23,
                          3};
    c.show("q");
    const InstallFailure f = InstallEngine(d, c, kVolumes).run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    CHECK(std::count(c.log.begin(), c.log.end(), "type Y") == 1);
    CHECK(c.current == "rolled");
}

TEST_CASE("step engine: cancelled in every kind of wait, it ends at once and is no failure")
{
    // Cancel when the engine first pauses while the named panel shows.
    struct Cancelling : FakeConsole {
        host::CancellationToken token;
        std::string at;
        double cancelledAt = -1;
        std::vector<std::string> steps;
        void pause(int milliseconds) override
        {
            if (cancelledAt < 0 && current == at) {
                cancelledAt = clock;
                token.cancel();
            }
            FakeConsole::pause(milliseconds);
        }
        void step(int number, int count, const std::string& text) override
        {
            steps.push_back(std::to_string(number) + "/" + std::to_string(count) + " " + text);
        }
    };
    ReleaseDefinition d = engineRelease();
    d.steps[0].what = "generation";
    auto run = [&d](Cancelling& c) {
        InstallEngine engine(d, c, kVolumes);
        engine.setCancellation(&c.token);
        const InstallFailure f = engine.run();
        CHECK(f.cancelled);
        CHECK_FALSE(f.failed);
        CHECK(f.reason.empty());
        CHECK(c.clock - c.cancelledAt <= InstallEngine::kPollMilliseconds / 1000.0);
        return f;
    };
    for (const char* panel : {"gen", "messages", "ask02", "ask05", "signon", "warning", "main", "status"}) {
        CAPTURE(panel);
        Cancelling c;
        scriptInstallation(c);
        c.at = panel;
        run(c);
        CHECK(c.current == panel);   // no key after the cancellation
    }
    {
        // WaitStopped, with SSP running on for ever.
        Cancelling c;
        scriptInstallation(c);
        c.panels["ask05"].enter = [](FakeConsole& f) { f.show("done"); };
        c.at = "done";
        CHECK(run(c).step.find("step 6 of 16") == 0);
        CHECK(c.steps.front() == "1/16 generation");
        CHECK(c.steps.back() == "6/16 ");
    }
    {
        // Waiting for W1 to invite input.
        Cancelling c;
        scriptInstallation(c);
        c.busyUntil = 1e9;
        c.at = "gen";
        run(c);
    }
    {
        // Set before the first step: nothing is pressed or inserted.
        FakeConsole c;
        scriptInstallation(c);
        host::CancellationToken token;
        token.cancel();
        InstallEngine engine(d, c, kVolumes);
        engine.setCancellation(&token);
        const InstallFailure f = engine.run();
        CHECK(f.cancelled);
        CHECK(c.log.empty());
    }
}
