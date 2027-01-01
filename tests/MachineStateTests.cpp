#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <zlib.h>

#include "Devices/DeviceSet.h"
#include "Devices/WorkStationIob.h"
#include "Machine/GuestClock.h"
#include "Machine/Machine.h"
#include "Machine/MachineState.h"
#include "Monitor/SimulatorSession.h"
#include "Machine/MspRegisters.h"
#include "Machine/Scheduler.h"
#include "Processors/ControlStorage/ProgramBlock.h"
#include "Storage/TapeBackendFactory.h"
#include "TempPath.h"

using namespace sim36::machine;

TEST_CASE("psr: loading normalises bits 5, 6 and 7")
{
    MspRegisters r;
    r.loadPsr(0x01);            // equal on -> high and low forced off
    CHECK(r.psr() == 0x01);
    r.loadPsr(0x07);
    CHECK(r.psr() == 0x01);
    r.loadPsr(0x00);            // low and equal off -> high on
    CHECK(r.psr() == 0x04);
    r.loadPsr(0x02);            // low on, equal off -> high off
    CHECK(r.psr() == 0x02);
    r.loadPsr(0x06);
    CHECK(r.psr() == 0x02);
    r.loadPsr(0x20 | 0x02);     // binary overflow survives
    CHECK(r.psr() == 0x22);
}

TEST_CASE("psr: a reset leaves it Equal")
{
    MspRegisters r;
    CHECK(r.psr() == 0x01);
    r.loadPsr(0x22);
    r.reset();
    CHECK(r.psr() == 0x01);
}

TEST_CASE("pmr: bits 3-6 are projected from the PACT bytes")
{
    MspRegisters r;
    r.setPmr(0x80 | 0x10 | 0x02 | 0x01);
    CHECK(r.pactXr1Bit());
    CHECK(r.pactPdirBit());
    CHECK_FALSE(r.pactIarBit());
    CHECK(r.pmr() == 0x93);
    CHECK_FALSE(r.privileged());
    CHECK_FALSE(r.taskDispatchingEnabled());   // SA21-9436 1-29: bit 0 on = dispatching disabled
    r.pactIar = 0x80;
    CHECK((r.pmr() & MspRegisters::kPmrPiar) != 0);
    r.setTranslatedAddressing(true);
    CHECK(r.cmr == 0x01);
    CHECK(r.pactCsp == 0x80);
    r.reset();
    CHECK(r.pmr() == 0);
    CHECK(r.taskDispatchingEnabled());
    CHECK(r.pactCsp == 0);
}

TEST_CASE("state: untranslated addressing concatenates seven prefix bits")
{
    MachineState m(64 * 1024, 8 * 1024 * 1024);
    int real = 0;
    REQUIRE(m.resolve(0x82CB, 0x40, MachineState::kAtrTaskGroup0, false, real));
    CHECK(real == 0x4082CB);
    REQUIRE(m.resolve(0xDB50, 0x10, MachineState::kAtrTaskGroup0, false, real));
    CHECK(real == 0x10DB50);   // the Advanced/36 system queue crosses 1 MB
    REQUIRE(m.resolve(0x1234, 0x05, MachineState::kAtrTaskGroup0, false, real));
    CHECK(real == 0x051234);
}

TEST_CASE("state: translation selects an ATR by address bits 0-4 and honours protection")
{
    MachineState m(64 * 1024, 1024 * 1024);
    m.atr[MachineState::kAtrTaskGroup0 + 3] = 0x0010;        // logical page 3 -> frame 0x10
    m.atr[MachineState::kAtrTaskGroup0 + 4] = MachineState::kAtrProtect;
    int real = 0;
    REQUIRE(m.resolve(0x1805, 0x80, MachineState::kAtrTaskGroup0, false, real));
    CHECK(real == (0x10 << 11) + 0x005);
    StorageProtection fault;
    CHECK_FALSE(m.resolve(0x2000, 0x80, MachineState::kAtrTaskGroup0, true, real, &fault));
    CHECK(fault.address == 0x2000);
    CHECK(fault.forWrite);
    CHECK(fault.message() == "storage protection violation at 2000 (write)");
    // A 24-bit device-path address is real unless bit 0x800000 is set.
    CHECK(m.resolveGuest24(0x001234, false, real));
    CHECK(real == 0x1234);
    CHECK(m.resolveGuest24(0x801805, false, real));
    CHECK(real == (0x10 << 11) + 0x005);
    CHECK_FALSE(m.resolveGuest24(0x802000, false, real));
}

