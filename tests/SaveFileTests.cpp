// OS/400 save files and the `savf` command, over save files the test builds
// itself: made-up names, serial and disk content.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "Gui/Model/ImportReview.h"
#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/ByteOrder.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"
#include "Storage/M36Object.h"
#include "Storage/SaveFile.h"
#include "Storage/WorkStationConfiguration.h"

using namespace sim36;
using namespace sim36::storage;
using WSC = WorkStationConfiguration;
namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;

struct Scratch {
    fs::path path;
    Scratch() : path(host::HostFile::temporaryDirectory() / ("sim36-savf-test-" + host::HostFile::randomHex(12)))
    {
        fs::create_directories(path);
    }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    std::string file(const std::string& name) const { return (path / name).u8string(); }
    std::size_t count() const
    {
        return static_cast<std::size_t>(std::distance(fs::directory_iterator(path), fs::directory_iterator()));
    }
};

class Io final : public host::OperatorIo {
public:
    Io() { use(this); }
    ~Io() override { use(nullptr); }
    void write(std::string_view t) override { text += t; }
    bool interactive() const override { return present; }
    std::optional<std::string> ask(const std::string&) override { return std::nullopt; }
    bool confirm(const std::string& q) override
    {
        questions.push_back(q);
        return answer;
    }
    void taskAdvanced(const host::TaskProgress& p) override
    {
        last = p;
        if (cancelInTask) cancellation().cancel();
    }
    void taskEnded(host::TaskEnd end, const host::TaskFailure&) override { ended = end; }

    std::string text;
    std::vector<std::string> questions;
    bool present = true;
    bool answer = true;
    bool cancelInTask = false;
    host::TaskProgress last;
    std::optional<host::TaskEnd> ended;
};

