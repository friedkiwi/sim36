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

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/UnitBlock.h"
#include "Devices/VirtualWorkstation.h"
#include "Devices/WorkStationIob.h"
#include "Host/StationBackend.h"
#include "Machine/Machine.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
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
};

}  // namespace sim36::monitor

using namespace sim36;
using host::WorkstationBackend;
using host::WorkstationOpcode;
using host::WorkstationRecord;
using host::WorkstationRecordFlags;
using processors::controlstorage::TaskBlock;

namespace {

// Guest addresses for the console's unit block and the task that owns it.
// The machine is never IPLed, so nothing else lives there.
constexpr int kConsoleTub = 0x9000;
constexpr int kOwnerTask = 0x9200;

struct ConsoleMachine {
    monitor::Tracer trace;
    std::filesystem::path volume;
    machine::Machine::SessionBackends backends;
    WorkstationBackend* console = nullptr;
    std::unique_ptr<machine::Machine> m;
    devices::VirtualWorkstation* station = nullptr;

    ConsoleMachine()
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
        configuration::StationConfig consoleStation;
        consoleStation.role = "console";
        cfg.stations = {consoleStation};

        auto backend = std::make_unique<WorkstationBackend>("127.0.0.1", 0, "station 0.0", &trace, [] {
            // Nothing to wake: the test drives every pass itself.
        });
        backend->attachConsole();
        console = backend.get();
        backends["0.0"] = std::move(backend);
        m = std::make_unique<machine::Machine>(cfg, &backends);
        for (auto& s : m->stations())
            if (s->isConsole()) station = s.get();
        REQUIRE(station != nullptr);

        // The console's terminal unit block, as SSP builds it: eyecatcher,
        // display class, unit 00, and the job task that owns the station.
        machine::MachineState& g = m->state;
        REQUIRE(kOwnerTask + 0x40 < g.backingBytes());
        g.writeHalf(kConsoleTub, devices::WorkStationIob::kUnitBlockEyecatcher);
        g.writeByte(kConsoleTub + devices::WorkStationIob::kOffClass, 0xC0);
        g.writeByte(kConsoleTub + devices::WorkStationIob::kOffUnitAddress, 0x00);
        g.writeAddr24(kConsoleTub + devices::UnitBlock::kOffOwningJobTask, kOwnerTask);
        g.writeHalf(kOwnerTask, TaskBlock::kEyecatcher);
        setOwnerWaiting(false);
        station->tubAddress = kConsoleTub;
    }

    ~ConsoleMachine()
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
        if ((m->state.readByte(kConsoleTub + 0x13) & 0x10) == 0) return 0;
        return m->state.readByte(kConsoleTub + 0x14);
    }
};

WorkstationRecord enter()
{
    return WorkstationRecord(WorkstationOpcode::PutGet, WorkstationRecordFlags::None,
                             {uint8_t{0x06}, uint8_t{0x3E}, uint8_t{0xF1}});
}

}  // namespace

TEST_CASE("host events: a console keystroke held as type-ahead is not consumed as the console's power-on")
{
    ConsoleMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();

    // The client answers the panel as soon as its keyboard unlocks, while
    // the owning task is still between its Put and its read.
    c.console->injectInput(enter());
    REQUIRE(c.station->attentionPending());
    REQUIRE(c.station->inputStatusPending());

    // Every pass while the owner runs holds the status, and the keystroke
    // keeps its latch: it is parked, not taken as a device-present edge.
    for (int n = 0; n < 3; n++) {
        monitor::HostEventTestAccess::pass(cli, csp);
        CHECK(c.reportedAid() == 0);
        CHECK(c.station->inputStatusPending());
        CHECK(c.station->attentionPending());
    }

    // The owner reaches its read: the next pass reports the keystroke and
    // only then is the latch consumed.
    c.setOwnerWaiting(true);
    monitor::HostEventTestAccess::pass(cli, csp);
    CHECK(c.reportedAid() == 0xF1);
    CHECK_FALSE(c.station->inputStatusPending());
    CHECK_FALSE(c.station->attentionPending());
}

TEST_CASE("host events: a console keystroke whose attention rises between the two halves of a pass is not lost")
{
    ConsoleMachine c;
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
    c.console->injectInput(enter());
    monitor::HostEventTestAccess::attentions(cli, csp);
    // The attention half saw a latch whose status has not been reported.
    // The latch belongs to the keystroke, not to a console power-on.
    CHECK(c.station->attentionPending());
    CHECK(c.station->inputStatusPending());
    CHECK(c.reportedAid() == 0);

    // The next pass reports it.
    monitor::HostEventTestAccess::pass(cli, csp);
    CHECK(c.reportedAid() == 0xF1);
    CHECK_FALSE(c.station->inputStatusPending());
    CHECK_FALSE(c.station->attentionPending());
}

TEST_CASE("host events: an Attention key does not take the latch of a keystroke still held as type-ahead")
{
    ConsoleMachine c;
    monitor::MonitorCli cli(*c.m);
    auto& csp = c.m->nativeControlStorage();

    c.console->injectInput(enter());
    c.console->injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::Attention, {}));
    REQUIRE(c.station->attentionPending());

    // The Attention is delivered on its own path; the held keystroke keeps
    // its latch for the status path's retry.
    monitor::HostEventTestAccess::pass(cli, csp);
    WorkstationRecordFlags flags;
    CHECK_FALSE(c.console->tryTakeUnsolicitedRequest(flags));
    CHECK(c.station->inputStatusPending());
    CHECK(c.station->attentionPending());

    c.setOwnerWaiting(true);
    monitor::HostEventTestAccess::pass(cli, csp);
    CHECK(c.reportedAid() == 0xF1);
    CHECK_FALSE(c.station->attentionPending());
}