TEST_CASE("state: translated extents follow the registers page by page")
{
    MachineState m(64 * 1024, 1024 * 1024);
    m.atr[MachineState::kAtrTaskGroup0 + 0] = 0x0020;
    m.atr[MachineState::kAtrTaskGroup0 + 1] = 0x0021;    // adjacent frame -> one extent
    m.atr[MachineState::kAtrTaskGroup0 + 2] = 0x0005;    // elsewhere -> a second extent
    std::vector<std::pair<int, int>> extents;
    REQUIRE(m.translatedExtents(0x0700, MachineState::kAtrTaskGroup0, 0x1400, true, extents));
    REQUIRE(extents.size() == 3);
    CHECK(extents[0].first == (0x20 << 11) + 0x700);   // pages 0 and 1 are adjacent frames
    CHECK(extents[0].second == 0x100 + 0x800);
    CHECK(extents[1].first == (0x05 << 11));           // page 2 lives elsewhere
    CHECK(extents[1].second == 0x800);
    CHECK(extents[2].first == 0);                      // page 3: ATR 0 names frame 0
    CHECK(extents[2].second == 0x300);
}

TEST_CASE("state: guest range copies follow nonadjacent translated frames")
{
    MachineState m(64 * 1024, 1024 * 1024);
    m.atr[MachineState::kAtrTaskGroup0 + 0] = 0x0020;
    m.atr[MachineState::kAtrTaskGroup0 + 1] = 0x0005;
    const std::vector<uint8_t> input = {0xA1, 0xB2, 0xC3, 0xD4};

    REQUIRE(m.writeGuest24Range(0x8007FE, input.data(), static_cast<int>(input.size())));
    CHECK(m.readByte((0x20 << 11) + 0x7FE) == 0xA1);
    CHECK(m.readByte((0x20 << 11) + 0x7FF) == 0xB2);
    CHECK(m.readByte(0x05 << 11) == 0xC3);
    CHECK(m.readByte((0x05 << 11) + 1) == 0xD4);
    CHECK(m.readByte(0x21 << 11) == 0x00);  // physically adjacent is unrelated

    std::vector<uint8_t> output(input.size(), 0);
    REQUIRE(m.readGuest24Range(0x8007FE, output.data(), static_cast<int>(output.size())));
    CHECK(output == input);
}

TEST_CASE("state: logical page-frame copies never assume adjacent host frames")
{
    MachineState m(64 * 1024, 1024 * 1024);
    const std::vector<int> frames = {0x30000, 0x18000, 0x50000};
    const std::vector<uint8_t> input = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

    REQUIRE(m.writePageFrames(frames, MachineState::kPageBytes - 2,
                              input.data(), static_cast<int>(input.size())));
    CHECK(m.readByte(0x30000 + MachineState::kPageBytes - 2) == 0x11);
    CHECK(m.readByte(0x30000 + MachineState::kPageBytes - 1) == 0x22);
    CHECK(m.readByte(0x18000) == 0x33);
    CHECK(m.readByte(0x18003) == 0x66);
    CHECK(m.readByte(0x30800) == 0x00);  // physically adjacent is unrelated

    std::vector<int> absent = frames;
    absent[1] = 0;
    const uint8_t before = m.readByte(0x30000 + MachineState::kPageBytes - 2);
    CHECK_FALSE(m.writePageFrames(absent, MachineState::kPageBytes - 2,
                                  input.data(), static_cast<int>(input.size())));
    CHECK(m.readByte(0x30000 + MachineState::kPageBytes - 2) == before);
}

TEST_CASE("state: out-of-range access faults instead of throwing")
{
    MachineState m(4096);
    CHECK(m.readByte(4096) == 0);
    CHECK(m.faulted());
    CHECK(m.faultMessage() == "guest access 001000+1 outside 001000 bytes of main storage");
    m.clearFault();
    m.writeHalf(10, 0x1234);
    CHECK(m.readHalf(10) == 0x1234);
    CHECK(m.readByte(11) == 0x34);
    m.writeAddr24(20, 0xABCDEF);
    CHECK(m.readAddr24(20) == 0xABCDEF);
    CHECK_FALSE(m.faulted());
}

TEST_CASE("state: watchpoints report before and after")
{
    MachineState m(4096);
    int hits = 0;
    m.onWatchWrite = [&](int addr, int len, const std::vector<uint8_t>& before, const std::vector<uint8_t>& after) {
        ++hits;
        CHECK(addr == 0x102);
        CHECK(len == 2);
        CHECK(before[0] == 0);
        CHECK(after[1] == 0x44);
    };
    m.addWatch(0x102, 0x103);
    uint8_t data[4] = {0x11, 0x22, 0x33, 0x44};
    m.write(0x100, data, 4);
    m.write(0x200, data, 4);
    CHECK(hits == 1);
}

