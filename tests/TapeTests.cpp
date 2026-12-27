#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "Devices/VirtualTape.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Storage/FolderTapeBackend.h"
#include "Storage/SimhTapeBackend.h"
#include "Storage/TapeBackend.h"
#include "Storage/TapeBackendFactory.h"
#include "TempPath.h"

using namespace sim36;

namespace {

struct TapeFolder
{
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 ("sim36-tape-test-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));

    TapeFolder()
    {
        std::string reason;
        REQUIRE(storage::FolderTapeBackend::init(path.string(), "TEST01", "OWNER", reason));
    }

    ~TapeFolder() { std::filesystem::remove_all(path); }

    nlohmann::ordered_json manifest() const
    {
        std::ifstream in(path / "manifest.json");
        return nlohmann::ordered_json::parse(in);
    }

    void manifest(const nlohmann::ordered_json& value)
    {
        std::ofstream out(path / "manifest.json", std::ios::trunc);
        out << value.dump(2) << '\n';
    }

    std::unique_ptr<storage::FolderTapeBackend> open(std::string& reason) const
    {
        return storage::FolderTapeBackend::open(path.string(), true, reason);
    }
};

struct TapFile
{
    std::filesystem::path path;

    explicit TapFile(const char* extension = ".tap")
        : path(std::filesystem::temp_directory_path() /
               ("sim36-simh-tape-test-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + extension))
    {
        std::filesystem::remove(path);
    }
    TapFile(const TapFile&) = delete;
    TapFile& operator=(const TapFile&) = delete;
    ~TapFile()
    {
        std::error_code ec;
        std::filesystem::permissions(path, std::filesystem::perms::owner_all, std::filesystem::perm_options::add, ec);
        std::filesystem::remove(path, ec);
    }

    void write(const std::vector<uint8_t>& bytes) const
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    std::vector<uint8_t> bytes() const
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

void le32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 0; i < 4; i++) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void simhRecord(std::vector<uint8_t>& out, const std::vector<uint8_t>& data, bool pad = true, uint32_t flags = 0)
{
    le32(out, static_cast<uint32_t>(data.size()) | flags);
    out.insert(out.end(), data.begin(), data.end());
    if (pad && (data.size() & 1U) != 0) out.push_back(0);
    le32(out, static_cast<uint32_t>(data.size()) | flags);
}

void awsHeader(std::vector<uint8_t>& out, uint16_t length, uint16_t previous, uint8_t flags)
{
    out.push_back(static_cast<uint8_t>(length));
    out.push_back(static_cast<uint8_t>(length >> 8));
    out.push_back(static_cast<uint8_t>(previous));
    out.push_back(static_cast<uint8_t>(previous >> 8));
    out.push_back(flags);
    out.push_back(0);
}

// True when the host will still let this process write `path` (an
// administrator ignores permission bits), so a read-only probe cannot be
// demonstrated.
bool hostCanWrite(const std::filesystem::path& path)
{
    if (std::filesystem::is_directory(path)) {
        auto probe = path / ".sim36-test-probe";
        bool ok = static_cast<bool>(std::ofstream(probe));
        std::error_code ec;
        std::filesystem::remove(probe, ec);
        return ok;
    }
    return static_cast<bool>(std::fstream(path, std::ios::in | std::ios::out | std::ios::binary));
}

// A guest-side harness for the tape device: one IOB, one data buffer.
struct TapeDrive
{
    static constexpr int kIob = 0x1000;
    static constexpr int kBuffer = 0x2000;
    machine::MachineState state{64 * 1024};
    monitor::Tracer trace;
    devices::VirtualTape tape{state, trace};

    int issue(int command, int modifier, int length)
    {
        for (int i = 0; i < 0x40; i++) state.writeByte(kIob + i, 0);
        state.writeByte(kIob + devices::TapeIob::kOffCommand, static_cast<uint8_t>(command));
        state.writeByte(kIob + devices::TapeIob::kOffModifier, static_cast<uint8_t>(modifier));
        state.writeHalf(kIob + devices::TapeIob::kOffBlockLength, static_cast<uint16_t>(length));
        state.writeByte(kIob + devices::TapeIob::kOffDataFlag, 1);
        state.writeAddr24(kIob + devices::TapeIob::kOffDataBuffer, kBuffer);
        tape.execute(kIob, 0);
        return state.readByte(kIob + devices::TapeIob::kOffCompletion);
    }
    int mic() { return state.readHalf(kIob + devices::TapeIob::kOffMic); }
};

// A backend whose host fails: reads and flushes throw, writes answer an
// unexpected condition.
class FailingTape : public storage::ITapeBackend {
public:
    const std::string& path() const override { return path_; }
    bool readOnly() const override { return false; }
    bool loaded() const override { return loaded_; }
    std::string volumeId() const override { return std::string(); }
    void load() override { loaded_ = true; }
    void unload() override
    {
        if (failUnload) throw storage::TapeIoError("simulated flush failure");
        loaded_ = false;
    }
    void rewind() override {}
    storage::TapeResult readBlock(std::vector<uint8_t>&) override
    {
        throw storage::TapeIoError("simulated read failure");
    }
    storage::TapeResult writeBlock(const uint8_t*, int, int) override { return writeAnswer; }
    storage::TapeResult writeTapeMark() override { return writeAnswer; }
    storage::TapeResult spaceRecords(int, int& spaced) override
    {
        spaced = 0;
        return storage::TapeResult::Ok;
    }
    storage::TapeResult spaceFiles(int, int& spaced) override
    {
        spaced = 0;
        return storage::TapeResult::Ok;
    }
    storage::TapePosition readPosition() const override { return {}; }
    void sync() override {}

    bool failUnload = false;
    storage::TapeResult writeAnswer = storage::TapeResult::Ok;

private:
    std::string path_ = "failing";
    bool loaded_ = false;
};

}  // namespace

TEST_CASE("folder tape rejects malformed media before load")
{
    SUBCASE("a canonical blank tape opens")
    {
        TapeFolder tape;
        std::string reason;
        CHECK(tape.open(reason) != nullptr);
    }

    SUBCASE("the format version is exact")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["formatVersion"] = 2;
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("formatVersion") != std::string::npos);
    }

