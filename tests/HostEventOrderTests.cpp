// The host event chain's order on the console: a keystroke keeps its
// attention until the status path reports it.  It may be held as type-ahead,
// or its latch may rise between the status half and the attention half of
// one pass.
//
// The work-station controller keeps a fresh activation and a parked
// keystroke on separate latches: the activation is a one-shot bit set only
// by the power-on path, the keystroke sits in its own one-deep slot, and
// each controller pass reports one of them, the activation first.  A
// keystroke is never consumed as a power-on.  SIM/36 carries both edges on
// one attention latch, so these cases drive the two halves of the chain in
// the order the live driver runs them and check that the keystroke's latch
// survives every pass until its status reaches the unit block.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/TwinaxWorkstation.h"
#include "Devices/UnitBlock.h"
#include "Devices/VirtualWorkstation.h"
#include "Devices/WorkStationIob.h"
#include "Host/LocalTerminalSession.h"
#include "Host/StationBackend.h"
#include "Machine/HostWorkFlag.h"
#include "Machine/Machine.h"
#include "Monitor/MachineSnapshot.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/MspServiceHost.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Storage/DiskBackend.h"

namespace sim36::monitor {

struct HostEventTestAccess {
    using Csp = processors::controlstorage::As36ControlStorageProcessor;
    // One pass of the host event chain, in the live driver's order: the
    // status half of queued input first, then the attention latches.
    static void pass(MonitorCli& cli, Csp& csp)
    {
        statuses(cli, csp);
        attentions(cli, csp);
    }
    static void statuses(MonitorCli& cli, Csp& csp) { cli.deliverPendingInputStatuses(csp); }
    static void attentions(MonitorCli& cli, Csp& csp) { cli.deliverPendingAttentions(csp); }
    // ws_interactive: this station's one device-present has been delivered.
    static void markPresented(MonitorCli& cli, const std::string& id) { cli.wsPresented_.insert(id); }
    // One look of the run loop, as it ends when nothing was delivered.
    static void look(MonitorCli& cli, Csp& csp, const std::function<void()>& during = {})
    {
        begin(cli, csp);
        pass(cli, csp);
        if (during) during();
        cli.hostEventsOpen_ = cli.hostEventsRemain(csp);
    }
    static void begin(MonitorCli& cli, Csp& csp)
    {
        cli.negotiationOpen_ = false;
        cli.m_.takeHostWork();
        csp.noteHostLook();
    }
    static bool due(const MonitorCli& cli, const Csp& csp) { return cli.hostLookDue(csp); }
    static void signOnStage(MonitorCli& cli, int stage) { cli.consoleSignOnStage_ = stage; }
    static void step(MonitorCli& cli, bool on) { cli.stepping_ = on; }
    static void start(MonitorCli& cli) { cli.startExecution({"start"}); }
    static void stop(MonitorCli& cli) { cli.stopExecution({"stop"}); }
};

}  // namespace sim36::monitor

using namespace sim36;
using host::WorkstationBackend;
using host::WorkstationOpcode;
using host::WorkstationRecord;
using host::WorkstationRecordFlags;
using processors::controlstorage::TaskBlock;

namespace {

// Guest addresses for the station's unit block and the task that owns it.
// The machine is never IPLed, so nothing else lives there.
constexpr int kStationTub = 0x9000;
constexpr int kOwnerTask = 0x9200;

// A machine with the console at 0.0 and, on request, an ordinary display
// at 0.1.  `station` and `terminal` are the one under test: the console, or
// the display when there is one.
struct StationMachine {
    monitor::Tracer trace;
    std::filesystem::path volume;
    machine::Machine::SessionBackends backends;
    WorkstationBackend* terminal = nullptr;
    std::unique_ptr<machine::Machine> m;
    devices::VirtualWorkstation* station = nullptr;