TEST_CASE("scheduler: events run in time order, ties by insertion")
{
    Scheduler s;
    std::vector<int> order;
    s.at(10, "b", [&]() { order.push_back(2); });
    s.at(5, "a", [&]() { order.push_back(1); });
    s.at(10, "c", [&]() { order.push_back(3); });
    s.after(1, "d", [&]() { order.push_back(0); });
    s.runUntil(9);
    CHECK(order == std::vector<int>{0, 1});
    CHECK(s.now() == 9);
    s.runUntil(100);
    CHECK(order == std::vector<int>{0, 1, 2, 3});
    CHECK(s.now() == 100);
    CHECK(s.pending() == 0);
    CHECK(s.restoreClock(7));
    s.at(1, "late", [&]() { order.push_back(9); });
    CHECK(s.peek().front().at == 7);   // never before now
    CHECK_FALSE(s.restoreClock(0));
}

TEST_CASE("guest clock: machine time follows the monotonic source from its base")
{
    long long mono = 5000;
    long long local = GuestClock::fromCivil({2026, 12, 15, 10, 30, 0, 0});
    GuestClock c([&] { return mono; }, [&] { return local; });
    CHECK(c.machineNanoseconds() == 0);
    mono += 2000000000LL;
    CHECK(c.machineNanoseconds() == 2000000000LL);
    // The epoch started at the host's local time.
    GuestClock::Civil t = c.timeOfDay();
    CHECK(t.year == 2026);
    CHECK(t.month == 12);
    CHECK(t.day == 15);
    CHECK(t.hour == 10);
    CHECK(t.minute == 30);
    CHECK(t.second == 2);
}

TEST_CASE("guest clock: setting the time of day moves only the epoch")
{
    long long mono = 0;
    GuestClock c([&] { return mono; }, [] { return GuestClock::fromCivil({2026, 12, 15, 23, 59, 59, 0}); });
    mono = 7000000000LL;
    const long long machineBefore = c.machineNanoseconds();
    c.setTimeOfDay({1996, 1, 1, 12, 0, 0, 0});
    CHECK(c.machineNanoseconds() == machineBefore);
    GuestClock::Civil t = c.timeOfDay();
    CHECK(t.year == 1996);
    CHECK(t.month == 1);
    CHECK(t.day == 1);
    CHECK(t.hour == 12);
    CHECK(t.second == 0);
    // Time keeps running from the new epoch; the host's own clock is never
    // consulted again.
    mono += 86400LL * 1000000000LL + 1500000000LL;   // a day and 1.5 s
    t = c.timeOfDay();
    CHECK(t.day == 2);
    CHECK(t.hour == 12);
    CHECK(t.second == 1);
    CHECK(t.millisecond == 500);
}

TEST_CASE("guest clock: a checkpoint resumes machine time and the epoch")
{
    long long mono = 100;
    GuestClock a([&] { return mono; }, [] { return GuestClock::fromCivil({2026, 1, 1, 0, 0, 0, 0}); });
    mono += 3000000000LL;
    a.setTimeOfDay({2000, 2, 29, 8, 0, 0, 0});
    GuestClock::Checkpoint saved = a.capture();
    CHECK(saved.machineNanoseconds == 3000000000LL);

    // A different host, later, with a different local time: the restored
    // clock continues from the saved values, not from the host's.
    long long mono2 = 999999;
    GuestClock b([&] { return mono2; }, [] { return GuestClock::fromCivil({2030, 6, 1, 0, 0, 0, 0}); });
    b.restore(saved);
    CHECK(b.machineNanoseconds() == 3000000000LL);
    CHECK(b.epochNanoseconds() == saved.epochNanoseconds);
    mono2 += 60LL * 1000000000LL;
    GuestClock::Civil t = b.timeOfDay();
    CHECK(t.year == 2000);
    CHECK(t.month == 2);
    CHECK(t.day == 29);
    CHECK(t.hour == 8);
    CHECK(t.minute == 1);
}

TEST_CASE("guest clock: calendar arithmetic round-trips across eras")
{
    for (GuestClock::Civil c : {GuestClock::Civil{1970, 1, 1, 0, 0, 0, 0}, GuestClock::Civil{1969, 12, 31, 23, 59, 59, 999},
                                GuestClock::Civil{2000, 2, 29, 12, 34, 56, 789}, GuestClock::Civil{2099, 12, 31, 23, 0, 0, 0},
                                GuestClock::Civil{1900, 3, 1, 1, 2, 3, 4}}) {
        GuestClock::Civil r = GuestClock::toCivil(GuestClock::fromCivil(c));
        CHECK(r.year == c.year);
        CHECK(r.month == c.month);
        CHECK(r.day == c.day);
        CHECK(r.hour == c.hour);
        CHECK(r.minute == c.minute);
        CHECK(r.second == c.second);
        CHECK(r.millisecond == c.millisecond);
    }
    CHECK(GuestClock::fromCivil({1970, 1, 2, 0, 0, 0, 0}) == 86400LL * 1000000000LL);
}

