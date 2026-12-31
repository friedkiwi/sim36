// The monitor's `create` command: blank disk sizes SSP accepts, blank
// diskettes the drive mounts, the confirmation that guards an existing file
// or an occupied slot, and the attach that follows.
#include <doctest/doctest.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "Cli/Console.h"
#include "Host/HostFile.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/MediaInspection.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/BlankMedia.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"

namespace fs = std::filesystem;
using sim36::monitor::SimulatorSession;
using sim36::storage::BlankMedia;
using sim36::storage::DisketteBackend;

namespace {

// A private scratch folder: a random name, created owner-only and
// exclusively, so nothing another user made in the shared temporary
// directory is written into.
struct ScratchDir {
    fs::path path;
    ScratchDir()
    {
        path = sim36::host::HostFile::temporaryDirectory() /
               ("sim36-create-" + sim36::host::HostFile::randomHex(16));
        REQUIRE(sim36::host::HostFile::createPrivateDirectory(path.string()) == 0);
    }
    ~ScratchDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    ScratchDir(const ScratchDir&) = delete;
    ScratchDir& operator=(const ScratchDir&) = delete;
    std::string operator/(const std::string& name) const { return (path / name).generic_string(); }
};

std::string message(const std::function<void()>& f)
{
    try {
        f();
    } catch (const std::exception& e) {
        return e.what();
    }
    FAIL("expected an exception");
    return {};
}

void writeText(const std::string& path, const std::string& text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
}

std::string readText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Run one monitor line from a command file: a file is never interactive,
// whatever standard input is, so a confirmation is refused, never awaited.
void runFromFile(SimulatorSession& session, const ScratchDir& dir, const std::string& line)
{
    const std::string file = dir / "commands.sim";
    writeText(file, line + "\n");
    session.executeFile(file, false);
}

std::vector<std::string> complete(const std::string& input)
{
    return sim36::cli::Console::candidates(input, [](const std::vector<std::string>& preceding) {
        sim36::monitor::CommandRegistry::Completion c = sim36::monitor::CommandRegistry::complete(preceding);
        return sim36::cli::Console::Completion{c.words, c.paths};
    });
}

}  // namespace

TEST_CASE("create: disk sizes are binary megabytes or exact bytes in whole 10-sector blocks")
{
    CHECK(BlankMedia::parseDiskBytes("200M") == 209715200);   // the old `truncate -s 209715200`
    CHECK(BlankMedia::parseDiskBytes("200m") == 209715200);
    CHECK(BlankMedia::parseDiskBytes("20M") == 20LL * 1048576);
    CHECK(BlankMedia::parseDiskBytes("30M") == 30LL * 1048576);
    CHECK(BlankMedia::parseDiskBytes("60M") == 60LL * 1048576);
    CHECK(BlankMedia::parseDiskBytes("2000M") == 2000LL * 1048576);
    CHECK(BlankMedia::parseDiskBytes("209715200") == 209715200);
    // Every multiple of 5M is a whole number of blocks: 5M = 20480 sectors.
    CHECK(BlankMedia::parseDiskBytes("5M") / 256 % 10 == 0);
    CHECK(BlankMedia::parseDiskBytes("4095M") == 4095LL * 1048576);
    CHECK(BlankMedia::parseDiskBytes("2099200") == 2099200);   // 8200 sectors, the smallest

    // Not a whole number of blocks: refused with the neighbours and the reason.
    std::string m = message([] { BlankMedia::parseDiskBytes("64M"); });
    CHECK(m.find("60M and 65M") != std::string::npos);
    CHECK(m.find("SYS-2848") != std::string::npos);
    m = message([] { BlankMedia::parseDiskBytes("209715201"); });
    CHECK(m.find("209715200 and 209717760") != std::string::npos);
    // M is the only suffix.
    CHECK(message([] { BlankMedia::parseDiskBytes("1G"); }).find("only M") != std::string::npos);
    CHECK(message([] { BlankMedia::parseDiskBytes("200K"); }).find("only M") != std::string::npos);
    CHECK_THROWS_AS(BlankMedia::parseDiskBytes("200MB"), std::invalid_argument);
    CHECK_THROWS_AS(BlankMedia::parseDiskBytes("1.5M"), std::invalid_argument);
    CHECK_THROWS_AS(BlankMedia::parseDiskBytes("-200M"), std::invalid_argument);
    CHECK_THROWS_AS(BlankMedia::parseDiskBytes(""), std::invalid_argument);
    CHECK_THROWS_AS(BlankMedia::parseDiskBytes("M"), std::invalid_argument);
    // Too small for anything past the IPL region; too large for 24 bits.
    CHECK(message([] { BlankMedia::parseDiskBytes("0M"); }).find("IPL region") != std::string::npos);
    CHECK(message([] { BlankMedia::parseDiskBytes("2M"); }).find("IPL region") != std::string::npos);
    CHECK(message([] { BlankMedia::parseDiskBytes("4100M"); }).find("4095M") != std::string::npos);
    CHECK_THROWS_AS(BlankMedia::parseDiskBytes("99999999999999M"), std::invalid_argument);
}

