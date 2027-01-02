// The execution controller: the machine keeps executing on a guest thread of
// its own while the operator, or a command file, keeps typing.
//
// The emulator's single most valuable invariant is that exactly one thread
// ever touches guest storage, the scheduler, the loader tables and the disk
// backend.  Nothing here weakens it.  Instead the monitor thread stops
// touching machine state entirely: it wraps each parsed command in a closure,
// enqueues it, rings the machine doorbell and blocks until the GUEST thread
// has run that closure at one of the two boundaries where the driver loop
// already folds in asynchronous host state - an MSP preemption point, or the
// driver-idle park.  So a running `dump` or `send console` executes on
// precisely the thread, and at precisely the instruction boundary, that a
// scripted one does.
//
// This file also carries the driver loop itself and the host-event chain it
// folds in: station attentions, input statuses, and display power-off.
#include "Host/OperatorIo.h"
#include "Monitor/MonitorCli.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include <fmt/format.h>

#include "Machine/IdleWatch.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"

namespace sim36::monitor {

using processors::controlstorage::As36ControlStorageProcessor;
using configuration::CspKind;

// ---- marshalling -------------------------------------------------------

bool MonitorCli::shouldMarshal() const
{
    std::lock_guard<std::mutex> lock(liveLock_);
    return liveRunning_.load() && liveThreadId_ != std::this_thread::get_id();
}

void MonitorCli::runOnGuestThread(const std::function<void()>& work)
{
    auto item = std::make_shared<LiveWork>();
    item->work = work;
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(liveLock_);
        if (liveRunning_.load() && liveThreadId_ != std::this_thread::get_id()) {
            liveQueue_.push_back(item);
            livePending_.store(static_cast<int>(liveQueue_.size()));
            queued = true;
        }
    }
    if (!queued) { work(); return; }

    m_.signalNativeEvent();          // wake a parked driver loop
    {
        std::unique_lock<std::mutex> lock(item->gate);
        item->doneSignal.wait(lock, [&] { return item->done; });
    }
    if (item->error) std::rethrow_exception(item->error);
}

// Drain queued monitor work.  Called ONLY from the guest thread, at an MSP
// preemption point or the driver-idle park.
void MonitorCli::pumpLiveWork()
{
    for (;;) {
        std::shared_ptr<LiveWork> item;
        {
            std::lock_guard<std::mutex> lock(liveLock_);
            if (liveQueue_.empty()) { livePending_.store(0); return; }
            item = liveQueue_.front();
            liveQueue_.pop_front();
            livePending_.store(static_cast<int>(liveQueue_.size()));
        }
        runLiveItem(*item);
    }
}

// A command that failed on the guest thread is rethrown to the monitor
// thread that was waiting for it, with its own message, so command files
// report exactly what they always did.
void MonitorCli::runLiveItem(LiveWork& item)
{
    try {
        item.work();
    } catch (...) {
        item.error = std::current_exception();
    }
    {
        std::lock_guard<std::mutex> lock(item.gate);
        item.done = true;
    }
    item.doneSignal.notify_all();
}

// ---- start / stop / wait ------------------------------------------------

// Start or resume continuous guest execution.
void MonitorCli::startExecution(const std::vector<std::string>& a)
{
    if (a.size() != 1) throw MonitorError("usage: start");
    if (liveRunning_.load()) {
        host::print("execution: already running\n");
        return;
    }
    processors::IControlProcessor& csp = m_.controlProcessor();
    if (csp.powerOffRequested()) {
        host::print("execution: system is powered off; use 'ipl' to power it on again\n");
        return;
    }
    // On the microcode CSP only the microcode starts the MSP, as for
    // `step`; a breakpoint or watchpoint stop is passed.
    if (auto* microcode = microcodeCsp()) microcode->resume();
    // Stopped at the dispatcher's no-task exit (a `stop` while parked, or a
    // checkpoint taken there) the MSP holds no runnable registers: the
    // driver re-enters the idle park and resumes only when host work
    // dispatches a task, exactly as if it had never been stopped.
    else if (!(m_.msp().stopped() && csp.parkedIdle())) m_.msp().start();
    startExecution(&csp, "started");
}

// Start the guest execution thread.  Used by `ipl` and `start`.
void MonitorCli::startExecution(processors::IControlProcessor* csp, const std::string& what)
{
    if (liveRunning_.load()) {
        host::print("execution: already running; 'stop' to pause it\n");
        return;
    }
    liveStopRequested_.store(false);
    liveFault_ = nullptr;
    liveInstructions_ = 0;
    liveIdle_.store(false);
    panelAsked_ = false;
    {
        std::lock_guard<std::mutex> lock(liveLock_);
        if (liveThread_.joinable()) liveThread_.join();
        liveRunning_.store(true);
        liveThread_ = std::thread([this, csp] { liveBody(csp); });
        liveThreadId_ = liveThread_.get_id();
    }
    host::print("execution: {}\n", what);
}

void MonitorCli::liveBody(processors::IControlProcessor* csp)
{
    try {
        liveInstructions_ = driveMachine(std::numeric_limits<long long>::max(), -1);
    } catch (...) {
        liveFault_ = std::current_exception();
    }
    // Flip the flag under the same lock the producer enqueues under, then
    // drain: a command enqueued in the instant before the flip has a caller
    // blocked on it and must still be answered.
    {
        std::lock_guard<std::mutex> lock(liveLock_);
        liveRunning_.store(false);
        liveThreadId_ = std::thread::id();
    }
    for (;;) {
        std::shared_ptr<LiveWork> item;
        {
            std::lock_guard<std::mutex> lock(liveLock_);
            if (liveQueue_.empty()) { livePending_.store(0); break; }
            item = liveQueue_.front();
            liveQueue_.pop_front();
            livePending_.store(static_cast<int>(liveQueue_.size()));
        }
        runLiveItem(*item);
    }
    liveIdle_.store(false);
    notePower();
    noteIpl();
    if (csp != nullptr && csp->powerOffRequested())
        host::print("execution: system powered off by SSP after {} instructions\n",
                   m_.msp().instructionsExecuted());
}

