// An IPL of a machine that has run starts from the state a new machine's
// first IPL starts from, and keeps what the operator set up.  The volume is
// blank: the IPL builds low storage and the initial task, and no guest code
// runs.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/FakeCommLink.h"
#include "Devices/VirtualWorkstation.h"
#include "Machine/Machine.h"
#include "Monitor/MachineSnapshot.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/TaskWorkArea.h"
#include "Processors/MainStorageProcessor.h"
#include "TempPath.h"

using namespace sim36;
using devices::CommLines;
using devices::FakeCommLink;
using processors::controlstorage::As36ControlStorageProcessor;
using processors::controlstorage::GuestLowStorage;
using processors::controlstorage::TaskWorkAreaQueue;

namespace {

constexpr int kSectors = 8400;   // past phase 1 and the UDT mirror

struct IplMachine {
    std::filesystem::path volume;
    std::unique_ptr<machine::Machine> m;

    IplMachine()
    {
        volume = std::filesystem::temp_directory_path() /
                 ("sim36-second-ipl-" + test::processTag() + "-" +
                  std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        {
            std::ofstream out(volume, std::ios::binary);
            const std::vector<char> bytes(static_cast<std::size_t>(kSectors) * storage::DiskBackend::kSectorBytes, 0);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        configuration::EmulatorConfig cfg;
        cfg.volumePath = volume.string();
        cfg.volumeReadOnly = true;
        configuration::StationConfig console;
        console.role = "console";
        configuration::StationConfig display;
        display.address = 1;
        cfg.stations = {console, display};
        configuration::CommLineConfig line;
        line.line = 1;
        cfg.commLines = {line};
        m = std::make_unique<machine::Machine>(cfg);
        // Time stands still, so that two records of one state are equal.
        m->state.clock = machine::GuestClock([] { return 0LL; }, [] { return 5'000'000'000LL; });
    }
    IplMachine(const IplMachine&) = delete;
    IplMachine& operator=(const IplMachine&) = delete;
    ~IplMachine()
    {
        m.reset();
        std::filesystem::remove(volume);
    }

    // Everything a checkpoint carries: storage, registers, the control
    // processor, the devices, the stations and the printers.
    std::vector<uint8_t> record() const { return monitor::MachineSnapshot::writeDiagnosticRuntime(*m); }
};

// What a run leaves behind, put there without running one.
void leaveTraces(machine::Machine& m)
{
    machine::MachineState& g = m.state;
    std::fill(g.raw(), g.raw() + g.backingBytes(), static_cast<uint8_t>(0x5A));
    std::fill(std::begin(g.atr), std::end(g.atr), static_cast<uint16_t>(0x0123));
    g.msp.xr1 = 0x1234;
    g.msp.wr[3] = 0x5678;
    g.restoreM36Src(0x1111);

    As36ControlStorageProcessor& csp = m.nativeControlStorage();
    As36ControlStorageProcessor::CheckpointState s;
    std::string failure;
    REQUIRE(csp.captureCheckpoint(s, failure));
    s.pendingAsyncChildren = {0x8000};
    s.nativeTransferContinuations = {0x8000, 1, 0};
    s.redispatch = true;
    s.phase2SvatJobTask = 0x8000;
    s.phase2SvatDispatched = true;
    s.taskIdCounter = 0x40;
    s.requestBlockBeforeAttach = 0x8100;
    s.systemMeasurementEnabled = true;
    s.transferredTub = 0x8200;
    s.pendingTransferredTub = 0x8300;
    s.transferredAutoSignOn = s.pendingTransferAutoSignOn = s.lastTransferPostedGuestWork = true;
    s.actionStatusLow = 0x11;
    s.actionStatusHigh = 0x22;
    s.actionCoverage = {0x2D, 1, 2, 3, 4, 5, 6};
    s.wsPresentPairs = {1, 2};
    s.deferredWsInput = {1, 0, 1, 0xF1};
    s.directAreaWords = {821, 0x4321, 0};
    s.taskWorkAreaFree = {100, 10};
    s.workSpaces = {0x8400, 0};
    s.moduleStorageNext = 0x710000;
    s.currentTransientProgramBlock = 0x8500;
    s.displacedTransientImages = {0x8500, 1, 1, 1, 0xFF};
    s.moduleStoragePairs = {0x8500, 0x700000};
    s.workSpaceStoragePairs = {0x8400, 0x701000};
    s.workSpaceStoragePages = {0x8400, 1, 0x701000};
    s.moduleStorageSizePairs = {0x8500, 0x800};
    s.moduleStorageFree = {0x702000, 0x800};
    s.loadedMemberData = {0x8500, 100, 0x1000};
    s.loadedMemberNames = {"TEST"};
    s.hostDispatchPending = true;
    REQUIRE_MESSAGE(csp.restoreCheckpoint(s, failure), failure);

    devices::DeviceSet::PendingCheckpoint d = m.devices().capturePendingCheckpoint();
    d.controllerInvites = {0x8600};
    d.printerOutputs = {0x8700};
    d.activatedUnits = {0x01};
    d.nativeActiveUnits = d.configuredUnits = {0x01};
    REQUIRE_MESSAGE(m.devices().restorePendingCheckpoint(d, failure), failure);

    devices::VirtualWorkstation* display = m.findStation("0.1");
    REQUIRE(display != nullptr);
    display->tubAddress = 0x8800;
    const uint8_t screen[] = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x02, 0xC1};
    display->outputData(screen, 0, sizeof screen);
}

}  // namespace

TEST_CASE("second ipl: a machine that has run starts from a new machine's state")
{
    IplMachine rig;
    rig.m->reset();
    const std::vector<uint8_t> first = rig.record();

    leaveTraces(*rig.m);
    REQUIRE(rig.record() != first);
    rig.m->reset();
    CHECK(rig.record() == first);

    // And a third time.
    leaveTraces(*rig.m);
    rig.m->reset();
    CHECK(rig.record() == first);
}

TEST_CASE("second ipl: the task work area queue of the last run is gone")
{
    // SVC calls keep a chain they find at queue header 46, and the blocks it
    // names went with the system queue space.
    IplMachine rig;
    rig.m->reset();
    const int anchor = GuestLowStorage::queueHeader(TaskWorkAreaQueue::kAnchorHeader);
    const int fresh = rig.m->state.readAddr24(anchor);
    rig.m->state.writeAddr24(anchor, 0x00A120);
    rig.m->reset();
    CHECK(rig.m->state.readAddr24(anchor) == fresh);
}

TEST_CASE("second ipl: the operator's settings, the clock and the storage watches stay")
{
    IplMachine rig;
    machine::Machine& m = *rig.m;
    m.reset();
    m.msp().setBreakpoint(0x1C28, "here");
    m.msp().addPatch(0x1000, {});
    m.state.addWatch(0x0BB9, 0x0BBB);
    int seen = 0;
    m.state.onWatchWrite = [&seen](int, int, const std::vector<uint8_t>&, const std::vector<uint8_t>&) { seen++; };
    m.trace.flags = monitor::TraceSrc;
    m.state.clock.setTimeOfDay({1996, 9, 8, 12, 0, 0, 0});
    const long long epoch = m.state.clock.epochNanoseconds();
    devices::VirtualWorkstation* display = m.findStation("0.1");
    display->setOutputMode(devices::WorkstationOutputMode::WtdText);
    m.state.writeAddr24(0x0BB9, 0x00A120);
    CHECK(seen == 1);

    m.reset();
    CHECK(m.msp().breakpoints().count(0x1C28) == 1);
    CHECK(m.msp().patchList().size() == 1);
    CHECK(m.state.watchCount() == 1);
    CHECK(seen == 1);   // clearing storage is not a guest write
    CHECK(m.trace.flags == monitor::TraceSrc);
    CHECK(m.state.clock.epochNanoseconds() == epoch);
    CHECK(display->outputMode() == devices::WorkstationOutputMode::WtdText);
}

TEST_CASE("second ipl: a configured station is unconfigured again")
{
    IplMachine rig;
    rig.m->reset();
    devices::WorkStationSlot* slot = rig.m->devices().workStations().find(0x01);
    REQUIRE(slot != nullptr);
    const std::vector<uint8_t> built = slot->configurationRecord();
    slot->configure({0x01, 0x40, 0x11, 0x22, 0x33, 0x44});
    slot->displayDetached = true;
    slot->unitBlockAddress = 0x8800;
    REQUIRE(slot->configurationRecord() != built);
    rig.m->reset();
    CHECK(slot->configurationRecord() == built);
    CHECK_FALSE(slot->configured());
    CHECK_FALSE(slot->displayDetached);
    CHECK(slot->unitBlockAddress == 0);
}

TEST_CASE("second ipl: a communications line is closed and keeps its link")
{
    IplMachine rig;
    CommLines& comm = rig.m->devices().comm;
    auto fake = std::make_unique<FakeCommLink>("line1 fake");
    FakeCommLink* link = fake.get();
    comm.attachBackend(1, std::move(fake), nullptr);
    rig.m->reset();
    const std::vector<int> closed = comm.capture();

    // An open line: state, count and line number, then `open` and `enabled`.
    std::vector<int> open = closed;
    REQUIRE(open.size() > 4);
    REQUIRE(open[1] == 1);
    open[2] = open[3] = 1;
    std::string failure;
    REQUIRE_MESSAGE(comm.restore(open, failure), failure);
    REQUIRE(comm.capture() != closed);
    link->clearSent();
    rig.m->reset();
    CHECK(comm.capture() == closed);
    const std::vector<FakeCommLink::Call> calls = link->sent();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].op == FakeCommLink::Op::Terminate);
}