std::string readFile(const std::string& path)
{
    std::ifstream in(fs::u8path(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeFile(const std::string& path, const std::string& text)
{
    std::ofstream(fs::u8path(path), std::ios::binary) << text;
}

void put(Bytes& b, std::size_t at, const std::string& s, std::size_t width)
{
    const auto e = Ebcdic::fromAscii(s, Ebcdic::CodePage::Cp037);
    std::fill_n(b.begin() + static_cast<std::ptrdiff_t>(at), width, uint8_t{0x40});
    std::copy(e.begin(), e.end(), b.begin() + static_cast<std::ptrdiff_t>(at));
}

void put64(Bytes& b, std::size_t at, uint64_t v)
{
    putBe32(b.data() + at, static_cast<uint32_t>(v >> 32));
    putBe32(b.data() + at + 4, static_cast<uint32_t>(v));
}

// ---- a machine

struct Machine {
    std::string name = "TESTM36";
    int segments = 1;
    long long sectors = 32760;
    bool swapSegments = false;
    bool configuration = true;
    // Device names by record.
    std::vector<std::string> controllers = {"*DEV", "*DEV"};
    std::vector<std::pair<int, std::string>> devices = {{0, "TSTDSP1"}, {1, "TSTPRT1"}, {2, "TSTDSP2"}, {57, "SPARE"}};
    // SSP's table: ID, class, whether it identified itself, unit address.  A
    // name says nothing: TSTPRT1 is a display and TSTDSP2 a printer.
    struct Station {
        std::string id;
        uint8_t kind;
        bool identified;
        uint8_t unit;
    };
    std::vector<Station> ssp = {{"W1", 0xC0, true, 0x00}, {"W2", 0xC0, true, 0x01},  {"P1", 0xE1, false, 0x02},
                                {"W3", 0xC0, false, 0x05}, {"P2", 0xEB, true, 0x11}, {"W4", 0xC0, true, 0x12}};
};

constexpr long long kSegmentData = 0x800000;

Bytes diskOf(const Machine& m)
{
    Bytes d(static_cast<std::size_t>(m.sectors) * 256);
    // A mark in every 100th sector shows a sector out of place.
    for (std::size_t s = 0; s < d.size() / 256; s += 100) putBe32(d.data() + s * 256 + 32, static_cast<uint32_t>(s + 1));
    if (m.ssp.empty()) return d;
    auto sector = [&](long long n) { return d.data() + n * 256; };
    std::fill_n(sector(WSC::kPointerRecordSector), 1024, uint8_t{0});
    putBe24(sector(WSC::kPointerRecordSector) + WSC::kOffConfigurationRecord, 8231);
    const auto library = Ebcdic::fromAscii("#CNFGLIB");
    std::copy(library.begin(), library.end(), sector(8230) + WSC::kOffLibraryName);
    putBe24(sector(8230) + WSC::kOffTableOffset, 4);
    std::fill_n(sector(8234), 64, uint8_t{0x40});
    std::size_t slot = 1;
    for (const Machine::Station& s : m.ssp) {
        uint8_t* r = sector(8234) + 64 * slot++;
        const auto id = Ebcdic::fromAscii(s.id);
        r[0] = 0x31;
        r[1] = id[0];
        r[2] = id[1];
        r[3] = s.kind;
        r[4] = 0xC0;
        r[5] = s.unit;
        r[0x14] = s.identified ? 0x80 : 0;
    }
    return d;
}

// ---- a save file

Bytes low(const Bytes& data, std::size_t from)
{
    Bytes out;
    for (std::size_t i = from; i < data.size();) {
        std::size_t run = 1;
        while (run < 63 && i + run < data.size() && data[i + run] == data[i]) ++run;
        if (run > 2) {
            out.push_back(static_cast<uint8_t>((data[i] == 0x40 ? 0x80 : 0xC0) | run));
            if (data[i] != 0x40) out.push_back(data[i]);
        } else {
            run = std::min<std::size_t>(40, data.size() - i);
            out.push_back(static_cast<uint8_t>(run));
            out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(i),
                       data.begin() + static_cast<std::ptrdiff_t>(i + run));
        }
        i += run;
    }
    return out;
}

// Blocks of *HIGH data, one after 100000 bytes: the byte before again, or a
// literal.
Bytes high(const Bytes& data, std::size_t from)
{
    Bytes out;
    std::size_t i = from;
    while (i < data.size()) {
        Bytes block(12);
        unsigned accumulator = 0;
        int held = 0;
        auto bits = [&](unsigned v, int n) {
            for (int b = n - 1; b >= 0; --b) {
                accumulator = (accumulator << 1) | ((v >> b) & 1u);
                if (++held == 8) {
                    block.push_back(static_cast<uint8_t>(accumulator));
                    accumulator = 0;
                    held = 0;
                }
            }
        };
        const std::size_t end = std::min(data.size(), i + 100000);
        while (i < end) {
            std::size_t run = 0;
            while (i > from && run < 127 && i + run < end && data[i + run] == data[i - 1]) ++run;
            if (run >= 64) {   // width 6: five zeros, a one, and six bits
                bits(1, 1);
                bits(1, 6);
                bits(static_cast<unsigned>(run - 64), 6);
                if (i % 2 == 0) bits(0x80 | 1, 8);   // a 7-bit distance of 1
                else bits(1, 12);                    // an 11-bit one
                i += run;
            } else {
                bits(data[i++], 9);
            }
        }
        bits(1, 1);
        bits(1, 7);
        bits(127, 7);
        while (held != 0) bits(0, 1);
        const std::size_t head = out.size();
        out.resize(head + 14);
        const uint8_t eyecatcher[] = {0xD3, 0xC4, 0x6D, 0xD3, 0xE9, 0xF1};
        std::copy(std::begin(eyecatcher), std::end(eyecatcher), out.begin() + static_cast<std::ptrdiff_t>(head));
        putBe32(out.data() + head + 6, 100000);
        putBe32(out.data() + head + 10, static_cast<uint32_t>(block.size()));
        out.insert(out.end(), block.begin(), block.end());
    }
    return out;
}

class Save {
public:
    SaveCompression compression = SaveCompression::None;
    std::string library = "TESTLIB";

    Save() : stream_(4096) {}

    void add(const std::string& name, uint16_t type, const std::vector<Bytes>& segments, const std::vector<uint64_t>& ids)
    {
        std::size_t total = 4096;
        for (const Bytes& s : segments) total += s.size();
        Bytes o(4096);
        o.reserve(total);
        const uint32_t table = 0x400;
        putBe32(o.data(), 0xFFFFFFFFu);
        put(o, 0x04, name, 10);
        put(o, 0x0E, "", 20);
        putBe16(o.data() + 0x22, type);
        putBe32(o.data() + 0x44, 4096);
        putBe16(o.data() + 0x54, 0x36);
        putBe32(o.data() + 0x64, static_cast<uint32_t>(segments.size()));
        putBe32(o.data() + 0xCC, static_cast<uint32_t>(total / 512));
        putBe32(o.data() + 0xD4, static_cast<uint32_t>((total - 4096) / 512));
        put64(o, 0x108, 0x8020000000000000ull + table + 4096);
        for (std::size_t i = 0; i < segments.size(); ++i) {
            putBe32(o.data() + table + i * 16, static_cast<uint32_t>(segments[i].size()));
            putBe32(o.data() + table + i * 16 + 4, static_cast<uint32_t>(segments[i].size()));
            put64(o, table + i * 16 + 8, ids[i] << 24);
        }
        for (const Bytes& s : segments) o.insert(o.end(), s.begin(), s.end());
        if (compression != SaveCompression::None) {
            const Bytes packed = compression == SaveCompression::High ? high(o, 512) : low(o, 512);
            o.resize(512);
            o.insert(o.end(), packed.begin(), packed.end());
            o.resize((o.size() + 1023) / 512 * 512);   // zeros end the records
        }
        putBe32(o.data() + 0x48, static_cast<uint32_t>(o.size() / 512 - 1));
        objects_.push_back({name, type});
        items_.push_back(std::move(o));
    }

    void add(const Machine& m)
    {
        const uint64_t base = 0x1122334455ull;
        std::vector<uint64_t> ids = {base};
        for (int i = 0; i < m.segments; ++i) ids.push_back(base + 0x1111 * static_cast<uint64_t>(7 - i));
        ids.push_back(base + 1);
        std::vector<Bytes> segments = {Bytes(0x20000)};
        for (int i = 0; i < m.segments; ++i) put64(segments[0], 0x100C0 + 8 * static_cast<std::size_t>(i), (ids[static_cast<std::size_t>(i) + 1] << 24) | 0x1000);
        putBe32(segments[0].data() + 0x110C0, static_cast<uint32_t>(m.sectors + 1));
        const Bytes disk = diskOf(m);
        for (int i = 0; i < m.segments; ++i) {
            Bytes s(0x1000 + kSegmentData, 0);
            const auto from = static_cast<long long>(i) * kSegmentData;
            const auto n = std::clamp<long long>(static_cast<long long>(disk.size()) - from, 0, kSegmentData);
            if (n > 0) std::copy_n(disk.begin() + from, n, s.begin() + 0x1000);
            segments.push_back(std::move(s));
        }
        if (m.swapSegments) {
            std::swap(segments[1], segments[2]);
            std::swap(ids[1], ids[2]);
        }
        Bytes trailer(0xA000);
        if (m.configuration) {
            putBe32(trailer.data() + 0xD8, 0xE0);
            putBe32(trailer.data() + 0xDC, 0x2BF0);
            for (std::size_t i = 0; i < m.controllers.size(); ++i) put(trailer, 0x130 + i * 16, m.controllers[i], 10);
            for (const auto& [record, name] : m.devices) put(trailer, 0x170 + static_cast<std::size_t>(record) * 0x30, name, 10);
        }
        segments.push_back(std::move(trailer));
        add(m.name, SaveFile::kTypeM36, segments, ids);
    }

    std::string write(const std::string& path, const std::function<void(Bytes&)>& change = {})
    {
        // The catalogue, then the objects.
        const SaveCompression chosen = compression;
        compression = SaveCompression::None;
        Bytes c(4096);
        const std::size_t length = 0x50 + 151 * objects_.size();
        const std::size_t at = c.size() - length;
        c[at] = 1;
        c[at + 1] = 0x36;
        put(c, at + 2, library, 30);
        putBe32(c.data() + at + 0x2A, static_cast<uint32_t>(objects_.size()));
        put(c, at + 0x34, "TST0001", 8);
        const auto objects = objects_;
        for (std::size_t i = 0; i < objects.size(); ++i) {
            put(c, at + 0x50 + 151 * i, objects[i].first, 30);
            putBe16(c.data() + at + 0x50 + 151 * i + 0x1E, objects[i].second);
            put(c, at + 0x50 + 151 * i + 0x20, "TESTOWN", 10);
        }
        std::vector<Bytes> items = std::move(items_);
        items_.clear();
        add("QSRDSSPC.1", SaveFile::kTypeCatalogue, {c}, {0});
        putBe32(items_.front().data() + 0x56, static_cast<uint32_t>(length));
        compression = chosen;

        Bytes s = std::move(stream_);
        for (const auto* list : {&items_, &items})
            for (const Bytes& i : *list) s.insert(s.end(), i.begin(), i.end());
        s.resize(s.size() + 512);
        if (change) change(s);

        Bytes head(512);
        for (std::size_t i = 0; i < 8; ++i) head[i] = static_cast<uint8_t>(0x9D - i);
        putBe32(head.data() + 8, static_cast<uint32_t>(s.size() / 512));
        put(head, 0x10, "236 9402", 8);
        putBe32(head.data() + 0x30, 0x3600);
        putBe32(head.data() + 0x34, 4096);
        std::copy(head.begin(), head.end(), s.begin());
        std::ofstream out(fs::u8path(path), std::ios::binary);
        for (std::size_t i = 0; i < s.size() / 512; ++i) {
            const auto sum = SaveFile::checksum(static_cast<uint32_t>(i + 1), s.data() + i * 512, head.data());
            out.write(reinterpret_cast<const char*>(s.data() + i * 512), 512);
            out.write(reinterpret_cast<const char*>(sum.data()), 16);
        }
        return path;
    }

private:
    Bytes stream_;
    std::vector<Bytes> items_;
    std::vector<std::pair<std::string, uint16_t>> objects_;
};

std::string saved(const Scratch& dir, const Machine& m, const std::string& name = "test.savf")
{
    Save s;
    s.add(m);
    return s.write(dir.file(name));
}

std::string text(const Bytes& b) { return {b.begin(), b.end()}; }

std::string problemOf(monitor::SimulatorSession& s, const std::string& file, const std::string& name = "TESTM36")
{
    try {
        s.inspectSaveFile(file, name);
    } catch (const monitor::MonitorError& e) {
        return e.failure().reason;
    }
    return {};
}

}  // namespace

TEST_CASE("savf: the record checksum")
{
    // Worked out with the research tool, not with this code.
    Bytes data(512), seed{1, 2, 3, 4, 5, 6, 7, 8};
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7 + i / 256);
    const auto sum = SaveFile::checksum(258, data.data(), seed.data());
    std::string hex;
    for (uint8_t b : sum) hex += fmt::format("{:02x}", b);
    CHECK(hex == "000001027e62992572b079c229f1b006");
}

