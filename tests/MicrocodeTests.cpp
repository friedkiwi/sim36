// The control storage microcode area of a System/36 system unit: the
// load-module directory SSP generation searches and rewrites, the
// attachment map its microcode link tests, the area-2 transient words, and
// how the loader (transient 03), SVC 0F word 41 and transient 18 answer from them.  None of it
// applies to an Advanced/36.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/MicrocodeDirectory.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Storage/DiskBackend.h"
#include "TraceFile.h"

using namespace sim36;
using namespace sim36::processors::controlstorage;

namespace {

constexpr int kSectorBytes = storage::DiskBackend::kSectorBytes;
// 0-based backend sector of the directory's first (1-based 0x41 = 65) sector.
constexpr int kDirectory0 = MicrocodeDirectory::kFirstSector - 1;

struct Volume {
    std::filesystem::path path;
    explicit Volume(int sectors)
    {
        // In the working directory (the build directory under ctest), not a
        // shared temporary one; the destructor removes it.
        path = std::filesystem::current_path() / ("sim36-mc-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(static_cast<std::size_t>(sectors) * kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    Volume(const Volume&) = delete;
    Volume& operator=(const Volume&) = delete;
    ~Volume() { std::filesystem::remove(path); }
};

std::vector<uint8_t> entry(uint16_t id, uint16_t sector, uint8_t length, uint8_t page, uint8_t alloc)
{
    return {static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id & 0xFF), static_cast<uint8_t>(sector >> 8),
            static_cast<uint8_t>(sector & 0xFF), length, page, uint8_t{0}, alloc};
}

// A directory as SSP leaves one: image base, UDT, two transients, a
// control storage module, $LEVEL, FEFE.
std::vector<uint8_t> generatedDirectory()
{
    std::vector<uint8_t> d;
    for (const auto& e : {entry(0x8080, 0x0100, 6, 0x00, 6), entry(0xC104, 27, 4, 0x00, 4),
                          entry(0x0013, 76, 3, 0x4C, 3), entry(0x0007, 87, 4, 0x4C, 4),
                          entry(0x0018, 2486, 5, 0x4C, 5), entry(0x8084, 1610, 8, 0x4C, 8),
                          entry(0xF010, 1623, 2, 0x00, 2), entry(0xFEFE, 0x1FFF, 0, 0x01, 0)})
        d.insert(d.end(), e.begin(), e.end());
    d.resize(MicrocodeDirectory::kBytes, 0);
    return d;
}

void writeDirectory(storage::DiskBackend& disk, const std::vector<uint8_t>& d)
{
    for (int i = 0; i < MicrocodeDirectory::kSectors; i++)
        REQUIRE(disk.writeSector(kDirectory0 + i, d.data() + static_cast<std::ptrdiff_t>(i) * kSectorBytes));
}

std::vector<uint8_t> readDirectory(storage::DiskBackend& disk)
{
    std::vector<uint8_t> d;
    for (int i = 0; i < MicrocodeDirectory::kSectors; i++) {
        std::vector<uint8_t> s;
        REQUIRE(disk.readSector(kDirectory0 + i, s));
        d.insert(d.end(), s.begin(), s.end());
    }
    return d;
}

// A whole power-on and main storage IPL as `model`, on a volume that may
// already hold a directory.
struct Ipl {
    Volume volume{9000};
    configuration::EmulatorConfig config;
    machine::MachineState state{1024 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadWrite};
    devices::DeviceSet devices{state, disk, trace};
    std::unique_ptr<As36ControlStorageProcessor> csp;

    explicit Ipl(const char* model, const std::vector<uint8_t>& directory = {})
    {
        config.model = model;
        config.applyModelHostDefaults();
        if (!directory.empty()) writeDirectory(disk, directory);
        csp = std::make_unique<As36ControlStorageProcessor>(state, config, devices, disk, trace);
        csp->bringUpControlProcessor();
        csp->iplMainProcessor();
    }
};

// A control processor with a running task and no IPL, for single calls.
struct Calls {
    static constexpr int kTask = 0x1000;
    static constexpr int kRequest = 0x1100;
    static constexpr int kBlock = 0x2000;
    Volume volume{200};
    configuration::EmulatorConfig config;
    machine::MachineState state{128 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadWrite};
    devices::DeviceSet devices{state, disk, trace};
    As36ControlStorageProcessor csp{state, config, devices, disk, trace};