std::string MonitorCli::exceptionMessage(const std::exception_ptr& e)
{
    try {
        std::rethrow_exception(e);
    } catch (const std::exception& x) {
        return x.what();
    } catch (...) {
        return "unknown error";
    }
}

// `stop` - ask the guest loop to leave at its next safe point.
void MonitorCli::stopExecution(const std::vector<std::string>& a)
{
    if (a.size() != 1) throw MonitorError("usage: stop");
    std::thread::id owner;
    bool running;
    {
        std::lock_guard<std::mutex> lock(liveLock_);
        owner = liveThreadId_;
        running = liveRunning_.load();
    }
    if (!running) {
        host::print("execution: already stopped\n");
        return;
    }
    if (owner == std::this_thread::get_id()) {
        host::print("execution: 'stop' runs on the monitor thread, not the guest thread\n");
        return;
    }
    liveStopRequested_.store(true);
    m_.signalNativeEvent();
    joinLiveThread();
    liveStopRequested_.store(false);
    if (liveFault_) {
        host::print("execution: guest thread ended with an error: {}\n", exceptionMessage(liveFault_));
        liveFault_ = nullptr;
        return;
    }
    // On the microcode CSP the count is CSP instructions and the state that
    // matters is the CSP's.
    if (auto* microcode = dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(&m_.controlProcessor())) {
        host::print("execution: stopped after {} CSP instructions; {}\n", liveInstructions_, microcode->statusText());
        return;
    }
    host::print("execution: stopped after {} instructions; {}\n", liveInstructions_,
               m_.msp().stopped() ? (m_.msp().stopReason().empty() ? "stopped" : m_.msp().stopReason())
                                  : "'start' resumes");
}

void MonitorCli::joinLiveThread()
{
    std::thread t;
    {
        std::lock_guard<std::mutex> lock(liveLock_);
        t = std::move(liveThread_);
    }
    if (t.joinable()) t.join();
}

// Stop a guest execution thread if there is one.  Used by `quit` and by
// session teardown, where leaving it running would race the destructor.
void MonitorCli::stopExecutionForTeardown()
{
    std::thread::id owner;
    bool running;
    {
        std::lock_guard<std::mutex> lock(liveLock_);
        owner = liveThreadId_;
        running = liveRunning_.load();
    }
    // Nothing to stop, or called from the guest thread itself (which cannot
    // join itself): a finished thread is merely reaped.
    if (owner == std::this_thread::get_id()) return;
    if (!running) {
        joinLiveThread();
        return;
    }
    liveStopRequested_.store(true);
    m_.signalNativeEvent();
    joinLiveThread();
    liveStopRequested_.store(false);
}

MonitorCli::~MonitorCli()
{
    stopExecutionForTeardown();
}

namespace {

// A plain decimal number of seconds: optional sign, fraction and exponent,
// independent of the host locale.
double parseSeconds(const std::string& s)
{
    if (s.empty()) throw MonitorError(fmt::format("'{}' is not a number of seconds", s));
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0') throw MonitorError(fmt::format("'{}' is not a number of seconds", s));
    return v;
}

}  // namespace

// `wait idle [seconds]` and `wait <seconds>`.  Runs on the MONITOR thread
// and blocks it, which is why it is never marshalled: it is how a command
// file says "when the machine has settled" instead of guessing an
// instruction count.
void MonitorCli::waitCommand(const std::vector<std::string>& a)
{
    if (a.size() > 1 && equalsIgnoreCase(a[1], "idle")) {
        const double seconds = a.size() > 2 ? parseSeconds(a[2]) : 60;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::microseconds(static_cast<long long>(seconds * 1e6));
        while (std::chrono::steady_clock::now() < deadline) {
            host::OperatorIo::current().cancellation().check();
            if (!liveRunning_.load()) {
                host::print("wait: no execution in progress\n");
                return;
            }
            // Parked is not idle while the doorbell is ringing: a station
            // that has taken a key (or any other host event) has rung it, and
            // the guest is about to wake and run.  Answering then would let a
            // command file read the screen from before the key.
            // The microcode loop says that it is not idle before it takes
            // the event, so the event is looked at first here.
            const bool event = m_.nativeEventPending() || (microcodeCsp() != nullptr && m_.hostWorkPending());
            if (!event && livePending_.load() == 0 && liveIdle_.load()) {
                host::print("wait: guest is idle after {} instructions\n", liveIdleInstructions_.load());
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        host::print("wait: guest did not reach its idle wait within {}s\n", seconds);
        return;
    }
    if (a.size() > 1) {
        const double seconds = parseSeconds(a[1]);
        const double ms = std::max(0.0, std::min(2147483647.0, seconds * 1000));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long long>(ms));
        for (auto now = std::chrono::steady_clock::now(); now < deadline; now = std::chrono::steady_clock::now()) {
            host::OperatorIo::current().cancellation().check();
            std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(deadline - now,
                                                                                      std::chrono::milliseconds(20)));
        }
        host::print("wait: {}s elapsed\n", seconds);
        return;
    }
    host::print("usage: wait idle [seconds] | wait <seconds>\n");
}

// Nesting the driver loop inside itself would be a genuine bug, so the run
// verbs refuse rather than surprise.  Returns true if refused.
bool MonitorCli::refuseWhileRunning(const char* verb)
{
    if (!liveRunning_.load()) return false;
    host::print("'{}' is not available while the machine is running; 'stop' first\n", verb);
    return true;
}

// The monitor commands that build a request and issue an SVC themselves call
// straight into the native model's supervisor call path; a control processor
// that runs CSP microcode has no such entry.
bool MonitorCli::refuseWithoutNativeSvc(const char* verb)
{
    processors::IControlProcessor& csp = m_.controlProcessor();
    if (csp.nativeModel() != nullptr) return false;
    host::print("'{}' needs the native control storage model, not the {} control storage processor ({})\n",
               verb, csp.modelName(), configuration::cspKindName(csp.kind()));
    return true;
}