TEST_CASE("savf list: the file, one machine, several and none")
{
    Scratch dir;
    Io io;
    monitor::SimulatorSession s;
    Save save;
    save.add("SOMEFILE", 0x1901, {Bytes(4096)}, {7});
    Machine a, b;
    b.name = "OTHER";
    b.sectors = 32768;
    save.add(a);
    save.add(b);
    const auto r = s.listSaveFile(save.write(dir.file("two.savf")));
    CHECK(r.system == "9402-236");
    CHECK(r.serial == "TST0001");
    CHECK(r.release == "V4R4");
    CHECK(r.savedAt.size() == 19);
    CHECK(r.objects == 3);
    REQUIRE(r.machines.size() == 2);
    CHECK(r.machines[0].name == "TESTM36");
    CHECK(r.machines[0].library == "TESTLIB");
    CHECK(r.machines[0].owner == "TESTOWN");
    CHECK(r.machines[0].diskBytes == 32760 * 256);
    CHECK(r.machines[0].problem.empty());
    CHECK(r.machines[1].problem == "a disk of 8388608 bytes is not supported");

    s.execute("savf list \"" + dir.file("two.savf") + "\"");
    CHECK(io.text.find("OTHER") != std::string::npos);

    Save none;
    none.add("SOMEFILE", 0x1901, {Bytes(4096)}, {7});
    const std::string path = none.write(dir.file("none.savf"));
    CHECK(s.listSaveFile(path).machines.empty());
    CHECK(problemOf(s, path) == "no Advanced/36 machine in this file");
    CHECK(problemOf(s, dir.file("two.savf"), "missing") == "no Advanced/36 machine MISSING");
}