    explicit StationMachine(bool display = false, bool wsInteractive = false)
    {
        // A blank volume in the test's working directory: the machine only
        // opens it.
        volume = std::filesystem::current_path() /
                 ("sim36-host-event-order-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        {
            std::vector<char> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
            std::ofstream out(volume, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        }
        configuration::EmulatorConfig cfg;
        cfg.volumePath = volume.string();
        cfg.volumeReadOnly = true;
        cfg.wsInteractive = wsInteractive;
        configuration::StationConfig consoleStation;
        consoleStation.role = "console";
        cfg.stations = {consoleStation};
        if (display) {
            configuration::StationConfig displayStation;
            displayStation.address = 1;
            cfg.stations.push_back(displayStation);
        }

        auto doorbell = [this] {
            if (m) m->signalNativeEvent();
        };
        auto console = std::make_unique<WorkstationBackend>("127.0.0.1", 0, "station 0.0", &trace, doorbell);
        console->attachConsole();
        terminal = console.get();
        backends["0.0"] = std::move(console);
        if (display) {
            auto backend = std::make_unique<WorkstationBackend>("127.0.0.1", 0, "station 0.1", &trace, doorbell);
            terminal = backend.get();
            backends["0.1"] = std::move(backend);
        }
        m = std::make_unique<machine::Machine>(cfg, &backends);
        const std::string id = display ? "0.1" : "0.0";
        station = m->findStation(id);
        REQUIRE(station != nullptr);

        // The station's terminal unit block, as SSP builds it: eyecatcher,
        // display class, its unit, and the job task that owns the station.
        machine::MachineState& g = m->state;
        REQUIRE(kOwnerTask + 0x40 < g.backingBytes());
        g.writeHalf(kStationTub, devices::WorkStationIob::kUnitBlockEyecatcher);
        g.writeByte(kStationTub + devices::WorkStationIob::kOffClass, 0xC0);
        g.writeByte(kStationTub + devices::WorkStationIob::kOffUnitAddress, display ? 0x01 : 0x00);
        g.writeAddr24(kStationTub + devices::UnitBlock::kOffOwningJobTask, kOwnerTask);
        g.writeHalf(kOwnerTask, TaskBlock::kEyecatcher);
        setOwnerWaiting(false);
        station->tubAddress = kStationTub;
    }

    ~StationMachine()
    {
        m.reset();
        backends.clear();
        std::filesystem::remove(volume);
    }

    void setOwnerWaiting(bool waiting)
    {
        const uint8_t state = m->state.readByte(kOwnerTask + TaskBlock::kOffState);
        m->state.writeByte(kOwnerTask + TaskBlock::kOffState,
                           static_cast<uint8_t>(waiting ? (state | 0x80) : (state & 0x7F)));
    }

    // The AID the status path wrote into the unit block's action status
    // image (TU+0x13 flag, +0x14 AID), or 0 when none has been reported.
    uint8_t reportedAid() const
    {
        if ((m->state.readByte(kStationTub + 0x13) & 0x10) == 0) return 0;
        return m->state.readByte(kStationTub + 0x14);
    }
};

WorkstationRecord enter()
{
    return WorkstationRecord(WorkstationOpcode::PutGet, WorkstationRecordFlags::None,
                             {uint8_t{0x06}, uint8_t{0x3E}, uint8_t{0xF1}});
}

// The keystroke is parked: its AID has not been reported and it still owns
// the latch the status path retries on.
void checkParked(const StationMachine& c)
{
    CHECK(c.reportedAid() == 0);
    CHECK(c.station->inputStatusPending());
    CHECK(c.station->attentionPending());
}

// The keystroke's AID reached the unit block and its latch is consumed.
void checkReported(const StationMachine& c)
{
    CHECK(c.reportedAid() == 0xF1);
    CHECK_FALSE(c.station->inputStatusPending());
    CHECK_FALSE(c.station->attentionPending());
}

// Passes while the owning task runs keep the keystroke parked; once the
// task waits, the next pass reports it.
void holdThenReport(StationMachine& c, monitor::MonitorCli& cli,
                    processors::controlstorage::As36ControlStorageProcessor& csp)
{
    for (int n = 0; n < 3; n++) {
        monitor::HostEventTestAccess::pass(cli, csp);
        checkParked(c);
    }
    c.setOwnerWaiting(true);
    monitor::HostEventTestAccess::pass(cli, csp);
    checkReported(c);
}

}  // namespace

TEST_CASE("host events: a console keystroke held as type-ahead is not consumed as the console's power-on")
{
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();

    // The client answers the panel as soon as its keyboard unlocks, while
    // the owning task is still between its Put and its read.
    c.terminal->injectInput(enter());
    REQUIRE(c.station->attentionPending());
    REQUIRE(c.station->inputStatusPending());

    // Every pass while the owner runs holds the status, and the keystroke
    // keeps its latch: it is parked, not taken as a device-present edge.
    // When the owner reaches its read, the next pass reports it and only
    // then is the latch consumed.
    holdThenReport(c, cli, csp);
}

TEST_CASE("host events: a console keystroke whose attention rises between the two halves of a pass is not lost")
{
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();
    // The console task waits for its read, so nothing holds the status.
    c.setOwnerWaiting(true);

    // The guest thread reaches a preemption point and runs the status half
    // first.  The client's reader thread has not raised the latch yet, so
    // there is nothing to report.
    monitor::HostEventTestAccess::statuses(cli, csp);
    // Now the reader thread publishes the keystroke and raises its latch,
    // before the same pass reaches the attention half.
    c.terminal->injectInput(enter());
    monitor::HostEventTestAccess::attentions(cli, csp);
    // The attention half saw a latch whose status has not been reported.
    // The latch belongs to the keystroke, not to a console power-on.
    checkParked(c);

    // The next pass reports it.
    monitor::HostEventTestAccess::pass(cli, csp);
    checkReported(c);
}

TEST_CASE("host events: an Attention key does not take the latch of a keystroke still held as type-ahead")
{
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();

    c.terminal->injectInput(enter());
    c.terminal->injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::Attention, {}));
    REQUIRE(c.station->attentionPending());

    // The Attention is delivered on its own path; the held keystroke keeps
    // its latch for the status path's retry.
    monitor::HostEventTestAccess::pass(cli, csp);
    WorkstationRecordFlags flags;
    CHECK_FALSE(c.terminal->tryTakeUnsolicitedRequest(flags));
    checkParked(c);

    c.setOwnerWaiting(true);
    monitor::HostEventTestAccess::pass(cli, csp);
    checkReported(c);
}