// ---- the driver loop ----------------------------------------------------

bool MonitorCli::stopAsked() const
{
    return liveStopRequested_.load() || (stepping_.load() && host::OperatorIo::current().cancellation().cancelled());
}

long long MonitorCli::driveMachine(long long cap) { return driveMachine(cap, 0); }

// Which loop runs the machine is the control processor's kind.  The native
// model is served by the monitor's own loop below: the MSP steps, and host
// events are delivered into the model at the MSP's preemption points and at
// the idle park.  A control processor that runs CSP microcode turns that
// around: the CSP runs, and the MSP runs only when the CSP lets it, so it
// gets a loop of its own rather than a branch inside this one.
long long MonitorCli::driveMachine(long long cap, int pollSeconds)
{
    processors::IControlProcessor& cp = m_.controlProcessor();
    switch (cp.kind()) {
    case CspKind::Virtual:
        // The native model is the only virtual control processor.  Another
        // one would need a loop of its own: refuse it rather than drive it
        // through the native model's host-event chain.
        if (As36ControlStorageProcessor* native = cp.nativeModel())
            return driveNativeMachine(native, cap, pollSeconds);
        throw std::runtime_error(fmt::format(
            "the {} control storage processor has no run loop", cp.modelName()));
    case CspKind::Microcode:
        return driveMicrocodeMachine(cap, pollSeconds);
    }
    throw std::logic_error("unknown control processor kind");
}

// The microcode control processor's run loop.  The CSP runs, and the MSP
// runs only when the CSP has started it; both inside
// MicrocodeControlProcessor::run, a slice at a time.  Between slices the loop
// does what the native loop does at its preemption points: pump queued live
// work and honour a stop request.  `cap` counts CSP instructions.  A stopped
// CSP ends the loop with its stop report, a breakpoint (the CSP's or the
// MSP's) and a watchpoint included.
//
// There is no idle park: the microcode goes on looking for work.  But once
// the guest has only waited for a while (IdleWatch) it is held to real time,
// and the loop waits on the machine's doorbell in between.  Anything from
// outside rings that and is taken at once.  Only `start` and `ipl` rest: a
// `step` of any length runs at full speed.
long long MonitorCli::driveMicrocodeMachine(long long cap, int pollSeconds)
{
    using clock = std::chrono::steady_clock;
    auto* cp = dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(&m_.controlProcessor());
    if (cp == nullptr)
        throw std::logic_error(fmt::format("the {} control storage processor is not a microcode processor",
                                           m_.controlProcessor().modelName()));
    // Small enough that a live command or a stop is taken within a few
    // milliseconds of guest work.
    constexpr long long kSlice = 16384;
    const bool hasDeadline = pollSeconds > 0;
    const clock::time_point deadline =
        hasDeadline ? clock::now() + std::chrono::seconds(pollSeconds) : clock::time_point::max();
    long long total = 0;
    // Terminals on a TWX1 cable run in real time, so each message to them
    // goes out in real time too.  The rest of the guest waits only for a
    // partner on the communications line.
    struct Pace {
        machine::Machine& m;
        ~Pace() { m.paceTwinaxLines(nullptr); }
    } pace{m_};
    m_.paceTwinaxLines(&liveStopRequested_);
    machine::RealTimePacer linkPacer;
    const bool live = pollSeconds < 0;
    machine::RealTimePacer idlePacer;
    machine::IdleWatch watch(cp->state().clockTime);
    while (total < cap) {
        if (live && m_.hostWorkPending()) {
            liveIdle_.store(false);
            m_.takeHostWork();
            watch.event(cp->state().clockTime);
        }
        if (livePending_.load() != 0) pumpLiveWork();
        if (stopAsked()) break;
        if (hasDeadline && clock::now() >= deadline) break;
        const long long slice = std::min(kSlice, cap - total);
        const auto ran = static_cast<long long>(cp->run(static_cast<uint64_t>(slice)));
        total += ran;
        noteIpl();
        m_.watchTwinaxClients(cp->state().clockTime);
        // A partner on the communications line runs in real time, so the
        // whole guest does too while there is one.
        if (m_.runsInRealTime())
            std::this_thread::sleep_for(linkPacer.lead(cp->state().clockTime, clock::now()));
        else
            linkPacer.reset();
        if (cp->powerOffRequested()) break;
        if (ran < slice || cp->state().stop != processors::microcode::CspStop::None) {
            host::print("{}\n", cp->statusText());
            break;
        }
        if (!live) continue;
        const uint64_t now = cp->state().clockTime;
        if (cp->lastRunCspOnly())
            watch.chore(now);
        else
            watch.ran(cp->lastRunWaited(), now);
        if (!watch.idle(now)) {
            liveIdle_.store(false);
            idlePacer.reset();
            continue;
        }
        liveIdleInstructions_.store(total);
        liveIdle_.store(true);
        // Terminals and partners that run in real time hold the guest already.
        if (!restsWhenIdle_.load() || m_.runsInRealTime() || m_.twinaxClientConnected()) {
            idlePacer.reset();
            continue;
        }
        const auto lead = std::chrono::duration_cast<std::chrono::milliseconds>(idlePacer.lead(now, clock::now()));
        if (lead.count() > 0) m_.waitForNativeEvent(static_cast<int>(lead.count()));
    }
    return total;
}

