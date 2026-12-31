// Register ownership: whose registers are live in the MSP, and the only
// boundaries at which they move.  A two-task control processor: task A is
// running, task B waits on a general-wait condition with its own request
// block, and both are on the ready list's chain when ready.
#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/WorkStationIob.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Storage/DiskBackend.h"
#include "TempPath.h"

namespace sim36::processors::controlstorage {

// The test's view of the private owner operations.
struct LiveOwnerTestAccess {
    static void readyQueueInsert(As36ControlStorageProcessor& c, int tb) { c.readyQueueInsert(tb, 0xC7); }
    static void post(As36ControlStorageProcessor& c, int tb, uint8_t conditions)
    {
        // What completeToTask does after queueing its element.
        c.postTaskBlock(tb, conditions, "test post");
        c.dispatchIfRequested("test post");
    }
    static bool reloadOver(As36ControlStorageProcessor& c, int tb, int rb)
    {
        return c.enterSavedContext(tb, rb, "test reload");
    }
    static void park(As36ControlStorageProcessor& c, const std::string& why)
    {
        c.mainStorage().halt(why);
        c.setLiveOwner(As36ControlStorageProcessor::LiveOwnerState::Idle, 0);
    }
};

}  // namespace sim36::processors::controlstorage

using namespace sim36;
using namespace sim36::processors::controlstorage;
using Owner = As36ControlStorageProcessor::LiveOwnerState;

namespace {

struct OwnerVolume {
    std::filesystem::path path;
    OwnerVolume()
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-owner-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    OwnerVolume(const OwnerVolume&) = delete;
    OwnerVolume& operator=(const OwnerVolume&) = delete;
    ~OwnerVolume() { std::filesystem::remove(path); }
};

struct TwoTaskCsp {
    static constexpr int kTaskA = 0x1000, kRbA = 0x1100;
    static constexpr int kTaskB = 0x1200, kRbB = 0x1300;
    static constexpr uint16_t kIarA = 0x2345, kIarB = 0x3456;
    static constexpr uint16_t kXr1A = 0x0AAA, kXr1B = 0x0BBB;

    OwnerVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state{128 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadOnly};
    devices::DeviceSet devices{state, disk, trace};
    As36ControlStorageProcessor csp{state, config, devices, disk, trace};

    TwoTaskCsp()
    {
        std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
        std::string failure;
        REQUIRE(csp.restoreCheckpointMemory(memory, kTaskA, kRbA, failure));
        task(kTaskA, kRbA, 0x40);
        task(kTaskB, kRbB, 0x80);   // B outranks A once it is ready
        // B's save area: where it resumes when it is dispatched.
        state.writeHalf(kRbB + RequestBlock::kOffIar, kIarB);
        state.writeHalf(kRbB + RequestBlock::kOffXr1Low, kXr1B);
        // A is the running task and the only ready one; B waits on a
        // general-wait condition.
        LiveOwnerTestAccess::readyQueueInsert(csp, kTaskA);
        state.writeAddr24(GuestLowStorage::queueHeader(37), kTaskA);
        state.writeByte(kTaskB + TaskBlock::kOffState, 0x80);
        state.writeByte(kTaskB + TaskBlock::kOffStat2, 0x20);
        // A's live registers, newer than its save area.
        state.msp.iar = kIarA;
        state.msp.xr1 = kXr1A;
    }

    void task(int tb, int rb, uint8_t priority)
    {
        state.writeHalf(tb, TaskBlock::kEyecatcher);
        state.writeAddr24(tb + TaskBlock::kOffRequestBlock, rb);
        state.writeByte(tb + TaskBlock::kOffPriority, priority);
        state.writeHalf(rb, GuestLowStorage::kEyeRequestBlock);
    }

    As36ControlStorageProcessor::LiveOwner owner() const { return csp.liveOwner(); }
};

}  // namespace

TEST_CASE("a post while a task runs readies its target and leaves the live registers alone")
{
    TwoTaskCsp m;
    REQUIRE(m.owner().state == Owner::Running);
    REQUIRE(m.owner().requestBlock == TwoTaskCsp::kRbA);

    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);

    CHECK((m.state.readByte(TwoTaskCsp::kTaskB + TaskBlock::kOffState) & 0x80) == 0);
    CHECK(m.csp.hostDispatchPending());
    // Nothing switched and nothing moved: A still runs from its live
    // registers, its save area was not written, and B was not loaded.
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskA);
    CHECK(m.owner().state == Owner::Running);
    CHECK(m.owner().requestBlock == TwoTaskCsp::kRbA);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    CHECK(m.state.msp.xr1 == TwoTaskCsp::kXr1A);
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar) == 0);
}