TEST_CASE("host events: after an inquiry the keys go to the unit block SSP has put back")
{
    constexpr int kInquiryTub = 0x9400, kData = 0x9600, kRequestBlock = 0x9700;
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();
    machine::MachineState& g = c.m->state;
    c.setOwnerWaiting(true);

    // The job's Put with invite waits on its unit block, which is also the IOB.
    g.writeByte(kData, 0x04);
    g.writeByte(kData + 1, 0x11);
    g.writeByte(kStationTub + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPutWithInvite);
    g.writeAddr24(kStationTub + devices::WorkStationIob::kOffDataBuffer, kData);
    g.writeHalf(kStationTub + devices::WorkStationIob::kOffLength, 4);
    processors::controlstorage::RequestBlock::writeXr1(g, kRequestBlock, kStationTub);
    processors::controlstorage::SvcRequest request;
    request.r = 0x43;
    request.requestBlock = kRequestBlock;
    REQUIRE(c.m->devices().deviceSvc(request));
    REQUIRE(c.m->devices().awaitsInput(kStationTub));

    // The inquiry's own block: the last one a request named.
    g.writeHalf(kInquiryTub, devices::WorkStationIob::kUnitBlockEyecatcher);
    g.writeByte(kInquiryTub + devices::WorkStationIob::kOffClass, 0xC0);
    c.m->devices().recordUnitBlock(0x00, kInquiryTub);
    REQUIRE(c.station->tubAddress == kInquiryTub);
    using processors::controlstorage::GuestLowStorage;
    const int head = GuestLowStorage::queueHeader(GuestLowStorage::kSharedUnitBlockQueue);

    // While it is on the queue, keys are the inquiry's.
    g.writeAddr24(head, kInquiryTub);
    csp.followStationUnitBlock(0x00, c.station->tubAddress);
    CHECK(c.station->tubAddress == kInquiryTub);

    g.writeAddr24(head, kStationTub);
    c.terminal->injectInput(enter());
    monitor::HostEventTestAccess::statuses(cli, csp);
    CHECK(c.station->tubAddress == kStationTub);
    checkReported(c);
}