namespace {

// A scratch directory holding a blank volume of 64 sectors whose bytes
// identify their sector, and the checkpoint written beside it.
struct SnapshotScratch {
    std::filesystem::path dir;
    std::filesystem::path volume;
    std::filesystem::path checkpoint;

    SnapshotScratch()
    {
        dir = std::filesystem::temp_directory_path() /
              ("sim36-snapshot-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::filesystem::create_directories(dir);
        volume = dir / "volume.img";
        checkpoint = dir / "machine.s36";
        std::ofstream out(volume, std::ios::binary);
        for (int sector = 0; sector < 64; sector++)
            for (int i = 0; i < 256; i++) out.put(static_cast<char>(sector));
    }
    SnapshotScratch(const SnapshotScratch&) = delete;
    SnapshotScratch& operator=(const SnapshotScratch&) = delete;
    ~SnapshotScratch()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    static std::vector<uint8_t> sector(const std::string& path, int n)
    {
        std::ifstream in(path, std::ios::binary);
        in.seekg(static_cast<std::streamoff>(n) * 256);
        std::vector<uint8_t> b(256);
        in.read(reinterpret_cast<char*>(b.data()), 256);
        return b;
    }
};

sim36::configuration::EmulatorConfig overlayConfig(const SnapshotScratch& s)
{
    sim36::configuration::EmulatorConfig c;
    c.volumePath = s.volume.string();
    c.volumeOverlay = true;
    c.volumeReadOnly = true;
    c.stationMultiplex = false;   // a unit test binds no port
    return c;
}

}  // namespace

// The console may be waiting for its terminal's characters: the request is
// pending then, and a snapshot would lose the answer.
TEST_CASE("snapshot: refused while a Save Screen is outstanding, whoever is to answer it")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    config.stations.push_back(sim36::configuration::StationConfig{});   // the console
    Machine m(config);
    constexpr int kTub = 0x32000, kRb = 0x33000;
    auto& state = m.state;
    state.writeHalf(kTub, sim36::devices::WorkStationIob::kUnitBlockEyecatcher);
    state.writeByte(kTub + sim36::devices::WorkStationIob::kOffClass, sim36::devices::WorkStationIob::kClassWorkStation);
    state.writeByte(kTub + sim36::devices::WorkStationIob::kOffCommand, 0x02);   // Save Screen
    state.writeAddr24(kTub + sim36::devices::WorkStationIob::kOffDataBuffer, 0x34000);
    state.writeHalf(kTub + sim36::devices::WorkStationIob::kOffLength, 4096);
    sim36::processors::controlstorage::RequestBlock::writeXr1(state, kRb, kTub);
    sim36::processors::controlstorage::SvcRequest r;
    r.r = 0x43;
    r.requestBlock = kRb;
    m.stations().front()->backend().attachConsole();
    REQUIRE(m.devices().deviceSvc(r));
    REQUIRE(m.devices().pendingScreenSaveCount() == 1);
    CHECK_THROWS_WITH(MachineSnapshot::save(scratch.checkpoint.string(), config, &m, 0),
                      "save snapshot must wait: a terminal Save Screen is outstanding");
    int iob = 0;
    REQUIRE(m.devices().tryCompletePendingInput(iob));
    CHECK(iob == kTub);
    CHECK_NOTHROW(MachineSnapshot::save(scratch.checkpoint.string(), config, &m, 0));
}

TEST_CASE("snapshot: an overlay volume is saved with the guest's writes and restored as overlay")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    Machine m(config);
    std::vector<uint8_t> written(256, 0xA5);
    REQUIRE(m.diskBackend().writeSector(5, written.data()));
    REQUIRE(m.diskBackend().writeSector(63, written.data()));

    MachineSnapshot::save(scratch.checkpoint.string(), config, &m, 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
    CHECK(loaded.config.volumeOverlay);
    CHECK(SnapshotScratch::sector(loaded.config.volumePath, 5) == written);
    CHECK(SnapshotScratch::sector(loaded.config.volumePath, 63) == written);
    CHECK(SnapshotScratch::sector(loaded.config.volumePath, 4) == std::vector<uint8_t>(256, 4));
    // The attached file itself was never written.
    CHECK(SnapshotScratch::sector(scratch.volume.string(), 5) == std::vector<uint8_t>(256, 5));

    Machine restored(loaded.config);
    CHECK(restored.diskBackend().isOverlay());
    std::vector<uint8_t> read;
    REQUIRE(restored.diskBackend().readSector(5, read));
    CHECK(read == written);
}