long long MonitorCli::driveNativeMachine(As36ControlStorageProcessor* csp, long long cap, int pollSeconds)
{
    using clock = std::chrono::steady_clock;
    long long total = 0;
    processors::MainStorageProcessor& msp = m_.msp();
    // Commands may have changed anything while the loop was not running.
    negotiationOpen_ = true;
    const bool hasDeadline = pollSeconds > 0;
    const clock::time_point deadline = hasDeadline ? clock::now() + std::chrono::seconds(pollSeconds) : clock::time_point::max();
    // Host work restarts the MSP only when a task is dispatched to run on it;
    // a stopped MSP at the no-task exit holds no runnable register state.
    // prepareResumeFromIdle is also the boundary at which a dispatch that a
    // post asked for while a task was running switches context.
    auto resumeAfterHostWork = [&](const char* why) {
        if (!csp->prepareResumeFromIdle(why)) return false;
        m_.msp().start();
        return true;
    };
    while (total < cap) {
        hostEventsOpen_ = true;
        // A monitor command (a post, a wake) may have readied a task while
        // the machine was stopped: switch to it before the guest runs again.
        if (csp != nullptr && csp->hostDispatchPending()) {
            const bool parked = m_.msp().stopped() && csp->idleEventWait();
            if (csp->dispatchAtHostBoundary("monitor resume") && parked) m_.msp().start();
        }
        while (total < cap && msp.step()) {
            total++;
            // SSP cannot remove power from the host. Its completed POWER OFF
            // path enters #CCPW's final hardware wait; the native CSP turns
            // that boundary into a clean stopped machine.  The wait is a jump
            // to itself, so only such a jump is worth the member lookup.
            if (csp != nullptr && (msp.atSelfLoop() || csp->systemPowerOffRequested()) && csp->detectSystemPowerOff()) {
                // The system is gone: no display may keep showing (and
                // accepting keys on) the last panel SSP wrote.  A twinax
                // display on a powered-off system goes blank with its
                // keyboard inhibited; Clear Unit is that state.  The TN5250
                // connection itself stays open, because the listener (or
                // the multiplexer) outlives the machine: `ipl` powers the
                // system on again and presents the same client to the new
                // IPL, exactly as a display that stayed switched on.
                m_.endDisplaySessions("system powered off");
                break;
            }
            // The native-to-SSP scheduler is asynchronous, not an "only after
            // every guest task is idle" service.  Look at socket-side latches
            // only at the MSP's architected preemption points, on this guest
            // thread.  This lets a 5250 negotiation completed during IPL
            // enter the controller scheduler before unrelated background
            // teardown reaches a later stop, without mutating guest state
            // mid-instruction.  Most points have nothing to look at, and
            // hostLookDue() says so.
            if (csp != nullptr && msp.atPreemptionPoint() && hostLookDue(*csp)) {
                // Cleared before the look: an event that arrives during it
                // brings the next one.
                if (m_.takeHostWork()) negotiationOpen_ = true;
                csp->noteHostLook();
                hostEventsOpen_ = true;
                // Live monitor.  Draining sits BEFORE the host event chain
                // below so an operator keystroke arriving here occupies the
                // same position a slightly earlier real one would, rather
                // than reordering that chain against itself.
                if (livePending_.load() != 0) pumpLiveWork();
                if (stopAsked()) break;
                noteIpl();
                // The preemption point is where a post made by host work
                // (here or from a live monitor command) gets its switch.
                if (csp->hostDispatchPending()) csp->dispatchAtHostBoundary("host work at preemption point");
                armPendingMemberBreaks();
                recordWorkstationNativeState("preemption");
                const bool inputStatusWork = deliverPendingInputStatuses(*csp);
                const bool inputCompletionWork = csp->completePendingWorkStationInput();
                const bool commWork = csp->commLineWorkPending() && csp->serviceCommLines("preemption point");
                if (inputStatusWork || inputCompletionWork || commWork || deliverPendingAttentions(*csp)) {
                    // Every enqueue raises the new-work flag.
                    csp->signalNewWork("host event at preemption point");
                    // The instruction which exposed this preemption point may
                    // itself have been SVC 02's no-ready-task exit.  The
                    // dispatcher can select and dispatch the newly readied
                    // SSP task, but dispatching register state does not clear
                    // the MSP's host stop latch.  The idle-boundary arm below
                    // already resumes after the same native completion; do so
                    // here as well.  Otherwise a real listener attach requires
                    // an unrelated manual `start` before the guest can consume
                    // its F7.  When the MSP is stopped at that exit, only a
                    // dispatched task may resume it.
                    resumeAfterHostWork("host event at preemption point");
                    continue;
                }
                // A post whose delivery helper reported no guest work still
                // readied its task: its switch is taken here.
                if (csp->hostDispatchPending()) csp->dispatchAtHostBoundary("host event at preemption point");
                // Do not let a few tens of thousands of interpreted
                // instructions outrun an already-accepted socket's Telnet
                // negotiation on another host thread.  No guest clock or
                // state changes during this yield; it merely allows the
                // native device to finish becoming present.  The yield is
                // bounded: at most one per kNegotiationYieldInterval of wall
                // time, so a client that never finishes negotiating cannot
                // turn every preemption point into a millisecond sleep (and
                // the session drops such a client after its negotiation
                // timeout anyway).
                static constexpr auto kNegotiationYieldInterval = std::chrono::milliseconds(5);
                if (negotiationOpen_) {
                    negotiationOpen_ = std::any_of(m_.stations().begin(), m_.stations().end(),
                                                   [](const auto& s) { return s->attached() && !s->ready(); });
                    const auto now = clock::now();
                    if (negotiationOpen_ && now - lastNegotiationYield_ >= kNegotiationYieldInterval) {
                        lastNegotiationYield_ = now;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                }
                hostEventsOpen_ = hostEventsRemain(*csp);
            }
        }
        if (stopAsked()) break;
        if (csp != nullptr && csp->systemPowerOffRequested()) break;
        if (csp == nullptr || !m_.msp().stopped() || !csp->idleEventWait()) break;  // fault, or capped
        recordWorkstationNativeState("driver-idle");
        noteIpl();
        // The second safe boundary.  A `send console` serviced here is
        // consumed by the very delivery chain that follows, in the same
        // pass, exactly as a socket-side response would be.
        if (livePending_.load() != 0) pumpLiveWork();
        if (stopAsked()) break;
        // Native timers share the appliance event pump, but their exact
        // second-level disposition decides whether execution resumes: only
        // an expiry that readied an SSP task resumes it, so elapsed wall
        // time never becomes a generic `start` stimulus.
        // A deferred configure power-on AID is released here: the guest has
        // reached its all-tasks-waiting boundary, i.e. it is ready to
        // receive the wake a slow real device would only now be delivering.
        // Each arm below resumes only through resumeAfterHostWork(): work
        // that dispatched nothing falls through to the next arm and, in the
        // end, to the native-event wait.
        if (csp->flushDeferredConfigurePowerOnAid() && resumeAfterHostWork("deferred configure power-on AID")) continue;
        int expiredTimers = 0;
        if (csp->serviceDueNativeTimers(expiredTimers)) {
            csp->signalNewWork("native timer expiry");
            if (resumeAfterHostWork("native timer expiry")) continue;
        }
        if (csp->commLineWorkPending() && csp->serviceCommLines("idle park")) {
            csp->signalNewWork("communications line");
            if (resumeAfterHostWork("communications line")) continue;
        }
        // One real response is consumed in reference order: first its
        // one-shot status half into the unit block, then (if the guest has
        // issued a decoded 32/42 read) its retained SVC-43 action.
        const bool idleInputStatusWork = deliverPendingInputStatuses(*csp);
        const bool idleInputCompletionWork = csp->completePendingWorkStationInput();
        if (idleInputStatusWork || idleInputCompletionWork) {
            csp->signalNewWork("work-station input completion");
            if (resumeAfterHostWork("work-station input completion")) continue;
        }
        if (!wsContractTraceStation_.empty()) wsContractSnapshot(wsContractTraceStation_, "driver-idle");
        if (deliverPendingAttentions(*csp)) {
            csp->signalNewWork("work-station attention");
            if (!wsContractTraceStation_.empty()) wsContractSnapshot(wsContractTraceStation_, "attention-delivered");
            if (resumeAfterHostWork("work-station attention")) continue;
        }
        // Any other host work that readied a task while parked.
        if (csp->hostDispatchPending() && resumeAfterHostWork("host work at the idle park")) continue;
        if (pollSeconds == 0 || (hasDeadline && clock::now() >= deadline)) break;
        int waitMilliseconds = -1;
        if (pollSeconds > 0) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count();
            waitMilliseconds = static_cast<int>(std::max<long long>(1, std::min<long long>(2147483647LL, remaining)));
        }
        const int timerMilliseconds = csp->millisecondsUntilNextNativeTimer();
        if (timerMilliseconds >= 0 && (waitMilliseconds < 0 || timerMilliseconds < waitMilliseconds))
            waitMilliseconds = timerMilliseconds;
        const int commMilliseconds = csp->millisecondsUntilNextCommTimer();
        if (commMilliseconds >= 0 && (waitMilliseconds < 0 || commMilliseconds < waitMilliseconds))
            waitMilliseconds = commMilliseconds;
        for (const auto& s : m_.stations()) {
            const int saveMilliseconds = s->backend().millisecondsUntilSaveAnswer();
            if (saveMilliseconds >= 0 && (waitMilliseconds < 0 || saveMilliseconds < waitMilliseconds))
                waitMilliseconds = saveMilliseconds;
        }
        // Socket/session threads only ring this doorbell.  The loop wakes and
        // consumes their latched state above on this guest thread, preserving
        // the single-owner storage contract.  The live monitor rings the same
        // doorbell when it queues work, and `wait idle` reads the flag set
        // here: it is what lets a command file say "when the machine has
        // settled" instead of guessing an instruction count.
        liveIdleInstructions_.store(m_.msp().instructionsExecuted());
        liveIdle_.store(true);
        m_.waitForNativeEvent(waitMilliseconds);
        liveIdle_.store(false);
    }
    return total;
}