TEST_CASE("host events: with ws_interactive, a presented display's held keystroke keeps its attention")
{
    StationMachine c(true, true);
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();
    // The display's one device-present was delivered earlier.
    monitor::HostEventTestAccess::markPresented(cli, "0.1");

    // A keystroke arrives while the owning task is between its Put and its
    // read: its status is held.  The latch is the keystroke's, not a
    // second present.
    c.terminal->injectInput(enter());
    holdThenReport(c, cli, csp);
}

TEST_CASE("host events: a display switched on again waits until the guest has its unit block back")
{
    StationMachine f(true);
    monitor::MonitorCli cli(*f.m);
    auto* csp = dynamic_cast<processors::controlstorage::As36ControlStorageProcessor*>(&f.m->controlProcessor());
    REQUIRE(csp != nullptr);
    auto client = std::make_shared<host::LocalTerminalSession>("station 0.1", &f.trace);
    REQUIRE(f.terminal->adoptSession(client));
    f.terminal->takeAttentionPending();
    REQUIRE(f.terminal->powerCycle());
    // The unit block has no owner chain, as while SSP ends the old session.
    REQUIRE(csp->resolveConfiguredTubByUnit(0x01) == 0);
    monitor::HostEventTestAccess::pass(cli, *csp);
    CHECK_FALSE(f.terminal->powerOffPending());
    CHECK(f.terminal->attentionPending());
    monitor::HostEventTestAccess::pass(cli, *csp);
    CHECK(f.terminal->attentionPending());
}

TEST_CASE("host events: a rung doorbell stays pending until the driver loop consumes it")
{
    // `wait idle` reads this: a parked guest whose doorbell has rung is
    // about to run, so it is not idle yet.
    StationMachine c;
    CHECK_FALSE(c.m->nativeEventPending());
    c.m->signalNativeEvent();
    CHECK(c.m->nativeEventPending());
    CHECK(c.m->waitForNativeEvent(0));
    CHECK_FALSE(c.m->nativeEventPending());
    CHECK_FALSE(c.m->waitForNativeEvent(0));
}

// ---- the run loop looks only when there is something to see --------------

TEST_CASE("host work flag: raised at first, cleared by the look, raised again during it")
{
    machine::HostWorkFlag flag;
    CHECK(flag.pending());
    CHECK(flag.take());
    CHECK_FALSE(flag.pending());
    CHECK_FALSE(flag.take());
    flag.raise();
    CHECK(flag.take());
    flag.raise();   // the look is under way
    CHECK(flag.pending());
}

TEST_CASE("host work flag: no event of two threads is left behind")
{
    constexpr int kEach = 20000;
    machine::HostWorkFlag flag;
    std::mutex gate;
    std::deque<int> queue;
    const auto produce = [&] {
        for (int n = 0; n < kEach; n++) {
            {
                std::lock_guard<std::mutex> lock(gate);
                queue.push_back(n);
            }
            flag.raise();
        }
    };
    std::thread a(produce), b(produce);
    int seen = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (seen < 2 * kEach && std::chrono::steady_clock::now() < deadline) {
        if (!flag.pending()) continue;
        flag.take();
        std::lock_guard<std::mutex> lock(gate);
        seen += static_cast<int>(queue.size());
        queue.clear();
    }
    a.join();
    b.join();
    CHECK(seen == 2 * kEach);
}

