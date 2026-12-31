// The autoinstall pieces: SHA-256, the ImageDisk reader, the ZIP entry-name
// guard, the media cache and the release definitions (the step engine is in
// InstallEngineTests.cpp).  Everything here is synthetic: no IBM media.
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

TEST_CASE("autoinstall presses Enter for each message before the reload")
{
    for (const char* id : {"r1", "r2", "r3", "r4", "r5", "r5.1"}) {
        INFO(id);
        const std::vector<Step>& s = findRelease(id)->steps;
        const auto messages = std::find_if(s.begin(), s.end(), [](const Step& x) {
            return x.kind == StepKind::WaitScreen && x.text == "SSP GENERATION AND RELOAD - MESSAGES";
        });
        REQUIRE(messages != s.end());
        CHECK((messages + 1)->kind == StepKind::Send);
        CHECK((messages + 1)->text == "Enter");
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
    // Steps the native CSP needs and the microcode one doesn't.
    base.expectedMessages.push_back("SYS-3922");
    const std::vector<Step> native = {{StepKind::WaitScreen, "SYS-3922", "", 60, ""},
                                      {StepKind::Send, "Enter", "", 0, ""},
                                      {StepKind::WaitStopped, "IPL from disk", "", 60, ""},
                                      {StepKind::EjectDiskette, "", "", 0, ""},
                                      {StepKind::IplFromDisk, "", "", 0, ""}};
    LicensedProgram kept, dropped;
    kept.name = "RPG II";
    kept.items = {"RPG II"};
    dropped.name = "COBOL";
    dropped.items = {"COBOL"};
    base.programs = {kept, dropped};
    CspRoute route = testRoute();
    route.microcodeAnswer = "N";
    route.skips = {{"COBOL", "not on this route"}, {"BASIC", "no diskette"}};

    const std::size_t steps = base.steps.size();
    base.steps.insert(base.steps.end(), native.begin(), native.end());
    const std::size_t volumes = base.volumes.size();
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
    REQUIRE(d.steps.size() == steps + 1);
    CHECK(d.steps.back().kind == StepKind::EjectDiskette);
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
    CHECK(base.steps.size() == steps + native.size());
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
    // Its programs are at R5 M1 where the 8-inch set has them, else declared
    // substitutions.
    for (const auto& v : std::map<std::string, std::string>{{"5727-UT1, 1", "234"}, {"5727-RG1, 1", "236"},
                                                            {"5727-WS1, 1", "239"}, {"5727-WS1, 3", "237"},
                                                            {"5727-SS1/FEAT-6001, 2", "241"}, {"5727-CB1, 1", "183"}}) {
        INFO(v.first);
        REQUIRE(d->volume(v.first) != nullptr);
        CHECK(d->volume(v.first)->member == "S36_R05/S36_" + v.second + ".IMD");
    }
    for (const LicensedProgram& p : d->programs) {
        INFO(p.name);
        if (p.name.rfind("COBOL", 0) == 0) CHECK_FALSE(p.substitution.empty());
        if (p.name.rfind("RPG II", 0) == 0) CHECK(p.substitution.empty());
    }
    // The setup's answers and diskettes, in order.
    std::vector<std::string> operatorDid;
    for (const Step& s : d->setup.steps)
        if (s.kind == StepKind::TypeAtCursor || s.kind == StepKind::InsertVolume) operatorDid.push_back(s.text);
    CHECK(operatorDid == std::vector<std::string>{"18", "23", "3", "1", "1", "1", "DSKT02", "DSKT03", "DSKT02",
                                                  "DSKT03", "DSKT01", "2"});
}

TEST_CASE("r4-csp runs Release 4's own customer setup and installs the programs of r4")
{
    const ReleaseDefinition* d = findRelease("r4-csp");
    const ReleaseDefinition* native = findRelease("r4");
    REQUIRE(d != nullptr);
    REQUIRE(native != nullptr);
    CHECK(d->mainStorageKb == 1024);
    REQUIRE_FALSE(d->diskSizes.empty());
    CHECK(d->diskSizes.front() == 60LL << 20);
    for (const auto& v : std::map<std::string, std::string>{{"DSKT01", "094"}, {"DSKT02", "095"}, {"DSKT03", "096"}}) {
        INFO(v.first);
        REQUIRE(d->volume(v.first) != nullptr);
        CHECK(d->volume(v.first)->member == "S36_R04/S36_" + v.second + ".IMD");
    }
    std::vector<std::string> operatorDid;
    for (const Step& s : d->setup.steps)
        if (s.kind == StepKind::TypeAtCursor || s.kind == StepKind::InsertVolume) operatorDid.push_back(s.text);
    CHECK(operatorDid == std::vector<std::string>{"18", "21", "2", "3", "1", "1", "1", "1", "DSKT02", "DSKT03",
                                                  "DSKT02", "DSKT03", "DSKT01", "2"});
    // Its Reload does not ask about the microcode; the native one does.
    auto asks = [](const ReleaseDefinition& r) {
        return std::any_of(r.steps.begin(), r.steps.end(), [](const Step& s) { return s.text == "functional microcode"; });
    };
    CHECK_FALSE(asks(*d));
    CHECK(asks(*native));
    CHECK(native->mainStorageKb == 0);
    // The same programs, skips and damaged sectors.
    REQUIRE(d->programs.size() == native->programs.size());
    for (std::size_t i = 0; i < d->programs.size(); ++i) {
        CHECK(d->programs[i].name == native->programs[i].name);
        CHECK(d->programs[i].skipped == native->programs[i].skipped);
    }
    REQUIRE(d->volume("5727-SS1, 13") != nullptr);
    CHECK(d->volume("5727-SS1, 13")->allowBadReason == native->volume("5727-SS1, 13")->allowBadReason);
    CHECK(d->knownDamage.size() == native->knownDamage.size());
}

TEST_CASE("r3-csp and r2-csp run Release 3's customer setup and install the programs of r3 and r2")
{
    auto has = [](const ReleaseDefinition& r, const std::string& text) {
        return std::any_of(r.steps.begin(), r.steps.end(), [&](const Step& s) { return s.text == text; });
    };
    for (const std::string id : {"r3", "r2"}) {
        INFO(id);
        const ReleaseDefinition* d = findRelease(id + "-csp");
        const ReleaseDefinition* native = findRelease(id);
        REQUIRE(d != nullptr);
        REQUIRE(native != nullptr);
        CHECK(d->status == ReleaseStatus::Works);
        CHECK(d->mainStorageKb == 1024);
        CHECK(native->mainStorageKb == 0);
        REQUIRE_FALSE(d->diskSizes.empty());
        CHECK(d->diskSizes.front() == 60LL << 20);
        // Release 2 has a DSKT02 of its own.
        const std::string prefix = id == "r2" ? "setup " : "";
        CHECK(d->setup.volume == prefix + "DSKT01");
        for (const auto& v : std::map<std::string, std::string>{{"DSKT01", "028"}, {"DSKT02", "029"}, {"DSKT03", "030"}}) {
            INFO(v.first);
            REQUIRE(d->volume(prefix + v.first) != nullptr);
            CHECK(d->volume(prefix + v.first)->member == "S36_R03/S36_" + v.second + ".IMD");
        }
        std::vector<std::string> operatorDid;
        for (const Step& s : d->setup.steps)
            if (s.kind == StepKind::TypeAtCursor || s.kind == StepKind::InsertVolume) operatorDid.push_back(s.text);
        CHECK(operatorDid == std::vector<std::string>{"18", "21", "2", "3", "1", "1", prefix + "DSKT02",
                                                      prefix + "DSKT03", prefix + "DSKT02", prefix + "DSKT03",
                                                      prefix + "DSKT01", "2"});
        // Their Reload does not ask about the microcode; the native ones do.
        CHECK_FALSE(has(*d, "functional microcode"));
        CHECK(has(*native, "functional microcode"));
        // SSP IPLs by itself after CNFIGSSP: one IPL from disk, not two.
        auto ipls = [](const ReleaseDefinition& r) {
            return std::count_if(r.steps.begin(), r.steps.end(), [](const Step& s) { return s.kind == StepKind::IplFromDisk; });
        };
        CHECK(ipls(*d) == 1);
        CHECK(ipls(*native) == 2);
        REQUIRE(d->programs.size() == native->programs.size());
        for (std::size_t i = 0; i < d->programs.size(); ++i) {
            CHECK(d->programs[i].name == native->programs[i].name);
            CHECK(d->programs[i].skipped == native->programs[i].skipped);
        }
    }
    // Only Release 2 finds another release's microcode on the disk.
    CHECK_FALSE(has(*findRelease("r3-csp"), "SYS-3922"));
    CHECK(has(*findRelease("r2-csp"), "SYS-3922"));
    CHECK(findRelease("r3-csp")->volume("DSKT24") == nullptr);
    CHECK(findRelease("r2-csp")->volume("DSKT02")->file == "S36_1016.IMD");
    CHECK(findRelease("r2")->volume("DSKT02")->file == "S36_1013.IMD");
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

TEST_CASE("release definitions: the shutdown reads SYS-5677 in console mode")
{
    // Sys Req and console mode before the command is typed, then SYS-5677
    // from the console's message log.
    for (const ReleaseDefinition& d : releases()) {
        CAPTURE(d.id);
        if (d.cspType == "microcode") {
            // Sys Req takes effect at Enter, and STOP SYSTEM is typed in console mode.
            std::vector<std::string> texts;
            for (const Step& s : d.shutdown) texts.push_back(s.text);
            CHECK(texts == std::vector<std::string>{"SysReq", "Enter", "CONSOLE", "STOP SYSTEM", "Enter", "5676",
                                                    "5677", ""});
            CHECK(d.shutdown[6].kind == StepKind::ReadMessages);
            CHECK(d.shutdown.back().kind == StepKind::PowerOff);
            continue;
        }
        REQUIRE(d.shutdown.size() == 7);
        CHECK(d.shutdown[0].kind == StepKind::Send);
        CHECK(d.shutdown[0].text == "SysReq");
        CHECK(d.shutdown[1].kind == StepKind::WaitScreen);
        CHECK(d.shutdown[1].text == "CONSOLE");
        CHECK(d.shutdown[2].kind == StepKind::TypeAtCursor);
        CHECK(d.shutdown[2].text == "STOP SYSTEM");
        CHECK(d.shutdown[4].kind == StepKind::WaitScreen);
        CHECK(d.shutdown[4].text == "5676");
        CHECK(d.shutdown[5].kind == StepKind::ReadMessages);
        CHECK(d.shutdown[5].text == "5677");
        CHECK(d.shutdown[6].kind == StepKind::PowerOff);
    }
}