// ---- the host event chain -----------------------------------------------

// Everything the look reads changes in one of three ways.  Another thread
// publishes it and then rings the machine's doorbell (signalNativeEvent); the
// guest changes it by a call to the control processor; or a time passes,
// which hostEventsRemain() watches for.
bool MonitorCli::hostLookDue(const As36ControlStorageProcessor& csp) const
{
    return hostEventsOpen_ || m_.hostWorkPending() || csp.enteredSinceHostLook() || csp.hostDispatchPending();
}

// An event the guest was not ready for keeps its latch, and is offered again
// at every point until it is taken.
bool MonitorCli::hostEventsRemain(const As36ControlStorageProcessor& csp) const
{
    // A cancelled `step` rings no doorbell, and the debugging aids follow
    // the guest's own storage.
    if (stepping_.load() || !pendingMemberBreaks_.empty() || !workstationTraces_.empty()) return true;
    if (negotiationOpen_ || consoleStatementDue() || csp.commLineTimerRunning()) return true;
    return std::any_of(m_.stations().begin(), m_.stations().end(),
                       [](const auto& s) { return s->hostEventPending() || s->backend().saveAnswerAwaited(); });
}

bool MonitorCli::consoleStatementDue() const
{
    return consoleSignOnStage_ == 1 && !consoleSignOnStatementPosted_ && m_.config.listenerAutoSignOn &&
           m_.config.consoleSignOnStatement;
}