    explicit Calls(uint8_t identity, const std::vector<uint8_t>& directory = {})
    {
        if (!directory.empty()) writeDirectory(disk, directory);
        std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
        memory[kTask] = 0xE3;
        memory[kTask + 1] = 0xC2;
        memory[kTask + TaskBlock::kOffRequestBlock + 1] = static_cast<uint8_t>(kRequest >> 8);
        memory[0x0850] = identity;
        memory[0x08BD] = identity;
        std::string failure;
        REQUIRE(csp.restoreCheckpointMemory(memory, kTask, kRequest, failure));
    }

    bool svc(uint8_t r, uint8_t inline1, uint8_t inline2 = 0, uint8_t inline3 = 0)
    {
        SvcRequest q;
        q.r = r;
        q.inline1 = inline1;
        q.inline2 = inline2;
        q.inline3 = inline3;
        return csp.svc(q);
    }

    // The loader on a single block: +0 = 10 (resolve), +2..3 the area.
    std::pair<int, int> locate(uint16_t area)
    {
        for (int i = 0; i < 10; i++) state.writeByte(kBlock + i, 0);
        state.writeByte(kBlock, 0x10);
        state.writeHalf(kBlock + 2, area);
        state.msp.pactXr2 = 0x00;
        state.msp.xr2 = static_cast<uint16_t>(kBlock);
        REQUIRE(svc(0x50, 0x03));
        return {state.readAddr24(kBlock + 2), state.readByte(kBlock + 8)};
    }
};

}  // namespace

TEST_CASE("microcode directory: 8-byte entries up to FEFE, and nothing without the terminator")
{
    auto d = MicrocodeDirectory::parse(generatedDirectory());
    REQUIRE(d);
    CHECK(d->size() == 8);
    const MicrocodeEntry* udt = MicrocodeDirectory::find(*d, 0xC104);
    REQUIRE(udt != nullptr);
    CHECK(udt->sector == 27);
    CHECK(udt->length == 4);
    CHECK(MicrocodeDirectory::find(*d, 0xC180) == nullptr);
    REQUIRE(MicrocodeDirectory::startingAt(*d, 1610) != nullptr);
    CHECK(MicrocodeDirectory::startingAt(*d, 1610)->id == 0x8084);
    CHECK(MicrocodeDirectory::startingAt(*d, 1613) == nullptr);

    CHECK_FALSE(MicrocodeDirectory::parse(std::vector<uint8_t>(MicrocodeDirectory::kBytes, 0)));
    std::vector<uint8_t> unterminated = generatedDirectory();
    unterminated[7 * 8] = 0x12;   // FEFE -> 12FE
    CHECK_FALSE(MicrocodeDirectory::parse(unterminated));

    // The baseline: 8080 at 0100, C104 at 27 for 4 sectors, FEFE 1FFF with
    // control record 1, then zeros.
    std::vector<uint8_t> b = MicrocodeDirectory::baseline();
    CHECK(b.size() == static_cast<std::size_t>(40 * kSectorBytes));
    const std::vector<uint8_t> head(b.begin(), b.begin() + 24);
    CHECK(head == std::vector<uint8_t>{0x80, 0x80, 0x01, 0x00, 0, 0, 0, 0, 0xC1, 0x04, 0x00, 0x1B, 4, 0, 0, 4,
                                       0xFE, 0xFE, 0x1F, 0xFF, 0x00, 0x01, 0, 0});
    CHECK(MicrocodeDirectory::blank(std::vector<uint8_t>(b.begin() + 24, b.end())));
}

TEST_CASE("microcode directory: the area-2 transient words SSP puts")
{
    // The words R4's generation put: nibble twice the length (mod 16), then
    // twelve bits of sector.
    auto d = MicrocodeDirectory::parse(generatedDirectory());
    REQUIRE(d);
    const auto words = MicrocodeDirectory::transientWords(*d);
    REQUIRE(words.size() == 3);
    CHECK(words[0] == std::make_pair(659, uint16_t{0x604C}));
    CHECK(words[1] == std::make_pair(647, uint16_t{0x8057}));
    CHECK(words[2] == std::make_pair(664, uint16_t{0xA9B6}));
    MicrocodeEntry eight;
    eight.id = 0x0002;
    eight.sector = 1813;
    eight.length = 8;
    eight.page = MicrocodeDirectory::kTransientClass;
    CHECK(MicrocodeDirectory::transientWord(eight) == 0x0715);
}

TEST_CASE("a System/36 system unit's IPL writes the baseline directory and the attachment map")
{
    struct { const char* model; uint8_t identity; std::vector<uint8_t> selectors; } units[] = {
        {"5360", 0x8E, {0x0F, 0x41, 0x51}}, {"5362", 0x8F, {0x0F, 0x42}}, {"5364", 0x8D, {0x0F, 0x44}},
        {"5363", 0x8B, {0x0F, 0x44}}};
    for (const auto& u : units) {
        CAPTURE(u.model);
        Ipl ipl(u.model);
        CHECK(readDirectory(ipl.disk) == MicrocodeDirectory::baseline());
        std::vector<uint8_t> marked;
        for (int s = 0; s < 256; s++)
            if (ipl.state.readByte(0x0E00 + s) == 0xFF) marked.push_back(static_cast<uint8_t>(s));
        std::vector<uint8_t> expected = u.selectors;
        expected.push_back(u.identity);
        std::sort(expected.begin(), expected.end());
        CHECK(marked == expected);
    }
}

TEST_CASE("an Advanced/36 IPL writes no directory and no attachment map")
{
    Ipl ipl("advanced36");
    CHECK(MicrocodeDirectory::blank(readDirectory(ipl.disk)));
    // 0E00 holds the IPL task's request block here; no selector is marked.
    for (uint8_t s : {uint8_t{0x0F}, uint8_t{0x41}, uint8_t{0x42}, uint8_t{0x44}, uint8_t{0x51}, uint8_t{0x89},
                      uint8_t{0x8B}, uint8_t{0x8D}, uint8_t{0x8E}, uint8_t{0x8F}})
        CHECK(ipl.state.readByte(0x0E00 + s) != 0xFF);
}

TEST_CASE("the IPL keeps a generated directory and sets the transient words from it")
{
    Ipl ipl("5362", generatedDirectory());
    CHECK(readDirectory(ipl.disk) == generatedDirectory());
    CHECK(ipl.csp->directArea().read(659) == 0x604C);
    CHECK(ipl.csp->directArea().read(647) == 0x8057);
    CHECK(ipl.csp->directArea().read(664) == 0xA9B6);
}

TEST_CASE("the IPL leaves sectors 65.. alone when they hold other data")
{
    std::vector<uint8_t> other(MicrocodeDirectory::kBytes, 0);
    other[100] = 0x5A;
    Ipl ipl("5362", other);
    CHECK(readDirectory(ipl.disk) == other);
    CHECK(ipl.state.readByte(0x0E42) == 0xFF);
}

TEST_CASE("SVC 0F word 41 is the directory's sector, constant and read-only")
{
    // The control storage microcode's 0x0041 on every System/36 system unit;
    // the Advanced/36 (89) keeps its host's 0x0030.
    for (const std::pair<uint8_t, int>& expected : {std::pair<uint8_t, int>{0x89, 0x0030}, {0x8E, 0x0041},
                                                     {0x8F, 0x0041}, {0x8B, 0x0041}, {0x8D, 0x0041}}) {
        const uint8_t identity = expected.first;
        const int sector = expected.second;
        CAPTURE(identity);
        Calls c(identity);
        c.state.msp.xr2 = 0x1234;
        REQUIRE(c.svc(0x0F, 0x00, 0x29));   // area 0, displacement 29: word 41
        CHECK(c.state.msp.xr2 == sector);
        CHECK_FALSE(c.svc(0x0F, 0x01, 0x29));   // a write is machine check 79
    }
}

TEST_CASE("the baseline directory lies at 1-based sector 0x41, image sector 64")
{
    // Word 41 is a 1-based disk IOB sector address: SSP reads the directory
    // with an SVC 40 IOB whose sector is the word, which lands on image
    // sector word - 1.  The baseline must be where that read finds it.
    CHECK(MicrocodeDirectory::kFirstSector == 0x41);
    CHECK(kDirectory0 == 64);
    Ipl ipl("5362", {});
    CHECK(readDirectory(ipl.disk) == MicrocodeDirectory::baseline());
    // Sector 48 (1-based), the old place, is left blank.
    uint8_t s[kSectorBytes];
    REQUIRE(ipl.disk.readSector(47, s));
    CHECK(std::all_of(s, s + kSectorBytes, [](uint8_t b) { return b == 0; }));
}

TEST_CASE("the loader on a System/36 system unit answers from the load-module directory")
{
    Calls c(0x8F, generatedDirectory());
    CHECK(c.locate(0xC104) == std::make_pair(27, 4));
    CHECK(c.locate(0xF010) == std::make_pair(1623, 2));
    CHECK(c.locate(0x8084) == std::make_pair(1610, 8));
    CHECK(c.locate(0xFEFE) == std::make_pair(0x1FFF, 0));
    CHECK(c.locate(0xC180).first == 0xFF0000);
    CHECK(c.locate(0x8083).first == 0xFF0000);
    // An area the directory lacks gets the constant answer.
    CHECK(c.locate(0xF020) == std::make_pair(580, 1));

    // The baseline names only the UDT; $LEVEL keeps the blank volume's
    // constant sector, so a fresh generation reads level 00.
    Calls b(0x8F, MicrocodeDirectory::baseline());
    CHECK(b.locate(0xC104) == std::make_pair(27, 4));
    CHECK(b.locate(0xF010) == std::make_pair(580, 1));
    CHECK(b.locate(0x8084).first == 0xFF0000);

    // With no directory, and on the Advanced/36 always, the host's constants.
    Calls none(0x8F);
    CHECK(none.locate(0xF010) == std::make_pair(580, 1));
    Calls a36(0x89, generatedDirectory());
    CHECK(a36.locate(0xF010) == std::make_pair(580, 1));
    CHECK(a36.locate(0x8084).first == 0xFF0000);
}

TEST_CASE("transient 18 runs the module its direct area word names and completes")
{
    Calls c(0x8F, generatedDirectory());
    c.state.writeByte(0x3000, 0x5A);
    // #MSTWA: the loader for 8084, PUT word 664 := its sector, SVC 50 18.
    c.state.msp.xr2 = static_cast<uint16_t>(1610);
    REQUIRE(c.svc(0x0F, 0x21, 0x98));   // write, area 2, displacement 98: word 664
    REQUIRE(c.svc(0x50, 0x18));
    CHECK_FALSE(c.csp.transients().busy());
    CHECK(c.state.readByte(0x3000) == 0x5A);
}

TEST_CASE("transient 18 finds module 8084 from a two-byte or SSP 5.1's three-byte word")
{
    // SSP 5.1's directory puts 8084 past sector 4095 (DSKT12: 4374, hex
    // 1116); a module at 278 (hex 116) must not be taken for it.
    std::vector<uint8_t> d;
    for (const auto& e : {entry(0x8080, 0x0100, 6, 0x00, 6), entry(0xC104, 27, 4, 0x00, 4),
                          entry(0x80BC, 278, 18, 0x00, 18), entry(0x8084, 4374, 8, 0x4C, 8),
                          entry(0xFEFE, 0x1FFF, 0, 0x01, 0)})
        d.insert(d.end(), e.begin(), e.end());
    d.resize(MicrocodeDirectory::kBytes, 0);
    for (bool three : {false, true}) {
        CAPTURE(three);
        Calls c(0x8D, d);
        tests::TraceFile log;
        c.trace.flags = monitor::TraceCsp;
        c.trace.to(log.file());
        // R4 puts the sector with two bytes; SSP 5.1 puts it with three,
        // 80 in the high byte.
        c.state.msp.pactXr2 = three ? 0x80 : 0x00;
        c.state.msp.xr2 = static_cast<uint16_t>(4374);
        REQUIRE(c.svc(0x0F, three ? 0x29 : 0x21, 0x98));
        REQUIRE(c.svc(0x50, 0x18));
        CHECK_FALSE(c.csp.transients().busy());

        const std::string output = log.text();
        CHECK(output.find("control storage module 8084") != std::string::npos);
    }
}