TEST_CASE("savf: damaged, incomplete and foreign files are refused")
{
    Scratch dir;
    monitor::SimulatorSession s;
    const std::string path = saved(dir, Machine());
    const std::string good = readFile(path);

    writeFile(path, good.substr(0, good.size() / 528 / 2 * 528));
    CHECK(problemOf(s, path).find("the file is incomplete") == 0);
    std::string bad = good;
    bad[528 * 40 + 100] = static_cast<char>(bad[528 * 40 + 100] ^ 1);
    writeFile(path, bad);
    CHECK(problemOf(s, path) == "record 41 is damaged");
    writeFile(path, "not one");
    CHECK(problemOf(s, path) == "not a save file");
    writeFile(path, std::string(528 * 4, 'x'));
    CHECK(problemOf(s, path) == "not a save file");
    CHECK_FALSE(problemOf(s, dir.file("missing.savf")).empty());

    // Sound checksums around nonsense: every field that sizes something.
    // The machine's descriptor is after the header page and the catalogue.
    const std::size_t item = 4096 + 8192;
    for (const std::size_t field : {0x00, 0x44, 0x48, 0x64, 0xCC, 0x108, 0x10C, 0x170, 0x404, 0x408})
        for (const uint32_t value : {0u, 1u, 0x7FFFFFFFu, 0xFFFFFFFFu}) {
            Save save;
            save.add(Machine());
            save.write(path, [&](Bytes& b) { putBe32(b.data() + item + field, value); });
            CAPTURE(field);
            CAPTURE(value);
            try {
                s.inspectSaveFile(path, "TESTM36");
            } catch (const monitor::MonitorError&) {
            }
        }
}