TEST_CASE("snapshot: a single-file tape image is carried with its framing and its position (native CSP)")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    for (const char* name : {"save.tap", "save.aws"}) {
        CAPTURE(name);
        auto config = overlayConfig(scratch);
        const std::filesystem::path image = scratch.dir / name;
        std::filesystem::remove(image);
        // Two files of our own: two blocks and a mark, one block and a mark.
        {
            std::string why;
            auto tape = sim36::storage::openTapeBackend(image.string(), false, why, true);
            REQUIRE_MESSAGE(tape != nullptr, why);
            tape->load();
            const std::vector<uint8_t> a(512, 0x11), b(512, 0x22), c(300, 0x33);
            REQUIRE(tape->writeBlock(a.data(), 0, 512) == sim36::storage::TapeResult::Ok);
            REQUIRE(tape->writeBlock(b.data(), 0, 512) == sim36::storage::TapeResult::Ok);
            REQUIRE(tape->writeTapeMark() == sim36::storage::TapeResult::Ok);
            REQUIRE(tape->writeBlock(c.data(), 0, 300) == sim36::storage::TapeResult::Ok);
            REQUIRE(tape->writeTapeMark() == sim36::storage::TapeResult::Ok);
        }
        config.tape = std::make_unique<sim36::configuration::TapeConfig>();
        config.tape->path = image.string();
        Machine first(config);
        auto* medium = first.media().tape.medium();
        REQUIRE(medium != nullptr);
        int spaced = 0;
        REQUIRE(medium->spaceFiles(1, spaced) == sim36::storage::TapeResult::Ok);
        const sim36::storage::TapePosition at = medium->readPosition();
        CHECK(at.fileNumber == 1);

        MachineSnapshot::save(scratch.checkpoint.string(), config, &first, 0);
        MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
        REQUIRE(loaded.config.tape != nullptr);
        CHECK(std::filesystem::path(loaded.config.tape->path).extension() == std::filesystem::path(name).extension());
        CHECK(std::filesystem::path(loaded.config.tape->path).parent_path() !=
              std::filesystem::path(image).parent_path());   // a copy beside the checkpoint, not the original
        REQUIRE(loaded.runtime != nullptr);
        Machine second(loaded.config);
        std::string failure;
        REQUIRE_MESSAGE(second.restoreCheckpoint(*loaded.runtime, failure), failure);
        auto* again = second.media().tape.medium();
        REQUIRE(again != nullptr);
        CHECK(again->readPosition().toString() == at.toString());
        std::vector<uint8_t> block;
        REQUIRE(again->readBlock(block) == sim36::storage::TapeResult::Ok);
        CHECK(block == std::vector<uint8_t>(300, 0x33));
        std::error_code ec;
        std::filesystem::remove_all(loaded.mediaDirectory, ec);
    }
}

TEST_CASE("machine: the control processor is the native model, reached through checked accessors")
{
    SnapshotScratch scratch;
    Machine m(overlayConfig(scratch));
    sim36::processors::IControlProcessor& cp = m.controlProcessor();
    CHECK(cp.kind() == sim36::configuration::CspKind::Virtual);
    CHECK(cp.modelName() == "advanced36");
    REQUIRE(cp.nativeModel() != nullptr);
    CHECK(cp.nativeModel() == &m.nativeControlStorage());
    CHECK(&m.controlStorage() == static_cast<sim36::processors::controlstorage::IControlStorageProcessor*>(cp.nativeModel()));
    CHECK(&m.msp() == &cp.mainStorage());
}

TEST_CASE("snapshot: the configured communications lines round-trip")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    sim36::configuration::CommLineConfig line;
    line.line = 4;
    line.snusnu = true;   // host side: not carried by a snapshot
    line.snusnuTokenSource = "env:NOT_SAVED";
    config.setCommLine(line);
    line = {};
    line.line = 1;
    config.setCommLine(line);

    MachineSnapshot::save(scratch.checkpoint.string(), config, nullptr, 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
    REQUIRE(loaded.config.commLines.size() == 2);
    CHECK(loaded.config.commLines[0].line == 1);
    CHECK(loaded.config.commLines[0].protocol == "sdlc");
    CHECK_FALSE(loaded.config.commLines[0].snusnu);
    CHECK(loaded.config.commLines[1].line == 4);
    CHECK_FALSE(loaded.config.commLines[1].snusnu);
    CHECK(loaded.config.commLines[1].snusnuTokenSource.empty());

    // The default line is there unless removed, and a machine without lines
    // stays without them.
    auto plain = overlayConfig(scratch);
    MachineSnapshot::save(scratch.checkpoint.string(), plain, nullptr, 0);
    REQUIRE(MachineSnapshot::load(scratch.checkpoint.string()).config.commLines.size() == 1);
    plain.removeCommLine(1);
    MachineSnapshot::save(scratch.checkpoint.string(), plain, nullptr, 0);
    CHECK(MachineSnapshot::load(scratch.checkpoint.string()).config.commLines.empty());
}