TEST_CASE("host work: an event during the look brings another look")
{
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();
    using Access = monitor::HostEventTestAccess;
    c.setOwnerWaiting(true);

    CHECK(Access::due(cli, csp));   // a new machine
    Access::look(cli, csp);
    CHECK_FALSE(Access::due(cli, csp));

    // The key comes when the look has passed its station.
    Access::look(cli, csp, [&] { c.terminal->injectInput(enter()); });
    CHECK(Access::due(cli, csp));
    Access::look(cli, csp);
    checkReported(c);
    Access::look(cli, csp);
    CHECK_FALSE(Access::due(cli, csp));
}

TEST_CASE("host work: a key held as type-ahead is offered at every point")
{
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();
    using Access = monitor::HostEventTestAccess;

    c.terminal->injectInput(enter());
    for (int n = 0; n < 3; n++) {
        Access::look(cli, csp);
        checkParked(c);
        CHECK(Access::due(cli, csp));
    }
    c.setOwnerWaiting(true);
    Access::look(cli, csp);
    checkReported(c);
}

TEST_CASE("host work: what makes a look due without a doorbell")
{
    StationMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();
    using Access = monitor::HostEventTestAccess;
    Access::look(cli, csp);
    REQUIRE_FALSE(Access::due(cli, csp));

    SUBCASE("a supervisor call")
    {
        processors::controlstorage::SvcRequest request;
        request.r = 0xFF;
        (void)csp.svc(request);
        CHECK(Access::due(cli, csp));
    }
    SUBCASE("a step, which is cancelled without a doorbell")
    {
        Access::step(cli, true);
        Access::look(cli, csp);
        CHECK(Access::due(cli, csp));
        Access::step(cli, false);
        Access::look(cli, csp);
        CHECK_FALSE(Access::due(cli, csp));
    }
    SUBCASE("the console's sign-on statement")
    {
        c.m->config.listenerAutoSignOn = c.m->config.consoleSignOnStatement = true;
        c.station->tubAddress = 0;
        Access::signOnStage(cli, 1);
        Access::look(cli, csp);
        CHECK(Access::due(cli, csp));
    }
    SUBCASE("a machine that is reset")
    {
        c.m->takeHostWork();
        c.m->reset();
        CHECK(c.m->hostWorkPending());
    }
    SUBCASE("a checkpoint load")
    {
        const std::string file = c.volume.string() + ".s36";
        monitor::MachineSnapshot::save(file, c.m->config, c.m.get(), 0);
        monitor::MachineSnapshot::Loaded loaded = monitor::MachineSnapshot::load(file);
        REQUIRE(loaded.runtime != nullptr);
        c.m->takeHostWork();
        std::string failure;
        CHECK_MESSAGE(c.m->restoreCheckpoint(*loaded.runtime, failure), failure);
        CHECK(c.m->hostWorkPending());
        std::error_code ec;
        std::filesystem::remove_all(loaded.mediaDirectory, ec);
        std::filesystem::remove(file, ec);
    }
    SUBCASE("the doorbell, and the parked loop leaves it raised")
    {
        c.m->signalNativeEvent();
        CHECK(c.m->waitForNativeEvent(0));
        CHECK(Access::due(cli, csp));
    }
}