    SUBCASE("blob paths cannot traverse")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["files"][0]["blob"] = "../outside.dat";
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("unsafe blob path") != std::string::npos);
    }

    SUBCASE("sequences are contiguous")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["files"][1]["sequence"] = 3;
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("expected 2") != std::string::npos);
    }

    SUBCASE("block lengths are bounded")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["files"][0]["blockLength"] = 0x8000;
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("outside 1..32767") != std::string::npos);
    }

    SUBCASE("blob sizes must match")
    {
        TapeFolder tape;
        std::filesystem::resize_file(tape.path / "0001.dat", 79);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("manifest declares 80") != std::string::npos);
    }

    SUBCASE("decoded labels are checked against bytes")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["files"][0]["labels"]["vol1"]["ownerId"] = "NOTOWNER";
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("decoded labels do not match") != std::string::npos);
    }
}

TEST_CASE("saved tape positions restore exactly")
{
    TapeFolder tape;
    std::string reason;
    auto writable = storage::FolderTapeBackend::open(tape.path.string(), false, reason);
    REQUIRE(writable != nullptr);
    writable->load();

    int spaced = 0;
    REQUIRE(writable->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    const uint8_t one[] = {1, 2, 3};
    const uint8_t two[] = {4, 5};
    REQUIRE(writable->writeBlock(one, 0, 3) == storage::TapeResult::Ok);
    REQUIRE(writable->writeBlock(two, 0, 2) == storage::TapeResult::Ok);
    REQUIRE(writable->writeTapeMark() == storage::TapeResult::Ok);
    writable->unload();

    auto medium = storage::FolderTapeBackend::open(tape.path.string(), true, reason);
    REQUIRE(medium != nullptr);
    medium->load();

    auto verifyRestore = [&](const storage::TapePosition& wanted) {
        INFO(wanted.toString());
        REQUIRE(storage::restoreTapePosition(*medium, wanted, reason));
        CHECK(medium->readPosition().toString() == wanted.toString());
    };

    verifyRestore({0, 0, false, true, false});
    verifyRestore({1, 1, false, false, false});
    verifyRestore({1, 2, true, false, false});
    verifyRestore({2, 0, false, false, true});

    storage::TapePosition impossible{3, 0, false, false, true};
    CHECK_FALSE(storage::restoreTapePosition(*medium, impossible, reason));
    CHECK(reason.find("cannot restore tape file 3") != std::string::npos);
}

TEST_CASE("SIMH tape framing is validated and supports full tape semantics")
{
    TapFile file;
    const auto& path = file.path;

    std::string reason;
    auto tape = storage::SimhTapeBackend::open(path.string(), false, reason, true);
    REQUIRE(tape != nullptr);
    CHECK(std::filesystem::file_size(path) == 0);
    tape->load();
    CHECK(tape->readPosition().endOfData);

    const uint8_t odd[] = {0x11, 0x22, 0x33};
    const uint8_t even[] = {0x44, 0x55};
    REQUIRE(tape->writeBlock(odd, 0, 3) == storage::TapeResult::Ok);
    REQUIRE(tape->writeBlock(even, 0, 2) == storage::TapeResult::Ok);
    REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
    REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
    tape->unload();

    // 3-byte record: 4 + 3 + one pad + 4; 2-byte record: 4 + 2 + 4;
    // followed by two four-byte tape marks.
    CHECK(std::filesystem::file_size(path) == 30);
    auto reopened = storage::SimhTapeBackend::open(path.string(), true, reason);
    REQUIRE(reopened != nullptr);
    reopened->load();
    std::vector<uint8_t> actual;
    CHECK(reopened->readBlock(actual) == storage::TapeResult::Ok);
    CHECK(actual == std::vector<uint8_t>(odd, odd + 3));
    CHECK(reopened->readBlock(actual) == storage::TapeResult::Ok);
    CHECK(actual == std::vector<uint8_t>(even, even + 2));
    CHECK(reopened->readBlock(actual) == storage::TapeResult::TapeMark);
    CHECK(reopened->readBlock(actual) == storage::TapeResult::TapeMark);
    CHECK(reopened->readBlock(actual) == storage::TapeResult::EndOfData);

    reopened->rewind();
    int spaced = 0;
    CHECK(reopened->spaceRecords(2, spaced) == storage::TapeResult::Ok);
    CHECK(spaced == 2);
    CHECK(reopened->readPosition().atTapeMark);
    CHECK(reopened->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    CHECK(reopened->readPosition().atTapeMark);
    CHECK(reopened->spaceFiles(-1, spaced) == storage::TapeResult::Ok);
    CHECK(reopened->readPosition().fileNumber == 0);
}

TEST_CASE("SIMH tape overwrite erases forward and malformed records are refused")
{
    TapFile file;
    const auto& path = file.path;

    std::string reason;
    auto tape = storage::SimhTapeBackend::open(path.string(), false, reason, true);
    REQUIRE(tape != nullptr);
    tape->load();
    const uint8_t records[] = {1, 2, 3};
    for (uint8_t record : records) REQUIRE(tape->writeBlock(&record, 0, 1) == storage::TapeResult::Ok);
    tape->rewind();
    int spaced = 0;
    REQUIRE(tape->spaceRecords(1, spaced) == storage::TapeResult::Ok);
    const uint8_t replacement[] = {9, 8};
    REQUIRE(tape->writeBlock(replacement, 0, 2) == storage::TapeResult::Ok);
    REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
    tape->unload();

    auto reopened = storage::SimhTapeBackend::open(path.string(), true, reason);
    REQUIRE(reopened != nullptr);
    reopened->load();
    std::vector<uint8_t> actual;
    REQUIRE(reopened->readBlock(actual) == storage::TapeResult::Ok);
    CHECK(actual == std::vector<uint8_t>{1});
    REQUIRE(reopened->readBlock(actual) == storage::TapeResult::Ok);
    CHECK(actual == std::vector<uint8_t>({9, 8}));
    CHECK(reopened->readBlock(actual) == storage::TapeResult::TapeMark);
    CHECK(reopened->readBlock(actual) == storage::TapeResult::EndOfData);

    // Corrupt the trailing length of the first record.
    {
        std::fstream io(path, std::ios::binary | std::ios::in | std::ios::out);
        io.seekp(6);
        const char bad = 2;
        io.write(&bad, 1);
    }
    CHECK(storage::SimhTapeBackend::open(path.string(), true, reason) == nullptr);
    CHECK(reason.find("marker mismatch") != std::string::npos);
}

TEST_CASE("tape backend selection is based only on directory versus file")
{
    std::string reason;
    TapeFolder folder;
    auto folderBackend = storage::openTapeBackend(folder.path.string(), true, reason);
    REQUIRE(folderBackend != nullptr);
    CHECK(dynamic_cast<storage::FolderTapeBackend*>(folderBackend.get()) != nullptr);

    TapFile blank;
    {
        std::ofstream create(blank.path, std::ios::binary);
    }
    auto fileBackend = storage::openTapeBackend(blank.path.string(), true, reason);
    REQUIRE(fileBackend != nullptr);
    CHECK(dynamic_cast<storage::SimhTapeBackend*>(fileBackend.get()) != nullptr);

    TapFile missing;
    REQUIRE_FALSE(std::filesystem::exists(missing.path));
    // A missing path is a mistake unless a new tape was asked for.
    CHECK(storage::openTapeBackend(missing.path.string(), false, reason) == nullptr);
    CHECK(reason.find("does not exist") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(missing.path));
    auto created = storage::openTapeBackend(missing.path.string(), false, reason, true);
    REQUIRE(created != nullptr);
    CHECK(dynamic_cast<storage::SimhTapeBackend*>(created.get()) != nullptr);
    CHECK(std::filesystem::is_regular_file(missing.path));
    CHECK(std::filesystem::file_size(missing.path) == 0);

    TapFile missingReadOnly;
    CHECK(storage::openTapeBackend(missingReadOnly.path.string(), true, reason) == nullptr);
    CHECK_FALSE(std::filesystem::exists(missingReadOnly.path));
}

TEST_CASE("SIMH initialization and inspection use backend primitives")
{
    TapFile file;
    std::string reason;
    REQUIRE(storage::initializeTape(file.path.string(), "TAP123", "REALOWNER", reason));

    auto tape = storage::openTapeBackend(file.path.string(), false, reason);
    REQUIRE(tape != nullptr);
    tape->load();
    CHECK(tape->volumeId() == "TAP123");
    int spaced = 0;
    REQUIRE(tape->spaceRecords(1, spaced) == storage::TapeResult::Ok);
    const storage::TapePosition before = tape->readPosition();

    auto catalog = storage::inspectTape(*tape, reason);
    REQUIRE(catalog != nullptr);
    CHECK(catalog->volume.volumeId == "TAP123");
    CHECK(catalog->volume.ownerId == "REALOWNER");
    REQUIRE(catalog->files.size() == 2);
    CHECK(catalog->files[0].kind == "label");
    CHECK(catalog->files[0].blockCount == 1);
    CHECK(catalog->files[1].blockCount == 0);
    CHECK(tape->readPosition().toString() == before.toString());
}

TEST_CASE("SIMH writes reach the file at once, before any unload")
{
    TapFile file;
    std::string reason;
    auto tape = storage::SimhTapeBackend::open(file.path.string(), false, reason, true);
    REQUIRE(tape != nullptr);
    tape->load();
    const uint8_t block[] = {7, 8, 9};
    REQUIRE(tape->writeBlock(block, 0, 3) == storage::TapeResult::Ok);
    REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);

    // A second view of the file, opened while the writer is still mounted
    // (as after a host crash), already sees the block and the mark.
    auto view = storage::SimhTapeBackend::open(file.path.string(), true, reason);
    REQUIRE_MESSAGE(view != nullptr, reason);
    view->load();
    std::vector<uint8_t> data;
    CHECK(view->readBlock(data) == storage::TapeResult::Ok);
    CHECK(data == std::vector<uint8_t>{7, 8, 9});
    CHECK(view->readBlock(data) == storage::TapeResult::TapeMark);
    CHECK(view->readBlock(data) == storage::TapeResult::EndOfData);
}

TEST_CASE("SIMH images without the pad byte, with gaps and with an end-of-medium marker are read")
{
    SUBCASE("an unpadded image is walked without the pad and written back the same way")
    {
        TapFile file;
        std::vector<uint8_t> image;
        simhRecord(image, {1, 2, 3}, false);
        le32(image, 0);
        file.write(image);
        std::string reason;
        auto tape = storage::SimhTapeBackend::open(file.path.string(), false, reason);
        REQUIRE_MESSAGE(tape != nullptr, reason);
        CHECK(tape->framing() == storage::SimhTapeBackend::Framing::SimhUnpadded);
        tape->load();
        std::vector<uint8_t> data;
        CHECK(tape->readBlock(data) == storage::TapeResult::Ok);
        CHECK(data == std::vector<uint8_t>{1, 2, 3});
        CHECK(tape->readBlock(data) == storage::TapeResult::TapeMark);
        const uint8_t one[] = {5};
        REQUIRE(tape->writeBlock(one, 0, 1) == storage::TapeResult::Ok);
        simhRecord(image, {5}, false);
        CHECK(file.bytes() == image);
    }

    SUBCASE("end of medium is the logical end; what follows it is ignored and overwritten")
    {
        TapFile file;
        std::vector<uint8_t> image;
        simhRecord(image, {0xAA, 0xBB});
        const std::size_t end = image.size();
        le32(image, 0xFFFFFFFFU);
        image.insert(image.end(), {'j', 'u', 'n', 'k'});
        file.write(image);
        std::string reason;
        auto tape = storage::SimhTapeBackend::open(file.path.string(), false, reason);
        REQUIRE_MESSAGE(tape != nullptr, reason);
        tape->load();
        std::vector<uint8_t> data;
        CHECK(tape->readBlock(data) == storage::TapeResult::Ok);
        CHECK(tape->readBlock(data) == storage::TapeResult::EndOfData);
        REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
        image.resize(end);
        le32(image, 0);
        CHECK(file.bytes() == image);
    }

    SUBCASE("erase gaps and half gaps are skipped")
    {
        TapFile file;
        // A half gap (FFFEFFFF) is half a marker long: the next marker, here
        // a full erase gap, begins two bytes on.
        std::vector<uint8_t> image = {0xFF, 0xFF, 0xFE, 0xFF, 0xFF, 0xFF};
        le32(image, 0xFFFFFFFEU);
        simhRecord(image, {0x42});
        le32(image, 0);
        file.write(image);
        std::string reason;
        auto tape = storage::SimhTapeBackend::open(file.path.string(), true, reason);
        REQUIRE_MESSAGE(tape != nullptr, reason);
        tape->load();
        std::vector<uint8_t> data;
        CHECK(tape->readBlock(data) == storage::TapeResult::Ok);
        CHECK(data == std::vector<uint8_t>{0x42});
        CHECK(tape->readBlock(data) == storage::TapeResult::TapeMark);
        CHECK(tape->readBlock(data) == storage::TapeResult::EndOfData);
    }
}

TEST_CASE("a SIMH record with the error flag reaches the guest as a data check on the bad block")
{
    TapFile file;
    std::vector<uint8_t> image;
    simhRecord(image, {0x11, 0x22}, true, 0x80000000U);
    simhRecord(image, {0x33});
    le32(image, 0);
    file.write(image);

    std::string reason;
    auto medium = storage::SimhTapeBackend::open(file.path.string(), true, reason);
    REQUIRE_MESSAGE(medium != nullptr, reason);
    TapeDrive drive;
    drive.tape.load(std::move(medium));

    const int completion = drive.issue(devices::TapeIob::kCommandReadData, 0, 0x100);
    // Completion 4 (error), not 5 (the tape-mark class).
    CHECK(completion == 0x44);
    CHECK(drive.mic() == devices::TapeIob::kMicDataCheck);
    const storage::TapePosition at = drive.tape.medium()->readPosition();
    CHECK(at.fileNumber == 0);
    CHECK(at.blockNumber == 0);
    CHECK(at.beginningOfTape);
}

// The data-check tail is not recovered (see TapeIob::kMicDataCheck): pin the
// literal halfwords the guest sees today, so a change to them is deliberate.
TEST_CASE("a tape data check posts completion 44, MIC 000A at iob+1E and leaves iob+1C alone")
{
    TapFile file;
    std::vector<uint8_t> image;
    simhRecord(image, {0x11, 0x22}, true, 0x80000000U);
    le32(image, 0);
    file.write(image);
    std::string reason;
    auto medium = storage::SimhTapeBackend::open(file.path.string(), true, reason);
    REQUIRE_MESSAGE(medium != nullptr, reason);

    TapeDrive flagged;
    flagged.tape.load(std::move(medium));
    CHECK(flagged.issue(devices::TapeIob::kCommandReadData, 0, 0x100) == 0x44);
    CHECK(flagged.mic() == 0x000A);
    CHECK(flagged.state.readHalf(TapeDrive::kIob + devices::TapeIob::kOffMicSource) == 0x0000);

    TapeDrive host;
    host.tape.load(std::make_unique<FailingTape>());
    CHECK(host.issue(devices::TapeIob::kCommandReadData, 0, 0x100) == 0x44);
    CHECK(host.mic() == 0x000A);
    CHECK(host.state.readHalf(TapeDrive::kIob + devices::TapeIob::kOffMicSource) == 0x0000);
}

TEST_CASE("AWSTAPE images are chosen by name, written and read")
{
    TapFile file(".aws");
    std::string reason;
    CHECK(storage::openTapeBackend(file.path.string(), false, reason) == nullptr);
    auto tape = storage::openTapeBackend(file.path.string(), false, reason, true);
    REQUIRE_MESSAGE(tape != nullptr, reason);
    auto* aws = dynamic_cast<storage::SimhTapeBackend*>(tape.get());
    REQUIRE(aws != nullptr);
    CHECK(aws->framing() == storage::SimhTapeBackend::Framing::Aws);
    tape->load();
    const uint8_t abc[] = {'a', 'b', 'c'};
    const uint8_t de[] = {'d', 'e'};
    REQUIRE(tape->writeBlock(abc, 0, 3) == storage::TapeResult::Ok);
    REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
    REQUIRE(tape->writeBlock(de, 0, 2) == storage::TapeResult::Ok);
    REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);

    std::vector<uint8_t> expected;
    awsHeader(expected, 3, 0, 0xA0);
    expected.insert(expected.end(), abc, abc + 3);
    awsHeader(expected, 0, 3, 0x40);
    awsHeader(expected, 2, 0, 0xA0);
    expected.insert(expected.end(), de, de + 2);
    awsHeader(expected, 0, 2, 0x40);
    CHECK(file.bytes() == expected);

    // Overwrite from the second file on: truncated at the head, appended.
    tape->rewind();
    int spaced = 0;
    REQUIRE(tape->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    const uint8_t z[] = {'z'};
    REQUIRE(tape->writeBlock(z, 0, 1) == storage::TapeResult::Ok);
    expected.resize(6 + 3 + 6);
    awsHeader(expected, 1, 0, 0xA0);
    expected.push_back('z');
    CHECK(file.bytes() == expected);
    tape.reset();

    // A record split over two chunks is read whole.
    std::vector<uint8_t> chunked;
    awsHeader(chunked, 2, 0, 0x80);
    chunked.insert(chunked.end(), {'x', 'y'});
    awsHeader(chunked, 1, 2, 0x20);
    chunked.push_back('w');
    awsHeader(chunked, 0, 1, 0x40);
    file.write(chunked);
    auto reopened = storage::openTapeBackend(file.path.string(), true, reason);
    REQUIRE_MESSAGE(reopened != nullptr, reason);
    reopened->load();
    std::vector<uint8_t> data;
    CHECK(reopened->readBlock(data) == storage::TapeResult::Ok);
    CHECK(data == std::vector<uint8_t>{'x', 'y', 'w'});
    CHECK(reopened->readBlock(data) == storage::TapeResult::TapeMark);
    CHECK(reopened->readBlock(data) == storage::TapeResult::EndOfData);

    // A chain that does not close is refused.
    chunked.resize(8);
    file.write(chunked);
    CHECK(storage::openTapeBackend(file.path.string(), true, reason) == nullptr);
    CHECK(reason.find("never closed") != std::string::npos);
}

TEST_CASE("media the host will not write is mounted write-protected")
{
    SUBCASE("a SIMH file")
    {
        TapFile file;
        file.write({});
        std::filesystem::permissions(file.path, std::filesystem::perms::owner_read | std::filesystem::perms::group_read);
        if (hostCanWrite(file.path)) return;  // an administrator ignores the permission bits
        std::string reason;
        auto medium = storage::openTapeBackend(file.path.string(), false, reason);
        REQUIRE_MESSAGE(medium != nullptr, reason);
        CHECK(medium->readOnly());
        CHECK(medium->mountNote().find("read-only") != std::string::npos);

        TapeDrive drive;
        drive.tape.load(std::move(medium));
        CHECK(drive.issue(devices::TapeIob::kCommandWriteData, 0, 4) == 0x44);
        CHECK(drive.mic() == devices::TapeIob::kMicWriteProtected);
    }

    SUBCASE("a tape folder")
    {
        TapeFolder folder;
        namespace fs = std::filesystem;
        fs::permissions(folder.path, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                        fs::perm_options::remove);
        const bool writable = hostCanWrite(folder.path);
        std::string reason;
        auto medium = writable ? nullptr : storage::openTapeBackend(folder.path.string(), false, reason);
        fs::permissions(folder.path, fs::perms::owner_write, fs::perm_options::add);
        if (writable) return;
        REQUIRE_MESSAGE(medium != nullptr, reason);
        CHECK(medium->readOnly());
        CHECK(medium->mountNote().find("read-only") != std::string::npos);
    }
}

TEST_CASE("host I/O failures and unexpected write answers complete the IOB with an error")
{
    TapeDrive drive;
    auto failing = std::make_unique<FailingTape>();
    FailingTape* backend = failing.get();
    drive.tape.load(std::move(failing));

    // A read that throws is answered, not propagated.
    CHECK(drive.issue(devices::TapeIob::kCommandReadData, 0, 0x100) == 0x44);
    CHECK(drive.state.readByte(TapeDrive::kIob + devices::VirtualTape::kOffDeviceStatus) ==
          devices::VirtualTape::kNotInThisConfiguration);

    // A write the backend does not complete is not reported as success.
    for (auto answer : {storage::TapeResult::InvalidArgument, storage::TapeResult::TapeMark,
                        storage::TapeResult::EndOfData, storage::TapeResult::RecordError}) {
        INFO(storage::tapeResultName(answer));
        backend->writeAnswer = answer;
        CHECK(drive.issue(devices::TapeIob::kCommandWriteData, 0, 4) == 0x44);
    }
    CHECK(drive.tape.writesIssued() == 0);

    // An unload whose flush fails is answered and keeps the cartridge.
    backend->failUnload = true;
    CHECK(drive.issue(devices::TapeIob::kCommandUnload, 0, 0) == 0x44);
    CHECK(drive.tape.medium() == backend);
    backend->failUnload = false;
}

TEST_CASE("folder tape writes are flushed when the backend is destroyed")
{
    TapeFolder tape;
    std::string reason;
    {
        auto writable = storage::FolderTapeBackend::open(tape.path.string(), false, reason);
        REQUIRE(writable != nullptr);
        writable->load();
        int spaced = 0;
        REQUIRE(writable->spaceFiles(1, spaced) == storage::TapeResult::Ok);
        const uint8_t block[] = {1, 2, 3, 4};
        REQUIRE(writable->writeBlock(block, 0, 4) == storage::TapeResult::Ok);
        REQUIRE(writable->writeTapeMark() == storage::TapeResult::Ok);
        // No unload: teardown alone must keep the block.
    }
    auto medium = tape.open(reason);
    REQUIRE_MESSAGE(medium != nullptr, reason);
    medium->load();
    int spaced = 0;
    REQUIRE(medium->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    std::vector<uint8_t> data;
    CHECK(medium->readBlock(data) == storage::TapeResult::Ok);
    CHECK(data == std::vector<uint8_t>{1, 2, 3, 4});
}

TEST_CASE("folder tape flush replaces only the blobs its manifest named")
{
    namespace fs = std::filesystem;
    TapeFolder tape;
    {
        std::ofstream(tape.path / "notes.dat") << "operator notes";
        std::ofstream(tape.path / "readme.txt") << "keep me";
    }
    const auto before = tape.manifest();
    const std::string labelBlob = before["files"][0]["blob"].get<std::string>();
    const std::string dataBlob = before["files"][1]["blob"].get<std::string>();

    std::string reason;
    auto writable = storage::FolderTapeBackend::open(tape.path.string(), false, reason);
    REQUIRE(writable != nullptr);
    writable->load();
    int spaced = 0;
    REQUIRE(writable->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    const uint8_t block[] = {9, 9};
    REQUIRE(writable->writeBlock(block, 0, 2) == storage::TapeResult::Ok);
    REQUIRE(writable->writeTapeMark() == storage::TapeResult::Ok);
    writable->unload();

    CHECK(fs::exists(tape.path / "notes.dat"));
    CHECK(fs::exists(tape.path / "readme.txt"));
    const auto after = tape.manifest();
    REQUIRE(after["files"].size() == 2);
    // The untouched VOL1 file keeps its blob; the rewritten file gets a new
    // one, and the blob only the old manifest named is gone.
    CHECK(after["files"][0]["blob"].get<std::string>() == labelBlob);
    const std::string newBlob = after["files"][1]["blob"].get<std::string>();
    CHECK(newBlob != dataBlob);
    CHECK(fs::exists(tape.path / newBlob));
    CHECK_FALSE(fs::exists(tape.path / dataBlob));
    for (const auto& entry : fs::directory_iterator(tape.path))
        CHECK(entry.path().filename().string().find(".tmp") == std::string::npos);
    CHECK(tape.open(reason) != nullptr);
}

TEST_CASE("a folder tape whose last file has no closing mark round-trips exactly")
{
    TapeFolder tape;
    std::string reason;
    auto writable = storage::FolderTapeBackend::open(tape.path.string(), false, reason);
    REQUIRE(writable != nullptr);
    writable->load();
    int spaced = 0;
    REQUIRE(writable->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    const uint8_t one[] = {1};
    const uint8_t two[] = {2, 2};
    REQUIRE(writable->writeBlock(one, 0, 1) == storage::TapeResult::Ok);
    REQUIRE(writable->writeBlock(two, 0, 2) == storage::TapeResult::Ok);
    const std::string written = writable->readPosition().toString();
    writable->unload();

    auto m = tape.manifest();
    REQUIRE(m["files"].size() == 2);
    CHECK(m["files"][1]["closed"] == false);
    CHECK_FALSE(m["files"][0].contains("closed"));

    auto medium = tape.open(reason);
    REQUIRE_MESSAGE(medium != nullptr, reason);
    medium->load();
    REQUIRE(medium->spaceFiles(1, spaced) == storage::TapeResult::Ok);
    std::vector<uint8_t> data;
    CHECK(medium->readBlock(data) == storage::TapeResult::Ok);
    CHECK(medium->readBlock(data) == storage::TapeResult::Ok);
    CHECK(medium->readPosition().toString() == written);
    CHECK(medium->readBlock(data) == storage::TapeResult::EndOfData);

    // Only the last file may be open.
    m["files"][0]["closed"] = false;
    m["files"][1].erase("closed");
    tape.manifest(m);
    CHECK(tape.open(reason) == nullptr);
    CHECK(reason.find("marked open") != std::string::npos);
}

TEST_CASE("folder tape manifests are bounded and confined to the folder")
{
    SUBCASE("a block count beyond int is refused")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["files"][0]["blockCount"] = 4294967297LL;
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("blockCount is out of range") != std::string::npos);
    }

    SUBCASE("a block count the blob cannot hold is refused before allocation")
    {
        TapeFolder tape;
        auto m = tape.manifest();
        m["files"][1]["blockLength"] = 1;
        m["files"][1].erase("blockLengths");
        m["files"][1]["blockCount"] = 2000000000;
        tape.manifest(m);
        std::string reason;
        CHECK(tape.open(reason) == nullptr);
        CHECK(reason.find("declares 2000000000 block(s) in a 0-byte blob") != std::string::npos);
    }

    SUBCASE("a colon in a blob path is refused")
    {
        for (const char* blob : {"C:0002.dat", "0002.dat:stream", "sub/a:b.dat"}) {
            TapeFolder tape;
            auto m = tape.manifest();
            m["files"][1]["blob"] = blob;
            tape.manifest(m);
            std::string reason;
            INFO(blob);
            CHECK(tape.open(reason) == nullptr);
            CHECK(reason.find("unsafe blob path") != std::string::npos);
        }
    }

    SUBCASE("a symbolic link in any component of a blob path is refused")
    {
        namespace fs = std::filesystem;
        TapeFolder tape;
        const fs::path outside = tape.path.string() + "-outside";
        fs::create_directories(outside);
        fs::copy_file(tape.path / "0002.dat", outside / "0002.dat");
        std::error_code ec;
        fs::create_directory_symlink(outside, tape.path / "linked", ec);
        if (!ec) {
            auto m = tape.manifest();
            m["files"][1]["blob"] = "linked/0002.dat";
            tape.manifest(m);
            std::string reason;
            CHECK(tape.open(reason) == nullptr);
            CHECK(reason.find("not a regular file") != std::string::npos);
        }
        fs::remove_all(outside, ec);
    }
}

namespace {

// A standard-labeled tape with one dataset, DISCFILE, holding one data block
// "DATA": VOL1 | mark | HDR1 HDR2 UHL1 UHL2 | mark | data | mark | ...
void writeDiscfile(const TapeFolder& tape)
{
    std::string reason;
    auto back = storage::FolderTapeBackend::open(tape.path.string(), false, reason);
    REQUIRE_MESSAGE(back != nullptr, reason);
    back->load();
    std::vector<uint8_t> vol1;
    REQUIRE(back->readBlock(vol1) == storage::TapeResult::Ok);
    const uint8_t ids[4][4] = {
        {0xC8, 0xC4, 0xD9, 0xF1}, {0xC8, 0xC4, 0xD9, 0xF2}, {0xE4, 0xC8, 0xD3, 0xF1}, {0xE4, 0xC8, 0xD3, 0xF2}};
    const uint8_t discfile[] = {0xC4, 0xC9, 0xE2, 0xC3, 0xC6, 0xC9, 0xD3, 0xC5};
    for (const auto& id : ids) {
        std::vector<uint8_t> label(80, 0x40);
        std::copy(std::begin(id), std::end(id), label.begin());
        if (id[3] == 0xF1 && id[0] == 0xC8) std::copy(std::begin(discfile), std::end(discfile), label.begin() + 4);
        REQUIRE(back->writeBlock(label.data(), 0, 80) == storage::TapeResult::Ok);
    }
    REQUIRE(back->writeTapeMark() == storage::TapeResult::Ok);
    const uint8_t data[] = {'D', 'A', 'T', 'A'};
    REQUIRE(back->writeBlock(data, 0, 4) == storage::TapeResult::Ok);
    REQUIRE(back->writeTapeMark() == storage::TapeResult::Ok);
    REQUIRE(back->writeTapeMark() == storage::TapeResult::Ok);
    back->unload();
}

void putDiscfileKey(TapeDrive& drive)
{
    const uint8_t discfile[] = {0xC4, 0xC9, 0xE2, 0xC3, 0xC6, 0xC9, 0xD3, 0xC5};
    for (int i = 0; i < 17; i++)
        drive.state.writeByte(TapeDrive::kBuffer + i, i < 8 ? discfile[i] : 0x40);
}

}  // namespace

// The tape I/O code's arms for 13 and 16 (the tape find) never
// read iob+0x0B.  R5's #CATM issues BLDLIBR's open as 01/00, 02/00, 13/00,
// 16/00; 7.5's as 01/00, 02/03, 13/03, 16/03.  Both must reach the data.
TEST_CASE("command 13 ignores the modifier: 13/00 rewinds and returns VOL1 like 13/03")
{
    for (int modifier : {0x00, 0x03, 0x01, 0xFF}) {
        INFO("modifier " << modifier);
        TapeFolder tape;
        writeDiscfile(tape);
        std::string reason;
        auto medium = tape.open(reason);
        REQUIRE(medium != nullptr);
        TapeDrive drive;
        drive.tape.load(std::move(medium));
        int spaced = 0;
        REQUIRE(drive.tape.medium()->spaceFiles(2, spaced) == storage::TapeResult::Ok);

        CHECK(drive.issue(devices::TapeIob::kCommandReadVolumeLabels, modifier, 0x370) == 0x40);
        CHECK(drive.state.readByte(TapeDrive::kBuffer) == 0xE5);
        CHECK(drive.state.readByte(TapeDrive::kBuffer + 3) == 0xF1);
        const storage::TapePosition at = drive.tape.medium()->readPosition();
        CHECK(at.fileNumber == 0);
        CHECK(at.blockNumber == 1);
    }
}

TEST_CASE("command 13 still refuses a work area other than 880 bytes")
{
    TapeFolder tape;
    std::string reason;
    TapeDrive drive;
    drive.tape.load(tape.open(reason));
    CHECK(drive.issue(devices::TapeIob::kCommandReadVolumeLabels, 0, 0x36F) == 0x44);
}

TEST_CASE("R5's BLDLIBR open (01/00, 02/00, 13/00, 16/00) finds the dataset and reads its data")
{
    for (int modifier : {0x00, 0x03}) {
        INFO("modifier " << modifier);
        TapeFolder tape;
        writeDiscfile(tape);
        std::string reason;
        TapeDrive drive;
        drive.tape.load(tape.open(reason));

        CHECK(drive.issue(devices::TapeIob::kCommandActivate, 0, 0x370) == 0x40);
        CHECK(drive.issue(devices::TapeIob::kCommandSetSession, modifier, 0x370) == 0x40);
        CHECK(drive.issue(devices::TapeIob::kCommandReadVolumeLabels, modifier, 0x370) == 0x40);
        putDiscfileKey(drive);
        CHECK(drive.issue(devices::TapeIob::kCommandFindDataSet, modifier, 0x1E0) == 0x40);
        CHECK(drive.state.readHalf(TapeDrive::kIob + devices::TapeIob::kOffReturnedLength) == 320);
        CHECK(drive.state.readByte(TapeDrive::kBuffer) == 0xC8);
        CHECK(drive.issue(devices::TapeIob::kCommandReadDataAlt, 0, 0x1000) == 0x40);
        CHECK(drive.state.readByte(TapeDrive::kBuffer) == 'D');
        CHECK(drive.state.readByte(TapeDrive::kBuffer + 3) == 'A');
    }
}

TEST_CASE("commands that read the modifier still refuse values their arms reject")
{
    TapeFolder tape;
    std::string reason;
    TapeDrive drive;
    drive.tape.load(tape.open(reason));
    // 02 takes 00, 01 or 03; 10 only 10.
    CHECK(drive.issue(devices::TapeIob::kCommandSetSession, 0x02, 0x370) == 0x44);
    CHECK(drive.issue(devices::TapeIob::kCommandControl, 0x00, 0x370) == 0x44);
    CHECK(drive.issue(devices::TapeIob::kCommandControl, devices::TapeIob::kControlModifier, 0x370) == 0x40);
}