TEST_CASE("snapshot: the IPL option and the CSP attachments round-trip; the ROS files stay the session's")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    config.model = "5362";
    config.cspType = "microcode";
    config.iplSourceName = "diskette";
    config.iplOption = 0x1000;
    config.cspAttachments = "none";
    config.firmwarePaths["5362"] = "/saving/host/8264791.bin";
    MachineSnapshot::save(scratch.checkpoint.string(), config, nullptr, 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
    CHECK(loaded.config.cspType == "microcode");
    CHECK(loaded.config.iplSourceName == "diskette");
    CHECK(loaded.config.iplOption == 0x1000);
    CHECK(loaded.config.cspAttachments == "none");
    // The ROS file is where this host keeps it, not where the saving one did.
    sim36::configuration::EmulatorConfig live;
    live.firmwarePaths["5362"] = "/this/host/8264791.bin";
    live.autoinstallCache = "/this/host/cache";
    MachineSnapshot::keepHostBindings(loaded.config, live);
    CHECK(loaded.config.firmwarePaths == live.firmwarePaths);
    CHECK(loaded.config.autoinstallCache == "/this/host/cache");

    // The defaults round-trip too.
    auto plain = overlayConfig(scratch);
    MachineSnapshot::save(scratch.checkpoint.string(), plain, nullptr, 0);
    MachineSnapshot::Loaded again = MachineSnapshot::load(scratch.checkpoint.string());
    CHECK(again.config.iplOption == 0);
    CHECK(again.config.cspAttachments == "default");
}

TEST_CASE("snapshot: a detected machine model is restored with its origin")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    config.model = "5364";
    config.modelOrigin = sim36::configuration::ModelOrigin::IplDiskette;
    config.modelEvidence = "volume PPMRI owner 5727SS65190V01";
    Machine m(config);
    MachineSnapshot::save(scratch.checkpoint.string(), config, &m, 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
    CHECK(loaded.config.model == "5364");
    CHECK(loaded.config.modelOrigin == sim36::configuration::ModelOrigin::IplDiskette);
    CHECK(loaded.config.modelEvidence == "volume PPMRI owner 5727SS65190V01");
    CHECK_FALSE(loaded.config.modelExplicit());
}

TEST_CASE("snapshot: a guest timer entry, the register owner, the transient block and the clock round-trip")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    Machine first(config);
    MachineSnapshot::save(scratch.checkpoint.string(), config, &first, 0);
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
    REQUIRE(loaded.runtime != nullptr);

    // Give the record what a machine at its idle wait with a timer armed
    // carries: a day-long timer entry on system queue 54, due a day after
    // the saved machine time in 8.192 ms units of the free-running timer, a
    // transient program block and the idle register owner.  The timer is
    // guest storage only; the record has no other copy of it.
    constexpr uint32_t kDay = 0x00A0EEBB;
    constexpr int kEntry = 0x7000, kTask = 0x6C90;
    const long long savedMachine = loaded.runtime->clock.machineNanoseconds;
    const uint32_t due = static_cast<uint32_t>(savedMachine / 8192000LL) + kDay;
    auto& main = loaded.runtime->main;
    auto put = [&main](int at, std::initializer_list<int> bytes) {
        for (int b : bytes) main[static_cast<std::size_t>(at++)] = static_cast<uint8_t>(b);
    };
    put(kEntry, {0xE3, 0xD8, 0x10, 0x80, 0x01, 0x00, kTask >> 8, kTask & 0xFF, 0, 0, 0, 0,
                 static_cast<int>(due >> 24), static_cast<int>((due >> 16) & 0xFF), static_cast<int>((due >> 8) & 0xFF),
                 static_cast<int>(due & 0xFF)});
    put(0x0BD9, {0x00, kEntry >> 8, kEntry & 0xFF});   // system queue 54
    loaded.runtime->csp.liveOwnerState = 0;   // idle
    loaded.runtime->csp.liveOwnerRequestBlock = 0;
    loaded.runtime->csp.hostDispatchPending = true;
    loaded.runtime->csp.currentTransientProgramBlock = 0x1234;
    loaded.runtime->clock.epochNanoseconds = GuestClock::fromCivil({1996, 1, 1, 12, 0, 0, 0}) - savedMachine;

    std::string failure;
    Machine second(loaded.config);
    REQUIRE_MESSAGE(second.restoreCheckpoint(*loaded.runtime, failure), failure);

    // Through the file once more, so the entry, the latch and the clock are
    // proven to be in the record, not only in memory.
    std::filesystem::path again = scratch.dir / "again.s36";
    MachineSnapshot::save(again.string(), loaded.config, &second, 0);
    MachineSnapshot::Loaded reloaded = MachineSnapshot::load(again.string());
    REQUIRE(reloaded.runtime != nullptr);
    CHECK(reloaded.runtime->csp.liveOwnerState == 0);
    CHECK(reloaded.runtime->csp.hostDispatchPending);
    CHECK(reloaded.runtime->csp.currentTransientProgramBlock == 0x1234);
    CHECK(reloaded.runtime->clock.machineNanoseconds >= savedMachine);
    CHECK(reloaded.runtime->clock.epochNanoseconds == loaded.runtime->clock.epochNanoseconds);

    Machine third(reloaded.config);
    REQUIRE_MESSAGE(third.restoreCheckpoint(*reloaded.runtime, failure), failure);
    auto timers = third.nativeControlStorage().nativeTimerState();
    REQUIRE(timers.size() == 1);
    CHECK(timers[0].entry == kEntry);
    CHECK(timers[0].taskBlock == kTask);
    CHECK(timers[0].due == due);
    CHECK(third.nativeControlStorage().idleEventWait());
    CHECK(third.nativeControlStorage().hostDispatchPending());
    // The timer kept its remaining interval: a day less the moments this
    // test took, because its due time is in machine time, which the record
    // carries.
    CHECK(timers[0].remainingUnits <= kDay);
    CHECK(timers[0].remainingUnits > kDay - 1000);
    CHECK(third.state.clock.timeOfDay().year == 1996);
}