TEST_CASE("savf: a disk that cannot be put together with certainty is refused")
{
    Scratch dir;
    monitor::SimulatorSession s;
    Machine m;
    m.segments = 2;
    m.sectors = 65530;
    CHECK(problemOf(s, saved(dir, m)).empty());
    m.swapSegments = true;
    CHECK(problemOf(s, saved(dir, m)) == "the order of the disk's segments cannot be confirmed");
    m.swapSegments = false;
    m.sectors = 32760;
    CHECK(problemOf(s, saved(dir, m)) == "the disk size does not match its 2 segments");
}

TEST_CASE("savf import: disk, configuration and session")
{
    Scratch dir;
    Io io;
    monitor::SimulatorSession s;
    Machine m;
    m.segments = 2;
    m.sectors = 65530;
    monitor::SaveFileImportRequest request;
    request.file = saved(dir, m);
    request.machine = "testm36";
    request.image = dir.file("new.img");
    const auto plan = s.planSaveFileImport(request.file, request.machine, request.image);
    CHECK(plan.problem.empty());
    CHECK_FALSE(plan.imageExists);
    CHECK_FALSE(plan.sessionReplaced);
    CHECK(dir.count() == 1);

    const auto result = s.importSaveFile(request);
    CHECK(io.questions.empty());
    CHECK(io.ended == host::TaskEnd::Succeeded);
    CHECK(io.last.done == io.last.total);
    CHECK(io.last.total == 65530LL * 256);
    CHECK((readFile(result.image) == text(diskOf(m))));
    CHECK(dir.count() == 3);

    const auto& d = s.definition();
    CHECK(fs::equivalent(fs::u8path(d.volumePath), fs::u8path(result.image)));
    // The default stations, with 0.1 a display and 0.2 and 1.1 printers.
    auto expected = configuration::EmulatorConfig::defaultStations();
    expected[1].changeRole("display");
    expected[1].listenPort = 2301;
    expected[2].changeRole("printer");
    expected[2].changeOutput("console", "");
    expected.push_back(expected[2]);
    expected.back().port = expected.back().address = 1;
    CHECK(d.stations == expected);
    CHECK(d.commLines.size() == configuration::EmulatorConfig().commLines.size());

    // The written file gives the same machine.
    monitor::SimulatorSession again;
    again.execute("do \"" + result.config + "\"");
    CHECK(again.definition().stations == d.stations);
    CHECK(again.definition().volumePath == d.volumePath);
}