TEST_CASE("create: diskette types give the corpus geometries")
{
    struct Case {
        const char* type;
        const char* bytes;
        long long total;
        bool eightInch;
        int heads, sector;
    } cases[] = {
        {"8", "", 1255168, true, 2, 1024},      // 8-inch 2D, INIT FORMAT2
        {"2D", "", 1255168, true, 2, 1024},
        {"2d", "512", 1177344, true, 2, 512},   // IBM's 8-inch distribution layout
        {"8", "256", 1011712 + 9984, true, 2, 256},
        {"5.25", "", 1258496, false, 2, 1024},  // 5363/5364 media
        {"5.25", "512", 1180672, false, 2, 512},
        {"1", "", 256256, true, 1, 128},        // Diskette 1, INIT FORMAT
        {"1", "128", 256256, true, 1, 128},
    };
    for (const Case& c : cases) {
        CAPTURE(c.type);
        CAPTURE(c.bytes);
        BlankMedia::DisketteFormat f = BlankMedia::parseDisketteType(c.type, c.bytes);
        CHECK(f.totalBytes() == c.total);
        CHECK(f.eightInch == c.eightInch);
        CHECK(f.heads() == c.heads);
        CHECK(f.dataSectorBytes == c.sector);
    }
    CHECK(message([] { BlankMedia::parseDisketteType("1", "512"); }).find("use type 8") != std::string::npos);
    CHECK(message([] { BlankMedia::parseDisketteType("8", "128"); }).find("type 1") != std::string::npos);
    CHECK_THROWS_AS(BlankMedia::parseDisketteType("3.5", ""), std::invalid_argument);
    CHECK_THROWS_AS(BlankMedia::parseDisketteType("2HC", ""), std::invalid_argument);
    CHECK_THROWS_AS(BlankMedia::parseDisketteType("8", "2048"), std::invalid_argument);
}

TEST_CASE("create: every blank diskette mounts with the geometry it was made with")
{
    ScratchDir dir;
    for (const char* type : {"8", "5.25", "1"}) {
        for (const char* bytes : {"", "256", "512", "1024"}) {
            if (std::string(type) == "1" && std::string(bytes) != "") continue;
            CAPTURE(type);
            CAPTURE(bytes);
            BlankMedia::DisketteFormat f = BlankMedia::parseDisketteType(type, bytes);
            const std::string path = dir / (std::string("d") + type + "-" + bytes + ".img");
            BlankMedia::writeDiskette(path, f, false);
            CHECK(static_cast<long long>(fs::file_size(path)) == f.totalBytes());

            std::string why;
            auto medium = DisketteBackend::open(path, false, why);
            REQUIRE_MESSAGE(medium, why);
            const auto& g = medium->geometry();
            CHECK(g.isEightInch() == f.eightInch);
            CHECK(g.dataSectorBytes() == f.dataSectorBytes);
            CHECK(g.heads() == f.heads());
            CHECK(g.cylinders() == 77);
            CHECK(g.totalBytes() == f.totalBytes());
            CHECK(g.volumeId() == "IBMIRD");
            CHECK(g.lastSequentialCylinder() == 74);
            // No active data set: every label slot is deleted.
            DisketteBackend::DataSet d;
            CHECK_FALSE(medium->findDataSet("DATA", d));
            std::vector<uint8_t> label;
            REQUIRE(medium->readRecord(0, 0, 8, label));
            CHECK(label[0] == 0xC4);   // EBCDIC 'D'
            REQUIRE(medium->readRecord(0, 0, 5, label));
            CHECK(label[0] == 0xC5);   // EBCDIC 'E' of ERMAP
            // The data area is blank.
            REQUIRE(medium->readRecord(76, f.heads() - 1, g.dataSectorsPerTrack(), label));
            CHECK(label == std::vector<uint8_t>(static_cast<std::size_t>(f.dataSectorBytes), 0));
        }
    }
    // 1184 is the sequential-sector limit the Advanced/36 diskette driver
    // compares against on 8-inch 1024-byte media.
    std::string why;
    BlankMedia::writeDiskette(dir / "limit.img", BlankMedia::parseDisketteType("8", ""), false);
    auto medium = DisketteBackend::open(dir / "limit.img", true, why);
    REQUIRE(medium);
    CHECK(medium->geometry().lastSequentialSector() == 1184);
}