TEST_CASE("a pending dispatch at a preemption point spills the running task, then loads the incoming one")
{
    TwoTaskCsp m;
    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);
    REQUIRE(m.csp.mainStorage().atPreemptionPoint());

    CHECK(m.csp.dispatchAtHostBoundary("test preemption point"));

    CHECK_FALSE(m.csp.hostDispatchPending());
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskB);
    CHECK(m.csp.currentRequestBlock() == TwoTaskCsp::kRbB);
    // Saved first: A's live registers are in A's block ...
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar) == TwoTaskCsp::kIarA);
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffXr1Low) == TwoTaskCsp::kXr1A);
    // ... then loaded: B's block is live and B owns the processor.
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarB);
    CHECK(m.state.msp.xr1 == TwoTaskCsp::kXr1B);
    CHECK(m.owner().state == Owner::Running);
    CHECK(m.owner().requestBlock == TwoTaskCsp::kRbB);
    CHECK_FALSE(m.csp.mainStorage().stopped());
}

TEST_CASE("a task that disabled dispatching keeps the processor until it enables it again")
{
    TwoTaskCsp m;
    m.state.msp.setPmr(0x80);   // LPMR 80 80: SA21-9436 1-29, bit 0 on = dispatching disabled
    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);

    // B outranks A and is ready, but A keeps running and the request waits.
    CHECK(m.csp.dispatchAtHostBoundary("test preemption point"));
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskA);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    CHECK(m.csp.hostDispatchPending());

    m.state.msp.setPmr(0x00);   // LPMR 80 00
    CHECK(m.csp.dispatchAtHostBoundary("test preemption point"));
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskB);
    CHECK_FALSE(m.csp.hostDispatchPending());
}

TEST_CASE("the dispatching switch belongs to the task: rb+19 bit 0x80 keeps it across a switch")
{
    TwoTaskCsp m;
    // B was suspended with dispatching disabled and not privileged.
    m.state.writeByte(TwoTaskCsp::kRbB + RequestBlock::kOffPrivilege, 0x81);
    m.state.writeByte(TwoTaskCsp::kRbA + RequestBlock::kOffPrivilege, 0x80);   // stale: A runs with it enabled
    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);
    REQUIRE(m.csp.dispatchAtHostBoundary("test preemption point"));
    REQUIRE(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskB);

    CHECK((m.state.readByte(TwoTaskCsp::kRbA + RequestBlock::kOffPrivilege) & 0x81) == 0);
    CHECK_FALSE(m.state.msp.taskDispatchingEnabled());
    CHECK_FALSE(m.state.msp.privileged());
}

TEST_CASE("a post at the idle park dispatches its target and loads its registers at the resume")
{
    TwoTaskCsp m;
    // A waits as well and the machine parks: nothing is live.
    m.state.writeByte(TwoTaskCsp::kTaskA + TaskBlock::kOffState, 0x80);
    m.state.writeAddr24(GuestLowStorage::queueHeader(40), 0);
    LiveOwnerTestAccess::park(m.csp, "no task ready");
    REQUIRE(m.csp.idleEventWait());
    m.state.msp.iar = 0x7777;   // whatever the MSP last held belongs to nobody

    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);
    CHECK(m.csp.hostDispatchPending());
    CHECK(m.state.msp.iar == 0x7777);   // the post itself loads nothing

    CHECK(m.csp.prepareResumeFromIdle("test idle resume"));
    CHECK_FALSE(m.csp.idleEventWait());
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskB);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarB);
    CHECK(m.state.msp.xr1 == TwoTaskCsp::kXr1B);
    CHECK(m.owner().state == Owner::Running);
    CHECK(m.owner().requestBlock == TwoTaskCsp::kRbB);
    // A was not running, so nothing was spilled into its block.
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar) == 0);
}

TEST_CASE("a task woken at the park after it was the last to run re-enters from its own block")
{
    TwoTaskCsp m;
    // A waits (SVC 00) with nothing else ready: the call parks the machine
    // and loads nothing at its close.
    m.state.writeAddr24(GuestLowStorage::queueHeader(40), 0);
    LiveOwnerTestAccess::readyQueueInsert(m.csp, TwoTaskCsp::kTaskA);
    SvcRequest wait;
    wait.r = 0x00;
    wait.inline2 = 0x01;
    REQUIRE(m.csp.svc(wait));
    REQUIRE(m.csp.idleEventWait());
    CHECK(m.csp.mainStorage().stopped());
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar) == TwoTaskCsp::kIarA);

    // The router-wake shape: the waiter is posted while parked and is the
    // task that was current.  Its registers come from its own block, where
    // its wait left them, not from a reload over live state.
    m.state.msp.iar = 0x7777;
    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskA, 0x20);
    CHECK(m.csp.prepareResumeFromIdle("test same-task resume"));
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskA);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    CHECK(m.state.msp.xr1 == TwoTaskCsp::kXr1A);
    CHECK(m.owner().state == Owner::Running);
    CHECK(m.owner().requestBlock == TwoTaskCsp::kRbA);
}

