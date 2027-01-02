// What the native control storage processor holds between two power-ons.
//
// A power-on assigns a new As36PowerOnState over the old one, so a member
// declared here starts every IPL as it starts a new machine.  The parts that
// refer to the machine (the system queue space, the action control elements,
// the transient area) are outside it and have a reset of their own.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Devices/DeviceSet.h"
#include "Processors/ControlStorage/AtrFile.h"
#include "Processors/ControlStorage/DirectArea.h"
#include "Processors/ControlStorage/GuestHeap.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/TaskWorkArea.h"

namespace sim36::processors::controlstorage {

// A member whose bytes the loader has read, keyed by its program block.
struct LoadedMember {
    std::string name;        // 5-character member name from the load header
    long long extentSector;  // 0-based extent the bytes were read from
    int logicalBase;         // guest address the member runs at (pb+12 << 11)
};

class As36PowerOnState {
public:
    // Who owns the MSP's registers (As36LiveOwner.members.inc).
    enum class LiveOwnerState : uint8_t { Idle = 0, Running = 1, Saved = 2 };
    struct LiveOwner {
        LiveOwnerState state = LiveOwnerState::Running;
        int requestBlock = 0;
    };

    // A native caller of the transfer routine that stays suspended while
    // guest code runs: the machine keeps this call stack outside guest
    // storage, so a per-task stack is the equivalent identity.
    enum class NativeTransferContinuation { TaskTermination, AbnormalEnd };

    // A task that has ended, with the request blocks it still had.
    struct TerminatedTask {
        int taskBlock = 0;
        std::vector<int> requestBlocks;
    };

    // The native system trace that transient 0E (set trace) drives and SVC 1A
    // (the log SVC) logs into.  Each field is an emulator-layer member, all
    // zero until a trace request sets them (only the trace routines write
    // them).  The trace control area itself is the #SYSTRAC disk sector
    // whose 1-based address is in low storage 0A0F.
    struct NativeTrace {
        uint8_t status = 0;
        uint8_t options = 0;              // block +02 & F8, low 3 bits kept
        uint8_t flags = 0;                // bits 01/02/04: block +02 bits 08/80/20
        std::array<uint8_t, 96> svcFlags{};   // one byte per SVC, bit 01
        int next = 0;                     // the next table entry (real address)
        int end = 0;                      // the last byte of the table
        int start = 0;                    // where the table wraps to
        int tableSectors = 0;         // block +12, the table size in sectors
        int diskSector = 0;               // block +37..39
        int diskSpan = 0;
        int diskWritten = 0;
    };

protected:
    static constexpr int kModuleStorageLow = 0x700000, kModuleStorageHigh = 0x800000;

    // The action controller as SVC 0B sees it.
    struct PendingSetAction {
        uint8_t mask;
        uint16_t iar;
        int taskBlock;
        std::string member;
    };
    struct ActionMaskCoverage {
        uint8_t mask = 0;
        int seen = 0, coalesced = 0, discharged = 0, undischarged = 0;
        uint16_t lastIar = 0;
        int lastTaskBlock = 0;
        std::string lastMember;
    };
    // The image a system transient had in the area when another load
    // displaced it, keyed by its program block: what the area would still
    // hold for it had the displacing load not happened.  A reacquire puts
    // this back rather than the disk copy, because SSP transients keep
    // working storage inside their own image.
    struct DisplacedTransientImage {
        int sector = 0;
        int sectors = 0;
        std::vector<uint8_t> bytes;
    };

    // ---- the processor ---------------------------------------------------
    // Control storage, not guest storage: SVC 04's transfer control table
    // pointer lives here and nowhere else.
    DirectArea directArea_;
    AtrFilePool atrFiles_;
    TaskWorkArea twa_;
    // The disk records the table this IPL walked carries; the attachment map
    // follows them.
    GuestLowStorage::DiskRecords diskRecords_ = GuestLowStorage::DiskRecords::Advanced36;
    // What the last chainStepValid failure found, so a caller can tell a
    // corrupt chain from an ordinary "already queued" / "not queued" answer.
    std::string chainCorruption_;
    // A machine check raised inside a supervisor call that the call itself
    // cannot return: svc() refuses the call with it.
    std::string pendingMachineCheck_;
    // The request block whose device call is being serviced, or 0.
    int deviceBufferRequestBlock_ = 0;
    std::string deviceBufferRefusal_;
    std::string lastRefusal_;