// Drain each station's I/O-attention latch into the producer.  Returns true
// if any attention was delivered (so the caller resumes).  Only the console
// has a wired owner task today (the IPL/command-processor task at guest
// 0x0F00); other stations are noted and skipped.
bool MonitorCli::deliverPendingAttentions(As36ControlStorageProcessor& csp)
{
    bool any = false;
    for (auto& sp : m_.stations()) {
        devices::VirtualWorkstation& s = *sp;
        if (!s.hostEventPending() && !(s.isConsole() && consoleStatementDue())) continue;
        // A station can power on at any moment, also between the checks below;
        // one that does is the next pass's, which its doorbell brings.
        const bool attention = s.attentionPending();
        // The opposite edge first: a client that hung up switched its
        // terminal off.  Whatever the guest still had outstanding against
        // that terminal fails now, and the station's transfer binding is
        // released so that a client arriving afterwards - possibly already
        // latched below - is a fresh power-on and gets its own action-0 bind
        // and sign-on rather than inheriting a session whose display no
        // longer exists.
        if (s.takePowerOffPending()) {
            const bool cycled = s.powerCyclePending();
            any = powerOffStation(csp, s) || any;
            // A reset display is present again at once.  The guest first ends
            // the old session; the next pass presents the display.
            if (cycled) continue;
        }
        // Attention and System Request are out-of-band RFC 1205 controls,
        // not AID/field responses and not device-present edges.  The guest's
        // #CPTC classifier consumes F2 as request 8202 (#CPT2 Attention-key
        // processor) and F0 as request 8000 (#CPT3 System Request).
        if (!s.isPrinter() && s.attentionPending()) csp.followStationUnitBlock((s.port() << 4) | s.address(), s.tubAddress);
        const int requestTub = s.tubAddress != 0
                                   ? s.tubAddress
                                   : csp.resolveConfiguredTubByUnit((s.port() << 4) | s.address());
        host::WorkstationRecordFlags requestFlags;
        if (!s.isPrinter() && s.ready() && requestTub != 0 &&
            s.tryTakeRequest(requestFlags)) {
            const bool systemRequest = host::hasFlag(requestFlags, host::WorkstationRecordFlags::SystemRequest);
            const uint8_t function = systemRequest ? 0xF0 : 0xF2;
            const char* name = systemRequest ? "System Request" : "Attention";
            const bool machineWasStopped = m_.msp().stopped();
            // The control's own record raised the latch.  A keystroke whose
            // status is still held needs that latch for its retry, so leave
            // it set then.
            if (!s.inputStatusPending()) s.takeAttentionPending();
            bool postedGuestWork = false;
            const bool delivered = csp.deliverWorkStationControllerFunction(
                requestTub, function, true, true, "station " + s.id() + " " + name, false, &postedGuestWork);
            host::print("station {}: {} key -> TU {:06X} function {:02X} ({})\n", s.id(), name, requestTub,
                       function, delivered ? "delivered" : "not delivered");
            // completeToTask readies task 0009 when it was waiting, and its
            // dispatch follows at the next host boundary.  When it was
            // already running, the internal-condition post merely queues the condition for its
            // next wait.  Only a machine whose no-task exit left the MSP
            // stopped needs the outer event pump to clear that host stop
            // latch.
            any = (postedGuestWork && machineWasStopped) || any;
            continue;
        }
        // A response has two independently consumed halves.  Its AID and
        // cursor first pass through the status path into the unit block.
        // Its fields remain queued until a guest Read Input Fields owns an
        // IOB.  Do not manufacture a controller doorbell: the exact
        // unsolicited-action element producer is a separate
        // controller-scheduler contract.
        // A completed display negotiation is the standalone replacement for
        // the host system's action-0 bind.  Resolve the exact configured TU
        // from THIS listener's port/address; do not retain the bootstrap
        // console TU merely because command 82 recorded it earlier.  The
        // attention latch is deliberately not consumed until the bind has
        // completed and the normal presentation arm below can use it.
        if (!s.isPrinter() && s.ready() && s.attentionPending()) {
            const int unit = (s.port() << 4) | s.address();
            const int configuredTub = csp.resolveConfiguredTubByUnit(unit);
            const bool autoSignOn = m_.config.listenerAutoSignOn;

            // SSP is ending the session of a display that was switched off:
            // its unit block is out of the configuration until that is done.
            // The display that came on meanwhile waits for it.
            if (configuredTub == 0 && s.tubAddress != 0 && !s.isConsole() && !m_.config.wsInteractive) continue;

            // Signon-at-IPL=Y is consumed while the physical HRI is acquired,
            // before SSP configuration.  A socket becoming ready later is a
            // new display entering through the transfer seam; replaying the
            // IPL-time report here would turn the policy bit into a second
            // HRI report and make W1 fundamentally unlike W6/W7.  Every
            // listener therefore follows the same action-0 path below.
            // Signon-at-IPL still controls the cold native inventory; it does
            // not classify a subsequent transport connection.
            devices::WorkStationSlot* nativeSlot = m_.devices().workStations().find(unit);

            // A listener connection is the appliance seam for the display
            // transfer, not a permanently attached physical S/36 display.  A
            // display cannot be transferred into the machine while the IPL
            // is still building its SSP work-station topology: the target
            // machine must first be running.  A client which completed Telnet
            // negotiation during IPL used to be bound at the next MSP
            // preemption point, which delivered action-0/F7 while the IPL
            // modules were still running, so the activation was consumed as
            // IPL controller traffic rather than as the post-IPL session
            // attach.
            //
            // Retain the socket's attention edge until the dispatcher reaches
            // the first real all-tasks-waiting boundary.  Subsequent input on
            // an already transferred station remains eligible at ordinary MSP
            // preemption points; only the ownership transfer is gated here.
            if (configuredTub != 0 && !csp.isM36WorkStationTransferReady(configuredTub, autoSignOn) &&
                !csp.idleEventWait())
                continue;

            bool boundThisPass = false;
            if (configuredTub != 0 && !csp.isM36WorkStationTransferReady(configuredTub, autoSignOn)) {
                bool bindPending = false;
                if (csp.beginM36WorkStationTransfer(configuredTub, autoSignOn, !pendingScanUnits_.empty(),
                                                    "station " + s.id() + " negotiated-session bind", bindPending)) {
                    boundThisPass = !bindPending;
                    if (bindPending) {
                        host::print("station {}: session waiting for workstation controller ({} requests ahead)\n",
                                   s.id(), pendingScanUnits_.size());
                        continue;
                    }
                }
            }
            if (configuredTub != 0 && csp.isM36WorkStationTransferReady(configuredTub, autoSignOn) &&
                s.tubAddress != configuredTub) {
                if (nativeSlot != nullptr) nativeSlot->bindTransferRenderer();
                s.tubAddress = configuredTub;
                boundThisPass = true;
                host::print("station {}: session bound to TU {:06X}\n", s.id(), configuredTub);
            }

            // The action-0 response can run the dispatcher immediately and
            // dispatch a real SSP task while the MSP still carries the stop
            // latch from the preceding no-task exit.  This applies to the
            // console as well as ordinary stations.  The flag describes the
            // last bind, not this pass, so a keystroke on a long-bound
            // station must not read it.
            if (boundThisPass) any = any || csp.lastM36WorkStationTransferPostedGuestWork();

            // Action 0 binds the native display and calls its power-on
            // virtual.  Its ordinary response tail scans the native
            // controller-wide configuration (whose unit is FF) and can consume
            // the resulting BA.20 activation status.  FF is not a guest IOB
            // and no guest Invite is a prerequisite here.
            if (!s.isConsole() && configuredTub != 0 && s.tubAddress == configuredTub) {
                // On a bound station a keystroke whose AID has not reached the
                // guest is input, not a bind: deliverPendingInputStatuses()
                // owns its latch and retries it on the next pass.
                if (s.inputStatusPending()) continue;
                s.takeAttentionPending();
                host::print("station {}: bind/power-on complete for TU {:06X}\n", s.id(), configuredTub);
                // Binding alone is not a guest attention.  But action 0's
                // response may just have consumed BA.20 and readied a task.
                // In that case real SSP work is runnable and the driver must
                // resume it; otherwise it would strand the exact response it
                // just delivered while reporting an old idle stop.
                continue;
            }
        }

        // During IPL the socket can finish negotiating before the guest has
        // built any station TUB.  That is a pending native device-present,
        // not an unowned attention: retain the latch and let a later
        // dispatcher pull point retry once the guest topology exists.
        //
        // Once the topology exists, though, a station with no terminal unit
        // block is one the operating system was never configured with, and
        // the latch will never be consumed.  The client is told so instead of
        // being left on whatever the multiplexer last painted.
        if (!s.isPrinter() && s.attentionPending() && s.tubAddress == 0) {
            if (!s.isConsole() && s.ready()) noteUnconfiguredStation(csp, s);
            continue;
        }

        if (s.isConsole() && s.tubAddress != 0) {
            // The console is present from power-on: its activation status
            // is reported by the native configure path at IPL, and nothing a
            // client types is a power-on.  The controller keeps the two on
            // separate latches.  A fresh activation is a one-shot bit and a
            // keystroke with no read outstanding is parked, one deep, in its
            // own slot.  Each controller pass reports one of them, activation
            // first, and the parked keystroke stays for a later pass.  Here
            // both share one attention latch.  So while a keystroke's AID has
            // not reached the guest, the latch belongs to
            // deliverPendingInputStatuses(), which retries it on the next
            // pass.  The AID can be unreported here for two reasons.  The
            // status may be held as type-ahead, because the owning task is
            // still between its Put and its read.  Or the client's reader
            // thread may have raised the latch after this pass's status half
            // had already run.  Taking the latch as the console's
            // bind/power-on stranded the keystroke: its status was never
            // reported, and SSP waited for it.
            if (s.inputStatusPending()) continue;
            const bool automaticTransfer = m_.config.listenerAutoSignOn;
            // Present the workstation once.  The IPL posts task 0019 and the
            // guest, after its replacement call returns, posts event 0029
            // back to task 0009.  That acknowledgement is guest-owned; the
            // host must not manufacture a second completion event.
            if (consoleSignOnStage_ == 0) {
                if (!s.takeAttentionPending()) continue;
                // Action 0 binds and powers on the native display.  Its
                // response may deliver F7 through the controller-wide native
                // configuration; connection readiness alone still creates no
                // SSP element, OC, TU or session object.
                consoleSignOnStage_ = 1;
                host::print("station {}: bind/power-on complete for TU {:06X}\n", s.id(), s.tubAddress);
                // FAITHFUL appliance sign-on (signon_statement): front-load
                // the auto-signon STATEMENT (the stand-in that builds the
                // real sign-on JCB) and the request-state stamp at the SAME
                // idle as the device-present, so the JCB exists BEFORE
                // class-init reads the FA work space.  Posting the statement
                // at a LATER idle is too late: class-init faults on the null
                // FA work space first.
                if (automaticTransfer && m_.config.consoleSignOnStatement) {
                    // The reference also raises its class map-gate
                    // experiment switch here; SIM/36 does not carry that
                    // experiment.
                    if (m_.config.consoleSignOnRequest)
                        csp.postConsoleSignOnRequest(s.tubAddress, "station " + s.id() + " sign-on request");
                    csp.postConsoleSignOnStatement(s.tubAddress, "station " + s.id() + " sign-on statement");
                    consoleSignOnStatementPosted_ = true;
                    consoleSignOnStage_ = 2;
                    host::print("station {}: sign-on request, mapgate and auto-signon statement posted before class init\n", s.id());
                } else {
                    host::print("station {}: prompt session ready on TU {:06X}\n", s.id(), s.tubAddress);
                }
            } else if (consoleStatementDue()) {
                // Phase 1 (opt-in): the SIGN-ON STATEMENT element, which
                // drives the JCB-build half of the command processor
                // unforced (routing key = the console TUB address).  Posted
                // BEFORE the phase-2 job-init wake; the next idle then
                // delivers that.  Stops at the command processor's
                // console-TUB request-state gate, so it is off by default.
                s.takeAttentionPending();
                // Model the inbound sign-on REQUEST (opt-in): stamp the
                // console-TUB request state the gate reads BEFORE posting
                // the statement that drives it.
                if (m_.config.consoleSignOnRequest)
                    csp.postConsoleSignOnRequest(s.tubAddress, "station " + s.id() + " sign-on request");
                csp.postConsoleSignOnStatement(s.tubAddress, "station " + s.id() + " sign-on statement");
                consoleSignOnStatementPosted_ = true;
                host::print("station {}: console sign-on statement posted to task 0F00, #MSSC key = TUB {:04X}\n", s.id(), s.tubAddress);
                any = true;
            }
        } else if (m_.config.wsInteractive && !s.isConsole()) {
            // EXPERIMENTAL per-station present (ws_interactive).  Deliver a
            // device-present for an ordinary display, tagged by ITS OWN
            // terminal unit block so there is no cross-talk with the console:
            // the element carries this station's TUB and the present marker
            // is set on THAT block; the block is resolved from the guest's
            // own TUB+12 unit field, so W1's block is never handed to W2 or
            // vice-versa.  The owner is the command router task 0F00 (the
            // only task before the console signs on; it routes on the
            // element payload).  One present per station.
            //
            // A keystroke whose AID has not reached the guest shares this
            // latch, as on the console.  The controller reports the
            // activation first and leaves the parked keystroke for a later
            // pass, so leave the latch to the status path then.  The present
            // itself does not depend on who raised the latch.
            if (!s.attentionPending()) continue;
            if (!s.inputStatusPending()) s.takeAttentionPending();
            if (wsPresented_.count(s.id()) != 0) continue;
            const int unit = (s.port() << 4) | s.address();
            const int tub = s.tubAddress != 0 ? s.tubAddress : csp.resolveTubByUnit(unit);
            if (tub == 0) {
                host::print("station {}: attention, but unit {:02X} has no #SVTUB unit block yet; not presented\n", s.id(), unit);
                continue;
            }
            s.tubAddress = tub;
            csp.raiseDeviceAttention(tub, processors::controlstorage::GuestLowStorage::kTaskBlock,
                                     "station " + s.id() + " present (ws_interactive)");
            wsPresented_.insert(s.id());
            host::print("station {}: device-present posted, TUB {:06X} (unit {:02X}) to router task {:04X}\n", s.id(), tub, unit,
                       processors::controlstorage::GuestLowStorage::kTaskBlock);
            any = true;
        } else if (s.inputStatusPending()) {
            // A keystroke not yet reported to the guest (its unit block may be
            // momentarily off the shared queue).  Dropping the latch here would
            // strand it; the status path retries it on the next pass.
            continue;
        } else if (attention && s.takeAttentionPending()) {
            host::print("station {}: attention ignored: no unreported input, no owner task (ws_interactive is off)\n", s.id());
        }
    }
    return any;
}