TEST_CASE("host file: createNew makes a binary file and leaves an existing one alone")
{
    ScratchDir dir;
    const fs::path path = dir.path / fs::u8path(u8"disk \u00e9\u65e5.img");
    const std::string bytes("a\r\n\n\x1a\0b", 7);
    {
        const sim36::host::UniqueFile f = sim36::host::HostFile::createNew(path);
        REQUIRE(f != nullptr);
        CHECK(std::fwrite(bytes.data(), 1, bytes.size(), f.get()) == bytes.size());
    }
    const auto contents = [&path] {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    CHECK(contents() == bytes);
    errno = 0;
    CHECK(sim36::host::HostFile::createNew(path) == nullptr);
    CHECK(errno == EEXIST);
    CHECK(contents() == bytes);
    errno = 0;
    CHECK(sim36::host::HostFile::createNew(dir.path / "missing" / "disk.img") == nullptr);
    CHECK(errno == ENOENT);
}

TEST_CASE("create: a new image never truncates an existing file; a replacement is whole")
{
    ScratchDir dir;
    const std::string path = dir / "disk.img";
    BlankMedia::writeDisk(path, 20LL * 1048576, false);
    CHECK(fs::file_size(path) == 20ULL * 1048576);
    writeText(path, "keep");
    CHECK(message([&] { BlankMedia::writeDisk(path, 20LL * 1048576, false); }).find("already exists") !=
          std::string::npos);
    CHECK(readText(path) == "keep");

    BlankMedia::writeDisk(path, 20LL * 1048576, true);
    CHECK(fs::file_size(path) == 20ULL * 1048576);
    // Nothing is left beside it.
    int entries = 0;
    for (const auto& e : fs::directory_iterator(dir.path)) { (void)e; ++entries; }
    CHECK(entries == 1);

    sim36::storage::DiskBackend disk(path, sim36::storage::VolumeMode::ReadOnly);
    CHECK(disk.sectorCount() == 81920);
    std::vector<uint8_t> sector;
    REQUIRE(disk.readSector(81919, sector));
    CHECK(sector == std::vector<uint8_t>(256, 0));

    CHECK_THROWS(BlankMedia::writeDisk(dir / "missing/disk.img", 20LL * 1048576, false));
}

TEST_CASE("create disk0: makes the image and attaches it as attach would")
{
    ScratchDir dir;
    SimulatorSession session;
    const std::string path = dir / "ssp51.img";
    session.execute("create disk0 " + path + " 200M");
    CHECK(fs::file_size(path) == 209715200ULL);
    CHECK(session.definition().volumePath == path);
    CHECK_FALSE(session.definition().volumeReadOnly);
    CHECK_FALSE(session.definition().volumeOverlay);

    // `create` is an action: the saved configuration attaches the image.
    const std::string replay = sim36::monitor::ConfigurationRenderer::renderReplay(session.definition());
    // The renderer writes the path in its own quoting (backslashes on
    // Windows), so look for the line rather than the exact spelling.
    // Everything else is at its default, so the attach line comes first.
    REQUIRE(replay.rfind("attach disk0 ", 0) == 0);
    const std::string attach = replay.substr(0, replay.find('\n'));
    CHECK(attach.find("ssp51.img") != std::string::npos);
    CHECK(replay.find("\ncreate ") == std::string::npos);
}

TEST_CASE("media list: a diskette's size is in K, a capture's too, and never the file's")
{
    ScratchDir dir;
    const std::string flat = dir / "flat.img";
    const std::string capture = dir / "capture.imd";
    BlankMedia::writeDiskette(flat, BlankMedia::parseDisketteType("2D", "1024"), false);
    long long bytes = 0;
    {
        std::string reason;
        const auto d = DisketteBackend::open(flat, true, reason);
        REQUIRE_MESSAGE(d, reason);
        bytes = d->geometry().totalBytes();
        sim36::monitor::media::disketteExport(*d, capture, false);
    }
    // Over 1M, and a blank diskette's capture is a far smaller file.
    REQUIRE(bytes > 1024 * 1024);
    REQUIRE(static_cast<long long>(fs::file_size(capture)) < bytes / 2);
    const std::string size = std::to_string(bytes / 1024) + "K";
    for (const std::string& path : {flat, capture}) {
        SimulatorSession session;
        session.execute("attach diskette0 " + path);
        const std::vector<std::string> lines = session.mediaLines();
        REQUIRE(lines.size() == 2);
        CHECK(lines[1] == "Diskette: " + fs::path(path).filename().string() + "  " + size);
    }
}

TEST_CASE("create: an existing file or an occupied slot is refused from a command file without --yes")
{
    ScratchDir dir;
    SimulatorSession session;
    const std::string first = dir / "first.img";
    const std::string second = dir / "second.img";
    runFromFile(session, dir, "create disk0 " + first + " 20M");
    REQUIRE(session.definition().volumePath == first);

    // The slot is occupied: refused, slot unchanged, nothing created.
    std::string m = message([&] { runFromFile(session, dir, "create disk0 " + second + " 30M"); });
    CHECK(m.find("disk0 holds") != std::string::npos);
    CHECK(m.find("--yes") != std::string::npos);
    CHECK(session.definition().volumePath == first);
    CHECK_FALSE(fs::exists(second));

    // The file exists: refused and left exactly as it was.
    runFromFile(session, dir, "detach disk0");
    writeText(second, "keep");
    m = message([&] { runFromFile(session, dir, "create disk0 " + second + " 30M"); });
    CHECK(m.find("exists and will be overwritten") != std::string::npos);
    CHECK(readText(second) == "keep");
    CHECK(session.definition().volumePath.empty());

    // --yes confirms both.
    runFromFile(session, dir, "attach disk0 " + first);
    runFromFile(session, dir, "create disk0 " + second + " 30M --yes");
    CHECK(fs::file_size(second) == 30ULL * 1048576);
    CHECK(session.definition().volumePath == second);
    CHECK(fs::file_size(first) == 20ULL * 1048576);   // the detached image is untouched

    // The same for the diskette slot.
    const std::string floppy = dir / "floppy.img";
    runFromFile(session, dir, "create diskette0 " + floppy + " 8");
    CHECK(session.definition().diskettePath == floppy);
    CHECK(fs::file_size(floppy) == 1255168ULL);
    m = message([&] { runFromFile(session, dir, "create diskette0 " + floppy + " 5.25"); });
    CHECK(m.find("diskette0 holds") != std::string::npos);
    CHECK(fs::file_size(floppy) == 1255168ULL);
    runFromFile(session, dir, "create diskette0 " + floppy + " 5.25 --yes");
    CHECK(fs::file_size(floppy) == 1258496ULL);
    CHECK(session.definition().diskettePath == floppy);
}

TEST_CASE("create: an image that another emulator has attached is not overwritten")
{
    ScratchDir dir;
    const std::string path = dir / "busy.img";
    BlankMedia::writeDisk(path, 20 * BlankMedia::kMegabyte, false);
    SimulatorSession session;
    {
        const sim36::storage::DiskBackend other(path, sim36::storage::VolumeMode::ReadWrite);
        std::string why;
        CHECK(BlankMedia::inUse(path, why));
        const std::string text = message([&] { session.execute("create disk0 \"" + path + "\" 20M --yes"); });
        CHECK(text.find("attached by another emulator") != std::string::npos);
    }
    std::string why;
    CHECK_FALSE(BlankMedia::inUse(path, why));
}

TEST_CASE("create: argument errors name the fix")
{
    ScratchDir dir;
    SimulatorSession session;
    CHECK(message([&] { session.execute("create floppy0 " + (dir / "f.img") + " 8"); })
              .find("diskette0") != std::string::npos);
    CHECK(message([&] { session.execute("create tape0 " + (dir / "t.tap")); }).find("create tape0 <path>") !=
          std::string::npos);
    CHECK_THROWS(session.execute("create"));
    CHECK_THROWS(session.execute("create disk0 " + (dir / "d.img")));
    CHECK(message([&] { session.execute("create disk0 " + (dir / "d.img") + " 64M"); }).find("65M") !=
          std::string::npos);
    CHECK_THROWS(session.execute("create diskette0 " + (dir / "f.img") + " 3.5"));
    CHECK_THROWS(session.execute("create disk0 " + (dir / "nofolder/d.img") + " 20M"));
    // Nothing was created by any of them.
    CHECK(fs::is_empty(dir.path));
}

TEST_CASE("create: completion offers the slots, sizes and types")
{
    std::vector<std::string> v = complete("create ");
    CHECK(v == std::vector<std::string>{"disk0", "diskette0", "tape0"});
    CHECK(complete("cre") == std::vector<std::string>{"create"});
    v = complete("create disk0 x.img ");
    CHECK(std::find(v.begin(), v.end(), "200M") != v.end());
    v = complete("create diskette0 x.img ");
    CHECK(std::find(v.begin(), v.end(), "5.25") != v.end());
    v = complete("create diskette0 x.img 8 ");
    CHECK(std::find(v.begin(), v.end(), "1024") != v.end());
    CHECK(std::find(v.begin(), v.end(), "--yes") != v.end());
    CHECK(complete("create disk0 x.img 200M ") == std::vector<std::string>{"--yes"});
    CHECK(sim36::monitor::CommandRegistry::isHostControl({"create", "disk0", "x", "200M"}));
}