    int currentTaskBlock_ = 0;
    int currentRequestBlock_ = 0;
    bool inSupervisorCall_ = false;
    bool redispatch_ = false;
    bool systemPowerOffRequested_ = false;
    int dispatchDepth_ = 0;
    int currentTransientProgramBlock_ = 0;
    std::map<int, DisplacedTransientImage> displacedTransientImages_;

    // Retained device ACEs, keyed by IOB: a request the device could not
    // complete synchronously keeps its element until the response arrives.
    std::map<int, int> pendingDeviceAces_;

    // Work spaces, keyed by the storage block's guest address.
    std::map<int, std::unique_ptr<WorkSpaceHeap>> workSpaces_;
    // Module residency: program block -> real address of its bytes; storage
    // block -> per-page frames.
    std::map<int, int> moduleStorage_;
    std::map<int, int> workSpaceStorage_;
    std::map<int, std::vector<int>> workSpaceStoragePages_;
    std::vector<std::pair<int, int>> moduleStorageFree_;   // (address, bytes), sorted
    std::map<int, int> moduleStorageSize_;
    int moduleStorageNext_ = kModuleStorageLow;
    std::map<int, LoadedMember> memberByProgramBlock_;

    // ---- the dispatcher and the action controller ---------------------------
    // Async children built by a transfer but not yet readied.
    std::vector<int> pendingAsyncChildren_;
    // Console sign-on phase ordering: the phase-2 job task captured when an
    // asynchronous transfer enters the sign-on job entry member, and whether
    // it has been dispatched at least once.
    int phase2SvatJobTask_ = 0;
    bool phase2SvatDispatched_ = false;
    // The two status words: masks below 0x40 and at or above it.
    uint64_t actionStatusLow_ = 0;
    uint64_t actionStatusHigh_ = 0;
    std::deque<PendingSetAction> actionQueue_;
    std::map<uint8_t, ActionMaskCoverage> actionCoverage_;

    // ---- register ownership ---------------------------------------------------
    LiveOwner liveOwner_;
    bool hostDispatchPending_ = false;
    // The guest has entered the control processor since the run loop last
    // looked for host events.
    bool enteredSinceHostLook_ = true;
    // The no-task exit was taken inside the current supervisor context: the
    // owner becomes Idle when that context closes, unless a later dispatch
    // in the same context selects a task.
    bool parkPending_ = false;
    // An ownership or queue machine check stopped the machine outside a
    // supervisor call: not an idle park a later event may resume.
    bool ownerCheckStopped_ = false;
    // monitorSupervisorCall is running a call at the idle park.
    bool monitorCallAtPark_ = false;

    // ---- transfer and task creation ---------------------------------------------
    std::map<int, std::vector<NativeTransferContinuation>> nativeTransferContinuations_;
    // Ended tasks whose storage is not freed yet (freeTerminatedTasks).
    std::vector<TerminatedTask> terminatedTasks_;
    // The task identifier counter: host state on the machine, host state
    // here.  Identifiers allocated this way are always even.
    int taskIdCounter_ = 0;
    // The request block that was current when a task was created; written
    // and never read back, kept because the store is real.
    int requestBlockBeforeAttach_ = 0;
    // The system measurement facility's state bit, native controller state
    // kept outside guest low storage; task creation reads it to decide the
    // shape of every subsequently created task.
    bool systemMeasurementEnabled_ = false;
    NativeTrace nativeTrace_;
    bool pseudoIplRequested_ = false;
    std::string pseudoIplSource_;

    // ---- work stations ------------------------------------------------------------
    // The retained device elements: a Read Input Fields result held for
    // re-delivery onto the mapped block's own resident frame, keyed by the
    // read's owner task.
    std::map<int, devices::DeviceSet::DeferredWorkStationInput> deferredWsInput_;
    int transferredWorkStationTub_ = 0;
    bool transferredAutoSignOn_ = false;
    // Every unit that has been transferred, with its auto-sign-on choice: the
    // scalar above is only "most recently bound".
    std::map<int, bool> transferredWorkStations_;
    int pendingTransferredWorkStationTub_ = 0;
    bool pendingTransferAutoSignOn_ = false;
    bool lastM36WorkStationTransferPostedGuestWork_ = false;
    // The TU whose type-ahead is being held, so the hold is traced once.
    int typeAheadHeldTub_ = 0;
    int pendingConfigurePowerOnTub_ = 0;
    // Retained for checkpoint compatibility; new runs leave them zero.
    int wsDeviceStatusPending_ = 0;
    int wsDeviceStatusDelivered_ = 0;
    std::map<int, int> wsPresentByTask_;
};

}  // namespace sim36::processors::controlstorage