// Deliver the byte-exact status half of queued terminal responses.  The
// later retained Read uses the same record's field half and its
// already-owned SVC-43 element.
bool MonitorCli::deliverPendingInputStatuses(As36ControlStorageProcessor& csp)
{
    bool posted = false;
    for (auto& sp : m_.stations()) {
        devices::VirtualWorkstation& s = *sp;
        if (!s.attentionPending() || s.isPrinter() || s.tubAddress == 0) continue;
        csp.followStationUnitBlock((s.port() << 4) | s.address(), s.tubAddress);
        if (csp.deliverWorkStationInputStatus(s.tubAddress)) {
            s.takeAttentionPending();
            posted = true;
        }
    }
    return posted;
}

// Guest-thread half of a display power-off.  Returns true when guest work
// was posted (a failed operation woke its owner) so the driver resumes the
// machine.
bool MonitorCli::powerOffStation(As36ControlStorageProcessor& csp, devices::VirtualWorkstation& s)
{
    const int unit = (s.port() << 4) | s.address();
    const int tub = s.tubAddress != 0 ? s.tubAddress : csp.resolveConfiguredTubByUnit(unit);
    const std::string call = "station " + s.id() + " powered off";
    int failed = 0;
    bool posted = false;
    while (csp.failPendingWorkStationOperation(unit, call)) {
        failed++;
        posted = true;
    }
    const bool cycled = s.powerCyclePending();
    s.powerOff();
    csp.deactivateWorkStationUnit(unit);
    const bool released = csp.endM36WorkStationTransfer(tub, call);
    wsPresented_.erase(s.id());
    unconfiguredNoticed_.erase(s.id());
    host::print("station {}: {}, display powered off; {} retained operations failed with 22/80{}\n", s.id(),
               cycled ? "reset" : "client gone", failed, released ? fmt::format("; TU {:06X} transfer released", tub) : "");
    return posted;
}