TEST_CASE("savf import: stations of an unknown type keep the default")
{
    Scratch dir;
    monitor::SimulatorSession s;
    Machine m;
    SUBCASE("a disk without SSP") { m.ssp.clear(); }
    SUBCASE("nothing answered") { m.ssp = {{"W1", 0xC0, false, 0x00}, {"W2", 0xC0, false, 0x01}, {"W3", 0xC0, false, 0x02}}; }
    SUBCASE("a printer of another controller") { m.ssp = {{"P1", 0xE1, true, 0x82}, {"P2", 0xE1, true, 0x0A}}; }
    monitor::SaveFileImportRequest request;
    request.file = saved(dir, m);
    request.machine = m.name;
    request.image = dir.file("m.img");
    s.importSaveFile(request);
    CHECK(s.definition().stations == configuration::EmulatorConfig::defaultStations());
}

TEST_CASE("savf import: a device named PRT and a number is a printer where SSP recorded no type")
{
    Scratch dir;
    monitor::SimulatorSession s;
    Machine m;
    m.ssp = {{"W1", 0xC0, true, 0x00},  {"W2", 0xC0, false, 0x01}, {"W3", 0xC0, false, 0x02}, {"W4", 0xC0, true, 0x03},
             {"W5", 0xC0, false, 0x04}, {"W6", 0xC0, false, 0x05}, {"P1", 0xE1, false, 0x06}};
    m.devices = {{1, "DSP01"}, {2, "PRT01"}, {3, "PRT02"}, {4, "PRTACCT"}, {5, "PRT"}, {6, "DSP02"}, {7, "PRT03"},
                 {56 + 4, "PRT04"}};   // the last one is on controller 2
    const auto r = s.inspectSaveFile(saved(dir, m), m.name);
    const std::vector<std::string> types = {"console", "", "printer", "display", "", "", "printer", "", ""};
    REQUIRE(r.stations.size() == types.size());
    for (std::size_t i = 0; i < types.size(); ++i) {
        CAPTURE(r.stations[i].address);
        CHECK(r.stations[i].type == types[i]);
    }
    CHECK(r.printers == std::vector<std::string>{"0.2", "0.6"});

    monitor::SaveFileImportRequest request;
    request.file = dir.file("test.savf");
    request.machine = m.name;
    request.image = dir.file("m.img");
    s.importSaveFile(request);
    auto expected = configuration::EmulatorConfig::defaultStations();   // 0.1 is a printer there
    for (const std::size_t i : {2u, 6u}) {
        expected[i].changeRole("printer");
        expected[i].changeOutput("console", "");
    }
    CHECK(s.definition().stations == expected);
}

TEST_CASE("savf inspect and import: the output")
{
    Scratch dir;
    Io io;
    monitor::SimulatorSession s;
    Machine m;
    const std::string file = saved(dir, m);
    const std::string head = "machine TESTM36, disk 8386560 bytes\nstation  | device     | SSP | type\n";
    s.execute("savf inspect \"" + file + "\" testm36");
    CHECK(io.text == head +
          "0.0      | TSTDSP1    | W1  | console\n"
          "0.1      | TSTPRT1    | W2  | display\n"
          "0.2      | TSTDSP2    | P1  | printer\n"
          "0.5      | -          | W3  | -\n"
          "1.1      | -          | P2  | printer\n"
          "1.2      | -          | W4  | display\n"
          "2/0.1    | SPARE      | -   | -\n");
    io.text.clear();
    s.execute("savf import \"" + file + "\" testm36 \"" + dir.file("m.img") + "\"");
    const std::string imported = "imported: disk0, 8386560 bytes\nimported: printer 0.2\nimported: printer 1.1\n";
    CHECK(io.text.compare(0, imported.size(), imported) == 0);
    CHECK(io.text.find("m.sim\n", io.text.find("configuration saved to ")) == io.text.size() - 6);

    // Whole controllers mapped, whose old names say nothing; no printers.
    m.controllers = {"TSTCTL1", "TSTCTL2"};
    m.ssp = {{"W1", 0xC0, true, 0x00}};
    io.text.clear();
    s.execute("savf inspect \"" + saved(dir, m) + "\" testm36");
    CHECK(io.text == head + "0.0      | -          | W1  | console\n");
    io.text.clear();
    s.execute("savf import \"" + file + "\" testm36 \"" + dir.file("m.img") + "\" --yes");
    CHECK(io.text.find("imported: disk0, 8386560 bytes\n") != std::string::npos);
    CHECK(io.text.find("printer") == std::string::npos);

    // A layout that is not known names no devices.
    m.configuration = false;
    io.text.clear();
    s.execute("savf inspect \"" + saved(dir, m) + "\" testm36");
    CHECK(io.text == head + "0.0      | -          | W1  | console\n");
}

