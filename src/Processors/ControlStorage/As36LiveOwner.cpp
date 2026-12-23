// The Advanced/36 control storage processor: who owns the MSP's registers.
//
// The request block is the register save area.  A task's registers are
// either live in the MSP (Running), spilled to its request block while the
// control processor works for it (Saved), or the machine is parked with no
// task at all (Idle).  Everything that moves registers between the MSP and
// a request block is in this file, and checks the owner before it does:
// reloading a block over a task that is still running rewinds it to its
// last supervisor call, and spilling into another task's block corrupts
// that task.  Either is a control processor machine check.
//
// The boundaries that load registers are the supervisor call's close (and
// the assist's and level 5's, which have the same shape), the host driver's
// preemption point, the resume from the idle park, and the monitor's resume.
// A post never moves registers: it readies its task and asks for the
// dispatcher, and the next boundary honours the request.
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"

#include <array>

#include <fmt/format.h>

#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/TaskBlock.h"

namespace sim36::processors::controlstorage {

const char* As36ControlStorageProcessor::liveOwnerName(LiveOwnerState s)
{
    switch (s) {
        case LiveOwnerState::Idle: return "idle";
        case LiveOwnerState::Running: return "running";
        case LiveOwnerState::Saved: return "saved";
    }
    return "?";
}

std::string As36ControlStorageProcessor::describeLiveOwner() const
{
    if (liveOwner_.state == LiveOwnerState::Idle) return "idle";
    return fmt::format("{}({:06X})", liveOwnerName(liveOwner_.state), liveOwner_.requestBlock);
}

void As36ControlStorageProcessor::setLiveOwner(LiveOwnerState state, int rb)
{
    liveOwner_.state = state;
    liveOwner_.requestBlock = state == LiveOwnerState::Idle ? 0 : rb;
    parkPending_ = false;
    ownerCheckStopped_ = false;
}

// The check raised by an ownership violation.  The offending move is not
// made.  Inside a supervisor call the call is refused with the reason, so
// the stop names it; outside one the MSP is halted directly.
bool As36ControlStorageProcessor::ownershipCheck(const std::string& what, const std::string& site)
{
    const std::string reason =
        fmt::format("machine check: register ownership: {} at {} (owner {}, current task {:06X} rb {:06X})", what, site,
                    describeLiveOwner(), currentTaskBlock_, currentRequestBlock_);
    trace_.csp("{}", reason);
    m_.reportCheck("machine check - register ownership", 0x1000, reason);
    if (inSupervisorCall_) {
        if (pendingMachineCheck_.empty()) pendingMachineCheck_ = reason;
    } else {
        ownerCheckStopped_ = true;
        if (msp_ != nullptr) msp_->halt(reason);
    }
    return false;
}

// Spill the MSP's registers into the request block: a prefix byte and a
// low halfword per index register, because an index register is 24 bits
// and its top byte is the PACT prefix for that addressing path.  WR4..WR7
// are part of the save area too: a call that returns a work register
// writes the block, and the guest must not read the stale live register.
void As36ControlStorageProcessor::saveRegisters(int rb)
{
    if (rb == 0) return;
    m_.writeByte(rb + RequestBlock::kOffPdir, m_.msp.pactDir);
    m_.writeByte(rb + RequestBlock::kOffXr1High, m_.msp.pactXr1);
    m_.writeHalf(rb + RequestBlock::kOffXr1Low, m_.msp.xr1);
    m_.writeByte(rb + RequestBlock::kOffXr2High, m_.msp.pactXr2);
    m_.writeHalf(rb + RequestBlock::kOffXr2Low, m_.msp.xr2);
    m_.writeByte(rb + RequestBlock::kOffPiar, m_.msp.pactIar);
    m_.writeByte(rb + RequestBlock::kOffPsr, m_.msp.psr());
    m_.writeHalf(rb + RequestBlock::kOffIar, m_.msp.iar);
    m_.writeHalf(rb + RequestBlock::kOffArr, m_.msp.arr);
    for (int n = 4; n <= 7; n++) RequestBlock::writeWr(m_, rb, n, m_.msp.wr[n]);
    // rb+19 bit 0 is the task's privilege byte, the one the SVC handler tests
    // against its per-R-byte table and Set Task Privileged (SVC 0A) clears; zero means privileged.  It is the saved
    // image of PMR bit 7: an SSP program drops privilege with LPMR, asks
    // for it back with SVC 0A and then issues a privileged LPMR, so the bit
    // has to travel through the request block in both directions.  Bit 0x80
    // is the saved image of PMR bit 0, dispatching disabled: it belongs to
    // the task too, and SVC 0C sets it and SVC 0D restores it there.
    m_.writeByte(rb + RequestBlock::kOffPrivilege,
                 static_cast<uint8_t>((m_.readByte(rb + RequestBlock::kOffPrivilege) & ~machine::MspRegisters::kPmrOwnBits) |
                                      (m_.msp.pmr() & machine::MspRegisters::kPmrOwnBits)));
}

void As36ControlStorageProcessor::restoreRegisters(int rb)
{
    if (rb == 0) return;
    m_.msp.pactDir = m_.readByte(rb + RequestBlock::kOffPdir);
    m_.msp.pactXr1 = m_.readByte(rb + RequestBlock::kOffXr1High);
    m_.msp.xr1 = m_.readHalf(rb + RequestBlock::kOffXr1Low);
    m_.msp.pactXr2 = m_.readByte(rb + RequestBlock::kOffXr2High);
    m_.msp.xr2 = m_.readHalf(rb + RequestBlock::kOffXr2Low);
    m_.msp.pactIar = m_.readByte(rb + RequestBlock::kOffPiar);
    m_.msp.loadPsr(m_.readByte(rb + RequestBlock::kOffPsr));
    m_.msp.iar = m_.readHalf(rb + RequestBlock::kOffIar);
    m_.msp.arr = m_.readHalf(rb + RequestBlock::kOffArr);
    for (int n = 4; n <= 7; n++) m_.msp.wr[n] = RequestBlock::readWr(m_, rb, n);
    m_.msp.setPmr(static_cast<uint8_t>((m_.msp.pmr() & ~machine::MspRegisters::kPmrOwnBits) |
                                       (m_.readByte(rb + RequestBlock::kOffPrivilege) & machine::MspRegisters::kPmrOwnBits)));
}

bool As36ControlStorageProcessor::enterSupervisorContext(const std::string& site)
{
    if (liveOwner_.state != LiveOwnerState::Running) return true;
    if (liveOwner_.requestBlock != currentRequestBlock_)
        return ownershipCheck(fmt::format("spill into rb {:06X}, which the running owner does not own",
                                          currentRequestBlock_),
                              site);
    saveRegisters(currentRequestBlock_);
    liveOwner_.state = LiveOwnerState::Saved;
    return true;
}

bool As36ControlStorageProcessor::leaveSupervisorContext(const std::string& site)
{
    if (parkPending_) {
        parkPending_ = false;
        liveOwner_ = LiveOwner{LiveOwnerState::Idle, 0};
        return true;
    }
    if (liveOwner_.state == LiveOwnerState::Running)
        return ownershipCheck(fmt::format("reload of rb {:06X} over the running owner", currentRequestBlock_), site);
    if (liveOwner_.state == LiveOwnerState::Idle) return true;
    if (liveOwner_.requestBlock != currentRequestBlock_)
        return ownershipCheck(fmt::format("close with rb {:06X} current but rb {:06X} saved", currentRequestBlock_,
                                          liveOwner_.requestBlock),
                              site);
    restoreRegisters(currentRequestBlock_);
    liveOwner_.state = LiveOwnerState::Running;
    return true;
}

void As36ControlStorageProcessor::abandonSupervisorContext(const std::string& site)
{
    (void)site;
    if (liveOwner_.state == LiveOwnerState::Saved && liveOwner_.requestBlock == currentRequestBlock_ && !parkPending_)
        liveOwner_.state = LiveOwnerState::Running;
}

bool As36ControlStorageProcessor::publishRegisters(const std::string& site)
{
    if (liveOwner_.state != LiveOwnerState::Running || liveOwner_.requestBlock != currentRequestBlock_)
        return ownershipCheck(fmt::format("publish into rb {:06X}, which is not the running owner's",
                                          currentRequestBlock_),
                              site);
    saveRegisters(currentRequestBlock_);
    return true;
}

bool As36ControlStorageProcessor::switchContext(int tb, int rb, const std::string& why)
{
    if (liveOwner_.state == LiveOwnerState::Running) {
        if (!enterSupervisorContext(why)) return false;
        trace_.csp("{}: preemptive switch {:04X} -> {:04X} - spilled the outgoing task's registers to request block "
                   "{:04X} (the SVC handler's entry spill) before repointing the ATR file",
                   why, currentTaskBlock_, tb, currentRequestBlock_);
    }
    // A selection made after the no-task exit inside this same context
    // undoes the park: there is a task to run after all.
    if (parkPending_ || liveOwner_.state == LiveOwnerState::Idle) {
        if (parkPending_ && msp_ != nullptr) msp_->start();
        parkPending_ = false;
    }
    currentTaskBlock_ = tb;
    currentRequestBlock_ = rb;
    liveOwner_ = LiveOwner{LiveOwnerState::Saved, rb};
    ownerCheckStopped_ = false;
    return true;
}

bool As36ControlStorageProcessor::enterSavedContext(int tb, int rb, const std::string& why)
{
    if (liveOwner_.state == LiveOwnerState::Running)
        return ownershipCheck(fmt::format("load of rb {:06X} (task {:06X}) over the running owner", rb, tb), why);
    currentTaskBlock_ = tb;
    currentRequestBlock_ = rb;
    restoreRegisters(rb);
    liveOwner_ = LiveOwner{LiveOwnerState::Saved, rb};
    return true;
}

void As36ControlStorageProcessor::repointSavedContext(int tb, int rb, const std::string& why)
{
    if (liveOwner_.state == LiveOwnerState::Running) {
        ownershipCheck(fmt::format("repoint to rb {:06X} (task {:06X}) while the owner is running", rb, tb), why);
        return;
    }
    currentTaskBlock_ = tb;
    currentRequestBlock_ = rb;
    if (liveOwner_.state == LiveOwnerState::Saved) liveOwner_.requestBlock = rb;
}

void As36ControlStorageProcessor::parkAtNoTaskExit(const std::string& reason)
{
    msp_->halt(reason);
    if (liveOwner_.state == LiveOwnerState::Running) {
        // Every caller is inside a supervisor context; a running owner here
        // is a broken boundary, and parking would lose its registers.
        ownershipCheck("no-task exit while the owner is running", reason);
        return;
    }
    parkPending_ = true;
}

// The host boundary.  At the park, any host work that readied a task is
// dispatched and its registers loaded; with a task running, a dispatch a
// post asked for switches context here, at a preemption point.
bool As36ControlStorageProcessor::dispatchAtHostBoundary(const std::string& call)
{
    if (liveOwner_.state == LiveOwnerState::Idle) return prepareResumeFromIdle(call);
    if (!hostDispatchPending_ || liveOwner_.state != LiveOwnerState::Running) return true;
    // SSP relies on switches only at preemption points (shared data is
    // mutated without locks between them): a stop elsewhere keeps the
    // request until the processor reaches one.
    if (msp_ != nullptr && !msp_->atPreemptionPoint()) return true;
    // The running task has disabled dispatching: it keeps the processor, and
    // the request waits until it enables dispatching again.
    if (!m_.msp.taskDispatchingEnabled()) return true;
    hostDispatchPending_ = false;
    // A selection of the running task changes nothing and moves no register;
    // any other spills it in switchContext and is loaded here.
    const bool wasInSvc = inSupervisorCall_;
    inSupervisorCall_ = true;
    dispatchDepth_++;
    dispatch(call);
    dispatchDepth_--;
    inSupervisorCall_ = wasInSvc;
    if (!pendingMachineCheck_.empty()) {
        std::string check;
        check.swap(pendingMachineCheck_);
        abandonSupervisorContext(call);
        trace_.csp("{}", check);
        if (msp_ != nullptr) msp_->halt(check);
        ownerCheckStopped_ = true;
        return false;
    }
    if (liveOwner_.state == LiveOwnerState::Running && !parkPending_) return true;
    return leaveSupervisorContext(call);
}

// The host event pump restarts a stopped MSP after it has delivered work.
// At the dispatcher's no-task exit that is meaningful only once a task has
// been dispatched.  A post can be accepted without one (a target that is not in
// an event wait keeps the element on its queue for its next SVC 02), and
// resuming then would run registers that belong to nobody.  Dispatch a task
// the work readied and load its registers, or report that the machine stays
// idle.
bool As36ControlStorageProcessor::prepareResumeFromIdle(const std::string& call)
{
    if (liveOwner_.state != LiveOwnerState::Idle) return dispatchAtHostBoundary(call);
    if (ownerCheckStopped_) return false;
    hostDispatchPending_ = false;
    const bool wasInSvc = inSupervisorCall_;
    inSupervisorCall_ = true;
    dispatchDepth_++;
    const bool dispatched = dispatch(call);
    dispatchDepth_--;
    inSupervisorCall_ = wasInSvc;
    if (!pendingMachineCheck_.empty()) {
        std::string check;
        check.swap(pendingMachineCheck_);
        if (msp_ != nullptr) msp_->halt(check);
        ownerCheckStopped_ = true;
        return false;
    }
    if (dispatched && liveOwner_.state == LiveOwnerState::Saved && !parkPending_) {
        leaveSupervisorContext(call);
        trace_.csp("{}: host work readied a task at the idle park; dispatched it, registers loaded from request block "
                   "{:06X}",
                   call, currentRequestBlock_);
        return true;
    }
    // The dispatch re-issued a waiting call that parked again, or found
    // nothing to run.
    leaveSupervisorContext(call);
    trace_.csp("{}: host work dispatched no task; the MSP stays at the dispatcher's no-task exit rather than resuming registers "
               "that belong to no task",
               call);
    return false;
}

// A supervisor call from the monitor.  Over a running owner the ordinary
// entry spill carries the arguments the monitor put in the MSP into the
// current block and the closing reload brings the results back.  At the
// idle park nothing is live to spill: the parked task's block is current,
// and its save area holds that task's registers for when it is dispatched
// again.  The arguments travel through that save area only for the length
// of the call; the parked task's image is put back afterwards.
bool As36ControlStorageProcessor::monitorSupervisorCall(SvcRequest& req)
{
    const int rb = currentRequestBlock_;
    if (liveOwner_.state != LiveOwnerState::Idle || rb == 0) return svc(req);
    const SaveAreaImage parked = saveAreaImage(rb);
    saveRegisters(rb);
    trace_.csp("SVC {:02X} from the monitor at the idle park: its arguments travel through rb {:06X}, whose save area "
               "is the parked task's and is put back when the call returns",
               req.r, rb);
    monitorCallAtPark_ = true;
    const bool ok = svc(req);
    monitorCallAtPark_ = false;
    if (liveOwner_.state != LiveOwnerState::Idle || currentRequestBlock_ != rb) {
        // The call dispatched: the context it left is the dispatcher's.
        trace_.csp("SVC {:02X} from the monitor at the idle park left register owner {}, current rb {:06X}", req.r,
                   describeLiveOwner(), currentRequestBlock_);
        return ok;
    }
    restoreRegisters(rb);
    putSaveAreaImage(rb, parked);
    return ok;
}

As36ControlStorageProcessor::SaveAreaImage As36ControlStorageProcessor::saveAreaImage(int rb) const
{
    static_assert(kSaveAreaFirst == RequestBlock::kOffPdir && kSaveAreaEnd == RequestBlock::kOffWr4 + 8,
                  "the save area runs from PDIR to WR7");
    SaveAreaImage image{};
    for (int i = 0; i < kSaveAreaEnd - kSaveAreaFirst; i++) image[i] = m_.readByte(rb + kSaveAreaFirst + i);
    return image;
}

void As36ControlStorageProcessor::putSaveAreaImage(int rb, const SaveAreaImage& image)
{
    for (int i = 0; i < kSaveAreaEnd - kSaveAreaFirst; i++) m_.writeByte(rb + kSaveAreaFirst + i, image[i]);
}

}  // namespace sim36::processors::controlstorage