// Each producer makes its event visible before it rings, or the look the
// bell brings would find nothing.
TEST_CASE("host work: a display's event is there when its bell rings")
{
    monitor::Tracer trace;
    WorkstationBackend* ringing = nullptr;
    int rings = 0, seen = 0;
    const auto bell = [&] {
        rings++;
        if (ringing->attentionPending() || ringing->powerOffPending() || ringing->unsolicitedRequestPending()) seen++;
    };
    WorkstationBackend display("127.0.0.1", 0, "display", &trace, bell);
    WorkstationBackend console("127.0.0.1", 0, "console", &trace, bell);
    console.attachConsole();
    const auto settle = [&](WorkstationBackend& b) {
        WorkstationRecordFlags flags;
        b.takeAttentionPending();
        b.takePowerOffPending();
        b.tryTakeUnsolicitedRequest(flags);
        ringing = &b;
        rings = seen = 0;
    };
    const auto rang = [&] { return rings > 0 && seen == rings; };

    settle(display);
    auto client = std::make_shared<host::LocalTerminalSession>("display", &trace);
    REQUIRE(display.adoptSession(client));
    CHECK(rang());
    settle(display);
    display.injectInput(enter());
    CHECK(rang());
    settle(display);
    display.injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::SystemRequest, {}));
    CHECK(rang());
    CHECK(display.unsolicitedRequestPending());
    settle(display);
    REQUIRE(display.powerCycle());
    CHECK(rang());
    settle(display);
    display.clearForPowerOff();   // present again
    CHECK(rang());
    settle(display);
    client->dispose();
    CHECK(rang());

    settle(console);
    REQUIRE(console.injectConsoleInput(0xF1));
    CHECK(rang());
    settle(console);
    REQUIRE(console.injectConsoleControl(WorkstationRecordFlags::Attention));
    CHECK(rang());
    settle(console);
    REQUIRE(console.sendSaveScreen());
    CHECK(rings > 0);
    CHECK(console.pendingSaveScreens() == 1);
    CHECK_FALSE(console.saveAnswerAwaited());
    settle(console);
    REQUIRE(console.sendReadScreen());
    CHECK(rings > 0);
    CHECK(console.pendingReadScreens() == 1);
}

TEST_CASE("host work: a twinax display's event is there when its bell rings")
{
    monitor::Tracer trace;
    WorkstationBackend idle("127.0.0.1", 0, "idle", &trace, [] {});
    configuration::StationConfig cfg;
    cfg.address = 1;
    devices::TwinaxWorkstation* ringing = nullptr;
    int rings = 0, seen = 0;
    devices::TwinaxWorkstation display(cfg, true, idle, trace, [&] {
        rings++;
        if (ringing->hostEventPending()) seen++;
    });
    ringing = &display;
    CHECK_FALSE(display.hostEventPending());
    display.found(0x00);
    CHECK(rings == 1);
    CHECK(seen == 1);
    CHECK(display.takeAttentionPending());
    CHECK_FALSE(display.hostEventPending());
    display.lost();
    CHECK(rings == 2);
    CHECK(seen == 2);
    CHECK(display.takePowerOffPending());
    CHECK_FALSE(display.hostEventPending());
}

TEST_CASE("host work: a guest that only computes is reached by commands, keys and stop")
{
    constexpr int kLoop = 0x9400;
    StationMachine c;
    c.setOwnerWaiting(true);
    machine::MachineState& g = c.m->state;
    // Jump to the next instruction, and back: no supervisor call.
    const uint8_t code[] = {0xF2, 0x87, 0x00, 0xF1, 0x87, 0x06};
    for (int n = 0; n < 6; n++) g.writeByte(kLoop + n, code[n]);
    g.msp.iar = kLoop;
    monitor::MonitorCli cli(*c.m);
    using Access = monitor::HostEventTestAccess;
    Access::start(cli);

    for (int n = 0; n < 200; n++) {
        long long at = -1;
        cli.runOnGuestThread([&] { at = c.m->msp().instructionsExecuted(); });
        CHECK(at >= 0);
    }
    bool reported = false;
    c.terminal->injectInput(enter());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!reported && std::chrono::steady_clock::now() < deadline)
        cli.runOnGuestThread([&] { reported = c.reportedAid() == 0xF1; });
    CHECK(reported);
    const auto before = std::chrono::steady_clock::now();
    Access::stop(cli);
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(10));
    CHECK_FALSE(c.m->msp().stopped());
}