TEST_CASE("savf import: compressed machines")
{
    Scratch dir;
    Io io;
    monitor::SimulatorSession s;
    Machine m;
    for (const SaveCompression c : {SaveCompression::Low, SaveCompression::High}) {
        CAPTURE(saveCompressionName(c));
        Save save;
        save.compression = c;
        save.add(m);
        Machine second;
        second.name = "SECOND";
        save.add(second);
        monitor::SaveFileImportRequest request;
        request.file = save.write(dir.file("packed.savf"));
        CHECK(fs::file_size(fs::u8path(request.file)) < 8000000);
        request.machine = "SECOND";
        request.image = dir.file("packed.img");
        request.overwriteFiles = request.replaceSession = true;
        s.importSaveFile(request);
        CHECK((readFile(request.image) == text(diskOf(m))));
    }
    // One that is not supported says so.
    Save save;
    save.compression = SaveCompression::High;
    save.add(m);
    const std::string path = save.write(dir.file("terse.savf"), [](Bytes& b) {
        const uint8_t eyecatcher[] = {0xD3, 0xC4, 0x6D, 0xE3, 0xD9, 0xE2};
        std::copy(std::begin(eyecatcher), std::end(eyecatcher), b.begin() + 4096 + 8192 + 512);
    });
    CHECK(problemOf(s, path) == "*MEDIUM compression is not supported; save it again with DTACPR(*NO)");
}

TEST_CASE("savf import: nothing is overwritten without a yes")
{
    Scratch dir;
    Io io;
    monitor::SimulatorSession s;
    const std::string file = saved(dir, Machine());
    const std::string image = dir.file("m.img"), config = dir.file("m.sim");
    const std::string command = "savf import \"" + file + "\" TESTM36 \"" + image + "\"";
    writeFile(image, "old disk");
    writeFile(config, "; old configuration\n");

    io.answer = false;
    s.execute(command);
    REQUIRE(io.questions.size() == 1);
    CHECK(io.questions[0].find("m.img exists and will be overwritten") != std::string::npos);
    CHECK(io.questions[0].find("m.sim exists and will be overwritten") != std::string::npos);
    CHECK(readFile(image) == "old disk");

    io.present = false;
    CHECK_THROWS_WITH_AS(s.execute(command), doctest::Contains("--yes"), monitor::MonitorError);
    monitor::SaveFileImportRequest request;
    request.file = file;
    request.machine = "TESTM36";
    request.image = image;
    CHECK_THROWS_WITH_AS(s.importSaveFile(request), doctest::Contains("not overwritten"), monitor::MonitorError);
    CHECK(readFile(image) == "old disk");
    CHECK(readFile(config) == "; old configuration\n");
    CHECK(s.definition().volumePath.empty());

    // Cancelled on the way: everything as it was, and nothing left behind.
    request.overwriteFiles = true;
    io.cancelInTask = true;
    CHECK_THROWS_AS(s.importSaveFile(request), host::Cancelled);
    CHECK(io.ended == host::TaskEnd::Cancelled);
    CHECK(readFile(image) == "old disk");
    CHECK(s.definition().volumePath.empty());
    CHECK(dir.count() == 3);
    io.cancelInTask = false;
    io.cancellation().reset();

    // An image another emulator has open.
    writeFile(image, std::string(2560, '\0'));
    {
        DiskBackend other(image, VolumeMode::ReadWrite);
        CHECK(s.planSaveFileImport(file, "TESTM36", image).problem.find("in use by another emulator") != std::string::npos);
    }

    s.execute(command + " --yes");
    CHECK((readFile(image) == text(diskOf(Machine()))));
    CHECK(readFile(config).find("m.img") != std::string::npos);

    // Now the session has a configuration to lose.
    CHECK(s.planSaveFileImport(file, "TESTM36", dir.file("n.img")).sessionReplaced);
    request.image = dir.file("n.img");
    CHECK_THROWS_WITH_AS(s.importSaveFile(request), doctest::Contains("was not replaced"), monitor::MonitorError);
    CHECK_FALSE(fs::exists(fs::u8path(request.image)));
}