TEST_CASE("a System Request wakes the parked command router with the condition its wait returns")
{
    TwoTaskCsp m;
    constexpr int kUnitBlock = 0x1400;
    constexpr uint32_t kCondition = 0x000014;
    m.state.writeHalf(kUnitBlock, devices::WorkStationIob::kUnitBlockEyecatcher);
    // A is the command router, task 0009, and the last task to run: its
    // event wait (Q 69: multiple, XR2 wanted, wait) parks the machine.
    m.state.writeHalf(TwoTaskCsp::kTaskA + TaskBlock::kOffTaskId, 0x0009);
    m.state.writeAddr24(GuestLowStorage::queueHeader(39), TwoTaskCsp::kTaskA);
    m.state.msp.xr2 = 0x0CCC;
    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x69;
    REQUIRE(m.csp.svc(wait));
    REQUIRE(m.csp.idleEventWait());
    REQUIRE(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskA);

    bool postedGuestWork = false;
    REQUIRE(m.csp.deliverWorkStationControllerFunction(kUnitBlock, 0xF0, true, true, "test System Request", false,
                                                       &postedGuestWork));
    CHECK(postedGuestWork);
    CHECK(m.csp.prepareResumeFromIdle("test System Request resume"));
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskA);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    // Not 0AAA and 0CCC, the registers from before the wait.
    CHECK(m.state.msp.xr1 == kCondition);
    CHECK(m.state.msp.xr2 == 0);
}

TEST_CASE("an idle resume with nothing ready stays parked and loads nothing")
{
    TwoTaskCsp m;
    m.state.writeByte(TwoTaskCsp::kTaskA + TaskBlock::kOffState, 0x80);
    m.state.writeAddr24(GuestLowStorage::queueHeader(40), 0);
    LiveOwnerTestAccess::park(m.csp, "no task ready");
    m.state.msp.iar = 0x7777;

    CHECK_FALSE(m.csp.prepareResumeFromIdle("test idle resume"));
    CHECK(m.csp.idleEventWait());
    CHECK(m.state.msp.iar == 0x7777);
}

TEST_CASE("a monitor post to a stopped machine keeps the stopped task's registers and resumes it later")
{
    TwoTaskCsp m;
    // `stop` at a preemption point: A's registers are still live, the
    // machine is not parked.  This is the case the old inference from the
    // stopped MSP lost: the dispatch repointed to B without saving A.
    m.csp.mainStorage().softstop();
    REQUIRE(m.csp.mainStorage().stopped());
    REQUIRE_FALSE(m.csp.idleEventWait());

    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    // The monitor's resume boundary, as the driver takes it before `start`.
    CHECK(m.csp.dispatchAtHostBoundary("monitor resume"));
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskB);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarB);
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar) == TwoTaskCsp::kIarA);
    m.csp.mainStorage().start();

    // B runs and waits again (SVC 00): the dispatcher hands the processor
    // back to A, which resumes exactly where it was stopped.
    m.state.msp.iar = static_cast<uint16_t>(TwoTaskCsp::kIarB + 4);
    SvcRequest wait;
    wait.r = 0x00;
    wait.inline1 = 0x00;
    wait.inline2 = 0x20;
    REQUIRE(m.csp.svc(wait));
    CHECK(m.csp.currentTaskBlock() == TwoTaskCsp::kTaskA);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    CHECK(m.state.msp.xr1 == TwoTaskCsp::kXr1A);
    CHECK(m.owner().state == Owner::Running);
    CHECK(m.owner().requestBlock == TwoTaskCsp::kRbA);
    // B's save area holds where its wait left it.
    CHECK(m.state.readHalf(TwoTaskCsp::kRbB + RequestBlock::kOffIar) == TwoTaskCsp::kIarB + 4);
}

TEST_CASE("a reload over the running owner is a machine check, and the registers stay")
{
    TwoTaskCsp m;
    m.state.writeHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar, 0x0100);   // A's stale save area

    CHECK_FALSE(LiveOwnerTestAccess::reloadOver(m.csp, TwoTaskCsp::kTaskA, TwoTaskCsp::kRbA));

    // The rewind was not made ...
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    CHECK(m.owner().state == Owner::Running);
    // ... and the machine stopped with a check naming the call site.
    CHECK(m.csp.mainStorage().stopped());
    CHECK(m.csp.mainStorage().stopReason().find("machine check: register ownership: load of rb 001100") == 0);
    CHECK(m.csp.mainStorage().stopReason().find("at test reload") != std::string::npos);
    CHECK_FALSE(m.csp.idleEventWait());
    const std::vector<std::string> checks = m.state.copyCheckHistory();
    REQUIRE_FALSE(checks.empty());
}