TEST_CASE("snapshot: an older checkpoint version is refused by name")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    // The header of a version-26 checkpoint (the last whose ACE/ECM
    // provenance carried only the multiple-wait attribute): magic, then the
    // version.
    gzFile f = gzopen(scratch.checkpoint.string().c_str(), "wb");
    REQUIRE(f != nullptr);
    const unsigned char header[12] = {'S', '3', '6', 'C', 'K', 'P', 'T', 0, 26, 0, 0, 0};
    REQUIRE(gzwrite(f, header, sizeof header) == static_cast<int>(sizeof header));
    gzclose(f);
    std::string message;
    try {
        MachineSnapshot::load(scratch.checkpoint.string());
    } catch (const std::runtime_error& e) {
        message = e.what();
    }
    CHECK(message == "checkpoint version 26 predates the section index; this build reads version " +
                         std::to_string(MachineSnapshot::kVersion) + " only");
}

TEST_CASE("snapshot: a checkpoint that does not fit leaves the running machine alone")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    sim36::configuration::StationConfig console;
    console.role = "console";
    config.stations.push_back(console);

    // A good checkpoint of a console-only machine.
    std::filesystem::path good = scratch.dir / "good.s36";
    {
        Machine m(config);
        MachineSnapshot::save(good.string(), config, &m, 0);
    }
    // A bad one: its runtime record names a station its definition lacks,
    // so the record does not fit the machine the definition builds.
    std::filesystem::path bad = scratch.dir / "bad.s36";
    {
        auto wider = config;
        sim36::configuration::StationConfig display;
        display.address = 1;
        wider.stations.push_back(display);
        Machine m(wider);
        MachineSnapshot::save(bad.string(), config, &m, 0);
    }

    sim36::monitor::SimulatorSession session;
    // Native spelling on purpose: on Windows the path carries backslashes,
    // which the command line must pass through unchanged.
    session.execute("load snapshot " + good.string());
    const std::string volume = session.definition().volumePath;
    CHECK(volume != scratch.volume.string());   // the checkpoint's own media copy
    CHECK_THROWS_AS(session.execute("load snapshot " + bad.string()), sim36::monitor::MonitorError);
    // Same machine, same media: the failed load released nothing.
    CHECK(session.definition().volumePath == volume);
    CHECK(std::filesystem::exists(volume));
    CHECK_NOTHROW(session.execute("show cpu"));
}