// The state the boot and IPL verbs reset: the console sign-on stages, the
// per-station present set and the queued work-station entries.
void MonitorCli::resetHostEventState()
{
    consoleSignOnStage_ = 0;
    consoleSignOnStatementPosted_ = false;
    wsPresented_.clear();
    unconfiguredNoticed_.clear();
    pendingScanUnits_.clear();
    notePower();
    ipl_.reset(m_.state);
    panelAsked_ = false;
}

void MonitorCli::noteUnconfiguredStation(As36ControlStorageProcessor& csp, devices::VirtualWorkstation& s)
{
    if (unconfiguredNoticed_.count(s.id()) != 0) return;
    // SSP builds every configured display's terminal unit block before the
    // console's first panel (the attended IPL SIGN ON included), so once the
    // console is bound and the machine has parked with every task waiting,
    // a missing block is configuration, not timing.
    if (!csp.idleEventWait()) return;
    bool consoleBound = false;
    for (auto& sp : m_.stations())
        if (sp->isConsole() && sp->tubAddress != 0) consoleBound = true;
    if (!consoleBound) return;
    auto unitOf = [](const devices::VirtualWorkstation& w) { return (w.port() << 4) | w.address(); };
    const int unit = unitOf(s);
    if (csp.resolveConfiguredTubByUnit(unit) != 0) return;

    std::string configured;
    for (auto& sp : m_.stations()) {
        if (sp->isPrinter()) continue;
        if (!sp->isConsole() && csp.resolveConfiguredTubByUnit(unitOf(*sp)) == 0) continue;
        configured += (configured.empty() ? "" : ", ") + sp->id();
    }
    unconfiguredNoticed_.insert(s.id());
    const bool told = s.presentNotice({
        "SIM/36",
        "",
        fmt::format("Work station {} is not configured in SSP.", s.id()),
        "",
        fmt::format("SSP has no display station at unit {:02X}.", unit),
        fmt::format("Display stations SSP has configured: {}", configured),
        "",
        "Disconnect and choose one of those, or add this station with CNFIGSSP",
        "and IPL again.",
    });
    host::print("station {}: client attached, but SSP has no display at unit {:02X} (configured: {}); {}\n",
               s.id(), unit, configured, told ? "the client was told" : "the client could not be told");
}

}  // namespace sim36::monitor