TEST_CASE("a supervisor call with no task's registers live is refused as a machine check")
{
    TwoTaskCsp m;
    LiveOwnerTestAccess::park(m.csp, "no task ready");
    SvcRequest call;
    call.r = 0x09;
    CHECK_FALSE(m.csp.svc(call));
    CHECK(m.csp.lastRefusal().find("machine check") != std::string::npos);
}

TEST_CASE("a monitor supervisor call at the idle park leaves the parked task's save area as it found it")
{
    TwoTaskCsp m;
    LiveOwnerTestAccess::park(m.csp, "no task ready");
    // A's save area, where it resumes when it is dispatched again.
    m.state.writeHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar, TwoTaskCsp::kIarA);
    m.state.writeHalf(TwoTaskCsp::kRbA + RequestBlock::kOffXr1Low, TwoTaskCsp::kXr1A);
    m.state.writeByte(TwoTaskCsp::kRbA + RequestBlock::kOffRByte, 0x00);
    // The monitor's argument, in the MSP; SVC 09 answers XR1 = 0.
    m.state.msp.iar = 0x7777;
    m.state.msp.xr1 = 0x5555;
    SvcRequest call;
    call.r = 0x09;
    CHECK(m.csp.monitorSupervisorCall(call));
    // The answer reached the MSP, which belongs to no task ...
    CHECK(m.state.msp.xr1 == 0);
    // ... and A's image, its stamped call included, is untouched.
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffIar) == TwoTaskCsp::kIarA);
    CHECK(m.state.readHalf(TwoTaskCsp::kRbA + RequestBlock::kOffXr1Low) == TwoTaskCsp::kXr1A);
    CHECK(m.state.readByte(TwoTaskCsp::kRbA + RequestBlock::kOffRByte) == 0x00);
    CHECK(m.csp.idleEventWait());
    CHECK(m.state.copyCheckHistory().empty());
}

TEST_CASE("a monitor supervisor call over a running task is an ordinary call")
{
    TwoTaskCsp m;
    SvcRequest call;
    call.r = 0x09;
    CHECK(m.csp.monitorSupervisorCall(call));
    CHECK(m.state.msp.xr1 == 0);
    CHECK(m.state.msp.iar == TwoTaskCsp::kIarA);
    CHECK(m.owner().state == Owner::Running);
    CHECK(m.owner().requestBlock == TwoTaskCsp::kRbA);
}

TEST_CASE("the register owner and a pending host dispatch survive a checkpoint")
{
    TwoTaskCsp m;
    m.state.writeByte(TwoTaskCsp::kTaskA + TaskBlock::kOffState, 0x80);
    m.state.writeAddr24(GuestLowStorage::queueHeader(40), 0);
    LiveOwnerTestAccess::park(m.csp, "no task ready");
    LiveOwnerTestAccess::post(m.csp, TwoTaskCsp::kTaskB, 0x20);

    std::string failure;
    As36ControlStorageProcessor::CheckpointState saved;
    REQUIRE_MESSAGE(m.csp.captureCheckpoint(saved, failure), failure);
    CHECK(saved.liveOwnerState == static_cast<int>(Owner::Idle));
    CHECK(saved.hostDispatchPending);

    TwoTaskCsp restored;
    std::vector<uint8_t> memory(m.state.raw(), m.state.raw() + m.state.backingBytes());
    REQUIRE(restored.csp.restoreCheckpointMemory(memory, TwoTaskCsp::kTaskA, TwoTaskCsp::kRbA, failure));
    REQUIRE_MESSAGE(restored.csp.restoreCheckpoint(saved, failure), failure);
    // The machine's registers come back from the record beside it.
    restored.state.msp.setPmr(m.state.msp.pmr());
    CHECK(restored.csp.idleEventWait());
    CHECK(restored.csp.hostDispatchPending());
    // The restored machine resumes through the park, into B.
    CHECK(restored.csp.prepareResumeFromIdle("test restored resume"));
    CHECK(restored.csp.currentTaskBlock() == TwoTaskCsp::kTaskB);
    CHECK(restored.state.msp.iar == TwoTaskCsp::kIarB);

    // A saved owner round-trips with its block; an out-of-range state is a
    // malformed record.
    saved.liveOwnerState = static_cast<int>(Owner::Saved);
    saved.liveOwnerRequestBlock = TwoTaskCsp::kRbB;
    REQUIRE(restored.csp.restoreCheckpoint(saved, failure));
    CHECK(restored.owner().state == Owner::Saved);
    CHECK(restored.owner().requestBlock == TwoTaskCsp::kRbB);
    saved.liveOwnerState = 7;
    CHECK_FALSE(restored.csp.restoreCheckpoint(saved, failure));
    CHECK(failure == "invalid register owner state 7");
}