TEST_CASE("snapshot: local printers are saved with their unfinished output and restored")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    sim36::configuration::StationConfig console;
    console.role = "console";
    config.stations.push_back(console);
    // The default 0.1: a printer listed on the monitor console.
    sim36::configuration::StationConfig lister;
    lister.address = 1;
    lister.role = "printer";
    lister.printerOutput = "console";
    config.stations.push_back(lister);
    // A job-directory printer part way through a job.
    sim36::configuration::StationConfig jobs;
    jobs.address = 2;
    jobs.role = "printer";
    jobs.printerOutput = "txtout";
    jobs.printerOutputPath = (scratch.dir / "jobs").string();
    config.stations.push_back(jobs);
    // A TN5250 printer that no client has connected to.
    sim36::configuration::StationConfig network;
    network.address = 3;
    network.role = "printer";
    config.stations.push_back(network);

    // "HELLO" with no new line: the line is still on the carriage.
    const std::vector<uint8_t> partial = {0xC8, 0xC5, 0xD3, 0xD3, 0xD6};
    Machine first(config);
    REQUIRE(first.findPrinter("0.1") != nullptr);
    REQUIRE(first.findPrinter("0.2") != nullptr);
    REQUIRE(first.findPrinter("0.1")->outputData(partial.data(), 0, static_cast<int>(partial.size())));
    REQUIRE(first.findPrinter("0.2")->outputData(partial.data(), 0, static_cast<int>(partial.size())));
    const auto listed = first.findPrinter("0.1")->backend().captureHostState();
    REQUIRE(listed.console.column == 5);

    REQUIRE_NOTHROW(MachineSnapshot::save(scratch.checkpoint.string(), config, &first, 0));
    MachineSnapshot::Loaded loaded = MachineSnapshot::load(scratch.checkpoint.string());
    REQUIRE(loaded.runtime != nullptr);

    Machine second(loaded.config);
    std::string failure;
    REQUIRE_MESSAGE(second.restoreCheckpoint(*loaded.runtime, failure), failure);
    const auto restored = second.findPrinter("0.1")->backend().captureHostState();
    CHECK(restored.console.cells == listed.console.cells);
    CHECK(restored.console.column == 5);
    CHECK(restored.console.line == listed.console.line);
    CHECK(restored.console.ideographic == listed.console.ideographic);
    CHECK(restored.console.pending == listed.console.pending);
    CHECK(second.findPrinter("0.2")->backend().captureHostState().job == partial);
    CHECK(second.findPrinter("0.2")->outputDataBytes() == 5);
}

TEST_CASE("snapshot: a load in the middle of a print job writes no job file")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    auto config = overlayConfig(scratch);
    sim36::configuration::StationConfig console;
    console.role = "console";
    sim36::configuration::StationConfig jobs;
    jobs.address = 2;
    jobs.role = "printer";
    jobs.printerOutput = "txtout";
    jobs.printerOutputPath = (scratch.dir / "jobs").string();
    config.stations = {console, jobs};
    const std::vector<uint8_t> half = {0xC8, 0xC1, 0xD3, 0xC6};
    const auto files = [&] {
        return std::distance(std::filesystem::directory_iterator(scratch.dir / "jobs"), std::filesystem::directory_iterator());
    };
    {
        Machine m(config);
        REQUIRE(m.findPrinter("0.2")->outputData(half.data(), 0, static_cast<int>(half.size())));
        MachineSnapshot::save(scratch.checkpoint.string(), config, &m, 0);
    }
    REQUIRE(files() == 1);   // that machine ended with its job
    {
        sim36::monitor::SimulatorSession session(config);
        session.execute("load snapshot " + scratch.checkpoint.string());
        CHECK(files() == 1);
    }
    CHECK(files() == 2);   // the restored machine still had the job
}

TEST_CASE("snapshot: a load keeps the session's listeners, not the saving session's")
{
    using sim36::monitor::MachineSnapshot;
    SnapshotScratch scratch;
    // Saved by a session on the default multiplexer address, with a
    // display listening on a port of its own.
    auto saved = overlayConfig(scratch);
    saved.stationMultiplex = true;
    saved.multiplexHost = "127.0.0.1";
    saved.multiplexPort = 2300;
    sim36::configuration::StationConfig console;
    console.role = "console";
    sim36::configuration::StationConfig display;
    display.address = 1;
    display.listenPort = 2301;
    saved.stations = {console, display};
    {
        Machine m(saved);
        MachineSnapshot::save(scratch.checkpoint.string(), saved, &m, 0);
    }
    REQUIRE(MachineSnapshot::load(scratch.checkpoint.string()).config.multiplexPort == 2300);

    // Loaded by a session whose operator moved the multiplexer.
    auto live = overlayConfig(scratch);
    live.stationMultiplex = true;
    live.multiplexHost = "127.0.0.1";
    live.multiplexPort = 25507;
    display.listenPort = 0;
    live.stations = {console, display};
    sim36::monitor::SimulatorSession session(live);
    REQUIRE(session.multiplexerEndpoint() == "127.0.0.1:25507");
    session.execute("load snapshot " + scratch.checkpoint.string());
    CHECK(session.definition().stationMultiplex);
    CHECK(session.definition().multiplexHost == "127.0.0.1");
    CHECK(session.definition().multiplexPort == 25507);
    CHECK(session.multiplexerEndpoint() == "127.0.0.1:25507");
    REQUIRE(session.definition().stations.size() == 2);
    CHECK(session.definition().stations[1].listenPort == 0);

    // The helper on its own: a station the live session lacks keeps the
    // record's address, since nothing else names one for it.
    auto restored = saved;
    sim36::configuration::StationConfig extra;
    extra.address = 2;
    extra.listenPort = 2302;
    restored.stations.push_back(extra);
    MachineSnapshot::keepHostBindings(restored, live);
    CHECK(restored.multiplexPort == 25507);
    CHECK(restored.stations[1].listenPort == 0);
    CHECK(restored.stations[2].listenPort == 2302);
}