TEST_CASE("savf import: the window's review and the file it has open afterwards")
{
    using gui::ImportStep;
    using Steps = std::vector<ImportStep>;
    Scratch dir;
    Io io;
    monitor::SimulatorSession s;
    const std::string file = saved(dir, Machine()), image = dir.file("m.img");
    auto plan = s.planSaveFileImport(file, "testm36", image);
    CHECK((gui::importSteps(plan, false, false) == Steps{ImportStep::CreateDisk, ImportStep::CreateConfig}));
    CHECK((gui::importSteps(plan, true, true) == Steps{ImportStep::DiscardSettings, ImportStep::DiscardEdits,
                                                      ImportStep::CreateDisk, ImportStep::CreateConfig}));

    s.execute("savf import \"" + file + "\" testm36 \"" + image + "\"");
    s.execute("save config \"" + dir.file("copy.sim") + "\"");
    const auto saves = s.takeSaved();
    REQUIRE(saves.size() == 2);
    CHECK(saves[0].opened);
    CHECK(saves[0].path == plan.config);
    CHECK(saves[0].settings == s.status().settings);
    CHECK_FALSE(saves[1].opened);

    // A yes covers what the review showed and nothing that came later.
    plan = s.planSaveFileImport(file, "TESTM36", dir.file("n.img"));
    auto request = gui::agreedImport(file, plan);
    CHECK(request.machine == "TESTM36");
    CHECK(request.replaceSession);
    writeFile(dir.file("n.img"), "since then");
    CHECK_THROWS_WITH_AS(s.importSaveFile(request), doctest::Contains("not overwritten"), monitor::MonitorError);
    CHECK(readFile(dir.file("n.img")) == "since then");
    CHECK(s.takeSaved().empty());

    plan = s.planSaveFileImport(file, "TESTM36", image);
    CHECK((gui::importSteps(plan, false, false) == Steps{ImportStep::OverwriteDisk, ImportStep::OverwriteConfig}));
    plan.machineReset = true;
    CHECK(gui::importSteps(plan, false, false).front() == ImportStep::ResetMachine);
    plan.machineRunning = true;
    CHECK(gui::importSteps(plan, false, false).front() == ImportStep::StopMachine);
    request = gui::agreedImport(file, plan);
    CHECK(request.overwriteFiles);
    CHECK(request.resetMachine);
}

TEST_CASE("savf import: a damaged disk leaves no file")
{
    Scratch dir;
    monitor::SimulatorSession s;
    const std::string file = saved(dir, Machine());
    std::string bytes = readFile(file);
    const std::size_t at = 528 * 12000 + 7;   // in the disk, past what a plan reads
    REQUIRE(at < bytes.size());
    bytes[at] = static_cast<char>(bytes[at] ^ 1);
    writeFile(file, bytes);
    monitor::SaveFileImportRequest request;
    request.file = file;
    request.machine = "TESTM36";
    request.image = dir.file("m.img");
    CHECK_THROWS_WITH_AS(s.importSaveFile(request), doctest::Contains("record 12001 is damaged"), monitor::MonitorError);
    CHECK(dir.count() == 1);
    CHECK(s.definition().volumePath.empty());
}

TEST_CASE("savf import: the machine's name as a file name")
{
    Scratch dir;
    monitor::SimulatorSession s;
    Save save;
    for (const char* name : {"CON", "A/B", "..", "COM1.X", "A.B#1"}) {
        Machine m;
        m.name = name;
        save.add(m);
    }
    const std::string file = save.write(dir.file("names.savf"));
    for (const char* name : {"CON", "A/B", "..", "COM1.X"}) {
        CAPTURE(name);
        const auto plan = s.planSaveFileImport(file, name);
        CHECK(plan.problem.find("cannot be a file name") != std::string::npos);
        CHECK(plan.image.empty());
        CHECK(s.planSaveFileImport(file, name, dir.file("x.img")).problem.empty());
    }
    const auto plan = s.planSaveFileImport(file, "a.b#1");
    CHECK(fs::u8path(plan.image).filename() == "A.B#1.img");
    CHECK(fs::u8path(plan.config).filename() == "A.B#1.sim");
    CHECK(s.planSaveFileImport(file, "CON", file).problem == "the import would overwrite the save file");
    CHECK(s.planSaveFileImport(file, "CON", dir.file("x.sim")).problem == "the image cannot have the ending .sim");
}
