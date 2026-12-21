// The Advanced/36 control storage processor: task creation, the control
// block factory, user area pages, the task work area allocator, SMFC, the
// print buffer and the control storage transient bodies.
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"

#include "Devices/WorkStationController.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <ctime>

#include <fmt/format.h>

#include "Processors/ControlStorage/CspControlStorage.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/ProgramBlock.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Processors/ControlStorage/WrkParameterList.h"
#include "Storage/Ebcdic.h"

namespace sim36::processors::controlstorage {

namespace {

// Case-insensitive comparison of two ASCII strings.
bool sameIgnoringCase(const std::string& a, const char* b)
{
    std::size_t n = 0;
    while (b[n] != 0) n++;
    if (a.size() != n) return false;
    for (std::size_t i = 0; i < n; i++)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

}  // namespace

// =====================================================================
// task creation: the asynchronous transfer's task builder
// =====================================================================

// Apply the state-changing half of native action 0x1A.  Sub-actions 1 and 5
// enter the size action, action 4 the stop action; start/retrieve own
// additional native objects and do not change this task-shape bit.
bool As36ControlStorageProcessor::applySystemMeasurementAction(uint8_t action, const std::string& call)
{
    bool guestOwnsState = (m_.readByte(0x08B4) & 0x80) != 0;
    switch (action) {
        case 1:
        case 5:
            if (!guestOwnsState) systemMeasurementEnabled_ = true;
            trace_.csp("{}: native $NUSMF action {} -> the measurement size action; guest 08B4.80 {}, host measurement bit {}", call, action,
                       guestOwnsState ? "set" : "clear", systemMeasurementEnabled_ ? "set" : "clear");
            return true;
        case 4:
            if (!guestOwnsState) systemMeasurementEnabled_ = false;
            trace_.csp("{}: native $NUSMF action 4 -> the measurement stop action; guest 08B4.80 {}, host measurement bit {}", call,
                       guestOwnsState ? "set" : "clear", systemMeasurementEnabled_ ? "set" : "clear");
            return true;
        default:
            trace_.csp("{}: native $NUSMF action {} does not alter the task-creation measurement-block state", call, action);
            return action == 2 || action == 3;
    }
}

// Build a task: one allocation holding the task block, the return ACE
// (Q bit 7), the measurement block (SMF on) and the task's first request
// block; an identifier; a place on queue 39 and on the 0x0F1F chain; and
// the new task made current.  The new task is NOT made ready: it waits on
// TB_STAT2 bit 0x40 until the loader posts its program resident.
int As36ControlStorageProcessor::attachNewTask(int pb, int callerTb, int callerRb, uint8_t q, const std::string& call,
                                               int& rb)
{
    constexpr uint8_t kReturnToCaller = 0x01;   // Q bit 7

    rb = 0;

    int requestUnits = requestBlockUnits(pb, callerRb);
    int aceUnits = (q & kReturnToCaller) != 0 ? kReturnAceUnits : 0;
    int measurementUnits = systemMeasurementBlockUnits(call);
    int units = requestUnits + kTaskBlockUnits + aceUnits + measurementUnits;

    int block = heap_.allocate(units * GuestHeap::kGranularity, call + " task creation TB/ACE/RB");
    if (block == 0) {
        trace_.csp("{}: task creation asked the system queue space for {} unit(s) - {} for the task block, {} for the request block, {} for a "
                   "return ACE, {} for a measurement block - and the system queue space has no room",
                   call, units, kTaskBlockUnits, requestUnits, aceUnits, measurementUnits);
        return 0;
    }

    // The whole allocation is cleared.
    for (int i = 0; i < units * GuestHeap::kGranularity; i++) m_.writeByte(block + i, 0);

    int tb = block;
    bool internalAttach = q == kInternalAttachQByte;

    // ---- the identifier, and the priority floor -----------------------
    // The internal-attach arm gives the task floor 0xF0 and never looks at
    // WR5; every other caller takes the floor from the CALLER's tb+20 and
    // the identifier from WR5 when the caller supplied one.
    int id;
    int requestedId = 0;
    if (internalAttach) {
        m_.writeByte(tb + TaskBlock::kOffPriorityFloor, kInternalAttachPriority);
        id = 0;
    } else {
        m_.writeByte(tb + TaskBlock::kOffPriorityFloor, m_.readByte(callerTb + TaskBlock::kOffPriorityFloor));
        id = RequestBlock::readWr(m_, callerRb, 5);
        requestedId = id;
        m_.writeHalf(tb + TaskBlock::kOffTaskId, static_cast<uint16_t>(id));
    }

    if (id == 0) {
        id = allocateTaskId(call);
        m_.writeHalf(tb + TaskBlock::kOffTaskId, static_cast<uint16_t>(id));
    }

    // The identifier goes back to the caller in WR5, and WR7, when the
    // caller set one, overrides the priority floor.
    if (!internalAttach) {
        RequestBlock::writeWr(m_, callerRb, 5, static_cast<uint16_t>(id));
        uint16_t wr7 = RequestBlock::readWr(m_, callerRb, 7);
        if (wr7 != 0) m_.writeByte(tb + TaskBlock::kOffPriorityFloor, static_cast<uint8_t>(wr7));
    }

    // ---- the task block's fixed fields -------------------------------
    uint8_t floor = m_.readByte(tb + TaskBlock::kOffPriorityFloor);
    m_.writeHalf(tb + TaskBlock::kOffState, kNewTaskState);
    m_.writeByte(tb + kTbLongWaitMark, 250);
    m_.writeByte(tb + TaskBlock::kOffPriority, floor);
    m_.writeByte(tb + TaskBlock::kOffStatus, kNewTaskStatus);
    m_.writeHalf(tb, TaskBlock::kEyecatcher);

    // A program block that is neither reusable nor whatever bit 0x20 marks
    // is claimed by the new task: the second writer of pb+37..39.
    uint8_t pbFlags = m_.readByte(pb + ProgramBlock::kOffFlags57);
    if ((pbFlags & 0x30) == 0) {
        m_.writeAddr24(pb + ProgramBlock::kOffOwningTask, tb);
        trace_.csp("{}: task creation claims program block {:04X} for the new task - pb+57 = {:02X} has neither bit 20 nor bit "
                   "10, so pb+37..39 = {:04X}",
                   call, pb, pbFlags, tb);
    }

    // ---- the cursor over the rest of the allocation -------------------
    int cursor = tb + kTaskBlockBytes;

    if (aceUnits != 0) {
        // The element describes the CALLER (the current blocks have not been
        // switched yet), so the element the caller will later wait on
        // carries the caller's registers and task block, and hangs off
        // tb+17..19.  An element built for a privileged requester (caller
        // rb+19 bit 0 clear) also carries flag 0x40.
        ActionControlElement::build(m_, cursor, callerRb, callerTb, q);
        if ((m_.readByte(callerRb + RequestBlock::kOffPrivilege) & 0x01) == 0)
            m_.writeByte(cursor + ActionControlElement::kOffFlags,
                         static_cast<uint8_t>(m_.readByte(cursor + ActionControlElement::kOffFlags) | 0x40));
        m_.writeAddr24(tb + TaskBlock::kOffReturnAce, cursor);
        trace_.csp("{}: Q bit 7 asks for control back, so task creation builds an action control element at {:04X} and stores it "
                   "at tb+17..19. The element builder's ace+28 includes privileged-requester bit 0x40 when caller rb+8 "
                   "bit 0 is clear",
                   call, cursor);
        cursor += ActionControlElement::kSize;
    }

    if (measurementUnits != 0) {
        // The stored pointer is intentionally biased: the reader subtracts
        // two, reads the length at +4 (block+62), then subtracts that length
        // from block+64 to recover the record origin.
        int measurementBlock = cursor;
        m_.writeHalf(measurementBlock, 0xE2D4);   // EBCDIC "SM"
        m_.writeHalf(measurementBlock + 62, 64);
        m_.writeAddr24(tb + TaskBlock::kOffMeasurementBlock, measurementBlock + 61);
        trace_.csp("{}: task creation builds SM block {:04X}-{:04X}, length 0040; tb+49..51 = {:04X} (block+61)", call,
                   measurementBlock, measurementBlock + 63, measurementBlock + 61);
        cursor += measurementUnits * GuestHeap::kGranularity;
    }

    // ---- the new task's first request block ---------------------------
    rb = cursor;
    buildRequestBlock(rb, requestUnits, pb, tb, callerRb);

    // The new task's root request block has no caller to return to: with
    // Q bit 7 the requester is handed back through the return ACE at
    // tb+17..19, not through the rb prev-chain, so rb+3..5 is zeroed.  This
    // is what sends the root exit to the task-termination arm instead of
    // resuming a dead frame.
    m_.writeAddr24(rb + RequestBlock::kOffPrevious, 0);

    // ---- the two queues ----------------------------------------------
    // Queue 39, chain 27, flags C7: the same priority insert the task post
    // and SVC 24 make on the task priority queue.
    queueOperation(GuestLowStorage::queueHeader(kTaskPriorityQueue), tb, TaskBlock::kChainLastQueue39, kTaskPriorityFlags);
    // A plain FIFO append onto the task block at guest 0x0F00's own
    // tb+29..31.
    queueOperation(GuestLowStorage::kTaskBlock + kTbChildChainLast - 2, tb, kTbChildChainLast, 0x00);

    // ---- and the new task becomes the current one ---------------------
    // No redispatch is requested: the machine's dispatcher re-runs at the
    // top of its own loop and selects from the ready list, which this task
    // is deliberately not on.
    requestBlockBeforeAttach_ = currentRequestBlock_;
    repointSavedContext(tb, rb, call);

    trace_.csp("{}: task creation - task {:04X} id {:04X} (requested WR5 {:04X}), priority {:02X}, request block {:04X} ({} "
               "unit(s)); tb+4..5 = {:04X}, so it is WAITING on TB_STAT2 bit 40 until the transfer completion posts it. "
               "Queued on 39 and on the chain at guest {:04X}; the emulator layer keeps the outgoing request block {:04X}",
               call, tb, id, requestedId, floor, rb, requestUnits, kNewTaskState,
               GuestLowStorage::kTaskBlock + kTbChildChainLast, requestBlockBeforeAttach_);
    return tb;
}

// The identifier counter is stepped by TWO, a 16-bit value of zero is
// skipped, and the candidate is looked up on queue header 39 by the task
// identifier at tb+2..3; a hit means the identifier is in use.  The IPL
// task's identifier (0x0009, odd) is seeded, not allocated, and cannot
// collide with this counter.
int As36ControlStorageProcessor::allocateTaskId(const std::string& call)
{
    for (int tries = 0; tries < 0x10000; tries++) {
        taskIdCounter_ = (taskIdCounter_ + 2) & 0xFFFFFFF;
        int candidate = taskIdCounter_ & 0xFFFF;
        if (candidate == 0) continue;
        if (findTaskById(candidate, 0) != 0) continue;
        trace_.csp("{}: task creation allocates task id {:04X} from the emulator layer's task-id counter", call, candidate);
        return candidate;
    }

    trace_.csp("{}: every one of the 32 767 even task identifiers is on queue 39 - task creation's search loop does not "
               "terminate on the real machine either",
               call);
    return 0;
}

// Four units are added to a task's allocation when the system measurement
// facility is on.  Nothing on this machine starts the facility unless the
// native action does, so the bit is normally clear and no block is built.
int As36ControlStorageProcessor::systemMeasurementBlockUnits(const std::string& call)
{
    int units = systemMeasurementEnabled_ ? 4 : 0;
    trace_.csp("{}: task creation reads the host measurement bit {}; measurement allocation {} unit(s)", call,
               systemMeasurementEnabled_ ? "set" : "clear", units);
    return units;
}

// The request block builder both arms of a transfer share: +3..5 the
// CALLER's request block, +47 zero, +2 the length in 16-byte units, +40 no
// map table entries yet, +41..43 the program block, +49..51 FFFFFF, and the
// task relinked to it.  Which task block is relinked is the one thing that
// differs between the two callers.
void As36ControlStorageProcessor::buildRequestBlock(int rb, int units, int pb, int tb, int callerRb)
{
    m_.writeHalf(rb, GuestLowStorage::kEyeRequestBlock);
    m_.writeByte(rb + RequestBlock::kOffLengthUnits, static_cast<uint8_t>(units));
    m_.writeAddr24(rb + RequestBlock::kOffPrevious, callerRb);
    m_.writeByte(rb + kRequestBlockTransientMark, 0);
    m_.writeByte(rb + RequestBlock::kOffMapEntryCount, 0);
    m_.writeAddr24(rb + RequestBlock::kOffProgramBlock, pb);
    m_.writeAddr24(rb + RequestBlock::kOffSentinel, 0xFFFFFF);
    m_.writeAddr24(tb + TaskBlock::kOffRequestBlock, rb);
}

// =====================================================================
// SVC 31 ATASK, SVC 32 DTASK, and the control-block factory
// =====================================================================

// SVC 31, ATASK (SA21-9436 3-126): "assigns and formats a program block in
// the system queue space, and allocates a swap area in the task work area.
// A task work area allocate failure results in a return to the caller with
// the PSR set to high.  Otherwise, the PSR is returned set to equal."
// Q-byte bit 3 "allocate maximum swap area", WR6 "the region size in the
// high byte and the main storage size in the low byte", XR1 out.  The name
// is a false friend: ATASK assigns task-work-area-backed storage, it does
// not attach a task.
bool As36ControlStorageProcessor::attachTask(SvcRequest& req)
{
    constexpr uint8_t kMaximumSwapArea = 0x10;   // Q-byte bit 3
    constexpr uint8_t kWaitForSpace = 0x01;      // Q-byte bit 7

    int rb = req.requestBlock;
    int wr6 = RequestBlock::readWr(m_, rb, 6);
    int regionPages = (wr6 >> 8) & 0xFF;
    int mainStoragePages = wr6 & 0xFF;

    uint8_t flags = ControlBlock::kFlagSwapArea;
    if ((req.q & kMaximumSwapArea) != 0) flags |= ControlBlock::kFlagMaximumSwapArea;

    trace_.csp("SVC 31: ATASK, WR6 = {:04X} - region {} page(s), main storage {} page(s); storage-block builder flags {:02X}{}", wr6,
               regionPages, mainStoragePages, flags,
               (flags & ControlBlock::kFlagMaximumSwapArea) != 0 ? " (Q bit 3, maximum swap area)" : "");

    int failure;
    int pb = buildControlBlock(ControlBlock::kTypeProgramBlock, flags, regionPages, mainStoragePages, req.taskBlock, 0,
                               "SVC 31", failure);

    if (pb == 0) {
        if (failure == 0) {
            // The system queue space allocator has no failure return: an
            // exhausted pool is a machine stop, not a condition the caller
            // can see, so the call is refused rather than answered.
            trace_.csp("SVC 31: the system queue space has no room for a 64-byte program block. The system queue space "
                       "allocator has no failure return - it reaches the invalid-request abend, code 60, a machine stop - so there is no PSR condition "
                       "this can be reported as");
            return false;
        }
        return attachTaskFailed(req, failure, (req.q & kWaitForSpace) != 0);
    }

    // PB+18 is the initially resident count; PB+16 is the larger virtual
    // region backed by PB+24's task-work-area allocation.  Consume real MSP
    // frames only for the resident pages.  If SVC 12 later makes more pages
    // resident, ensureModuleStoragePages extends or relocates this extent
    // before the task-work-area page mapping publishes the new mappings.  BASIC's 28K/10K case is the
    // regression for that ordering: its four-page growth must not alias a
    // transient allocated after these initial ten pages.
    if (mainStoragePages != 0) {
        int storage = allocateModuleStorage(mainStoragePages, "SVC 31 ATASK resident pages");
        if (storage == 0) {
            deleteControlBlock(pb, "SVC 31 ATASK storage failure");
            trace_.csp("SVC 31: no real MSP page frames are available for the program block's {} initially resident "
                       "page(s) ({}-page virtual region)", mainStoragePages, regionPages);
            return false;
        }
        moduleStorage_[pb] = storage;
        trace_.csp("SVC 31: ATASK program block {:06X} has {} initially resident page(s) at real {:05X}; its "
                   "{}-page virtual region can acquire more backing through SVC 12",
                   pb, mainStoragePages, storage, regionPages);
    }

    // psr &= ~0x06; psr |= 0x01: "the PSR is returned set to equal".
    setCondition(req, kPsrEqual);

    // XR1 is written as a halfword and a prefix byte in the request block's
    // save area, which the dispatcher reloads on the way out.
    writeIndexRegister(rb, true, pb, true);

    // The block's first reference, and the ready page count squared with
    // the requested one.
    activateControlBlock(pb, "SVC 31");
    m_.writeHalf(pb + ProgramBlock::kOffPagesReady, static_cast<uint16_t>(m_.readHalf(pb + ProgramBlock::kOffPageCount)));

    trace_.csp("SVC 31: program block {:06X} formatted and returned in XR1 - PSR Equal, use count 1, pb+20 = pb+18 = {}", pb,
               m_.readHalf(pb + ProgramBlock::kOffPageCount));
    return true;
}

// The failure arm: Q bit 7 set takes a general wait unconditionally with
// the failure code as its mask; a waitable failure code without bit 7
// depends on a native word nothing on this machine sets, so the condition
// is returned.  The manual says High; the code writes Low, and the code is
// followed.
bool As36ControlStorageProcessor::attachTaskFailed(SvcRequest& req, int failure, bool waitRequested)
{
    constexpr int kWaitableFailureCode = 0x4000;   // (code & 0xFF00)

    if (waitRequested) {
        trace_.csp("SVC 31: the swap area could not be allocated and the Q-byte's bit 7 is set, which takes ATASK to "
                   "the event wait with the mask {:04X}. SA21-9436 3-126 says bits 4-7 must be zero, so a guest that "
                   "reaches this is outside the architected call",
                   failure & 0xFFFF);
        return supervisorGeneralWait(req.taskBlock, failure & 0xFFFF, "SVC 31");
    }

    if ((failure & 0xFF00) == kWaitableFailureCode) {
        trace_.csp("SVC 31: task-work-area allocation failure code {:04X} is the one ATASK tests for, so whether it waits "
                   "depends on the emulator layer's heap-extend word - the word the task-work-area heap's assign tests "
                   "before it extends the heap. Nothing in this machine extends the task work area, so the word is zero "
                   "and ATASK returns the condition instead of waiting",
                   failure & 0xFFFF);
    }

    setCondition(req, kPsrLow);
    trace_.csp("SVC 31: no swap area - PSR Low. NOTE: SA21-9436 3-126 says this condition is HIGH; ATASK sets psr &= ~0x05 "
               "| 0x02, which is the same Low that SVC 2C's documented failure sets. The code is followed, the "
               "manual is recorded");
    return true;
}

// SVC 32, DTASK (SA21-9436 3-127): "issued whenever there has been a
// failure to attach a task and the ATASK is already completed ... dequeues
// and frees the program block and deallocates any associated swap area".
// The whole of DTASK is the deactivate: drop one reference and delete the
// block when the last one goes.  XR1 is used as a real address.
bool As36ControlStorageProcessor::detachTask(SvcRequest& req)
{
    int rb = req.requestBlock;
    int pb = RequestBlock::readXr1Field(m_, rb);

    if (req.q != 0) {
        trace_.csp("SVC 32: the Q-byte is {:02X} and SA21-9436 3-127 requires zero; DTASK does not test it and neither "
                   "does this",
                   req.q);
    }

    uint16_t eye = pb != 0 && pb + 2 <= m_.backingBytes() ? m_.readHalf(pb) : static_cast<uint16_t>(0);
    if (eye != GuestLowStorage::kEyeProgramBlock && eye != GuestLowStorage::kEyeSystemBlock) {
        // A GUARD, not a recovered rule: the machine accepts whatever it is
        // handed, and freeing an arbitrary address would corrupt guest
        // storage.
        trace_.csp("SVC 32: XR1 = {:06X} has eyecatcher {:04X}, which is neither PB ({:04X}) nor SB ({:04X}). The control-block "
                   "deactivation does not check - this is a guard, not a recovered rule",
                   pb, eye, GuestLowStorage::kEyeProgramBlock, GuestLowStorage::kEyeSystemBlock);
        return false;
    }

    trace_.csp("SVC 32: DTASK on program block {:06X}", pb);
    deactivateControlBlock(pb, "SVC 32");
    return true;
}

// The factory behind SVC 31, SVC 10 and every work space in the machine.
// Arguments (type, flags, arg3, arg4, tb, entry): +8 the flags, +4 the
// type, +16 arg3, +0 the eyecatcher, +18 and +42 arg4, +22 0xFFFF,
// +24..26 the swap area reference + 1, +37..39 the task block's guest
// address, and for a program block built from a transfer table entry
// +48..50 the entry's sector and +52 its attribute.  The finished block is
// queued LIFO on the head its type selects.
int As36ControlStorageProcessor::buildControlBlock(uint8_t type, uint8_t flags, int arg3, int arg4, int taskBlock,
                                                   int entry, const std::string& call, int& failureCode)
{
    failureCode = 0;

    // Type 1 and type 0xCF get the 64-byte "PB"; anything else the 48-byte
    // "SB".
    bool programBlock = type == ControlBlock::kTypeProgramBlock || type == ControlBlock::kTypeProgramBlockAlt;
    int bytes = programBlock ? ProgramBlock::kBytes : StorageBlock::kBytes;
    uint16_t eyecatcher = programBlock ? GuestLowStorage::kEyeProgramBlock : GuestLowStorage::kEyeSystemBlock;

    int block = heap_.allocate(bytes, call + (programBlock ? " program block" : " storage block"));
    if (block == 0) return 0;
    for (int i = 0; i < bytes; i++) m_.writeByte(block + i, 0);

    // Flags bit 0x40 asks for a task work area block: (arg3 * 8) + 2
    // sectors, or a flat 256 + 2 when flags bit 0x10 is on.
    int swapArea = 0, swapSectors = 0;
    if ((flags & ControlBlock::kFlagSwapArea) != 0) {
        swapSectors = swapAreaSectors(flags, arg3);
        std::string swapWhy;
        swapArea = allocateSwapArea(swapSectors, swapWhy);
        if (swapArea < 0) {
            // The block is given back and the caller gets 0x800000 | the
            // allocator's code.
            heap_.free(block, bytes);
            failureCode = kTranslatedBit | ControlBlock::kTaskWorkAreaFullCode;
            trace_.csp("{}: no {} sector(s) of task work area for a swap area ({}); the storage-block builder frees the block "
                       "and returns 0x800000 | code = {:06X}",
                       call, swapSectors, swapWhy, failureCode);
            return 0;
        }
        trace_.csp("{}: swap area of {} sector(s) at task work area relative sector {} (task-work-area allocation); pb+24..26 takes "
                   "reference + 1",
                   call, swapSectors, swapArea);
    }

    m_.writeByte(block + StorageBlock::kOffFlags, flags);
    m_.writeByte(block + StorageBlock::kOffType, type);
    m_.writeHalf(block + StorageBlock::kOffSizePages, static_cast<uint16_t>(arg3));
    m_.writeHalf(block + StorageBlock::kOffEyecatcher, eyecatcher);
    m_.writeHalf(block + StorageBlock::kOffPagesMapped, static_cast<uint16_t>(arg4));
    m_.writeHalf(block + ControlBlock::kOffPagesMappedCopy, static_cast<uint16_t>(arg4));
    m_.writeHalf(block + ControlBlock::kOffMinusOne, 0xFFFF);

    if ((flags & ControlBlock::kFlagSwapArea) != 0) m_.writeAddr24(block + StorageBlock::kOffDiskAddress, swapArea + 1);

    m_.writeAddr24(block + ProgramBlock::kOffOwningTask, taskBlock);

    if (programBlock && entry != 0) {
        m_.writeAddr24(block + ProgramBlock::kOffSector, m_.readAddr24(entry));
        m_.writeByte(block + ProgramBlock::kOffAttribute, m_.readByte(entry + 4));
    }

    int head = queueHeadFor(block, call);
    if (head != 0) {
        queueOperation(head - 2, block, ControlBlock::kChainLast, ControlBlock::kQueueLifo);
        trace_.csp("{}: control block {:06X} queued LIFO on the head at {:04X} (storage-block builder -> queue enqueue)", call, block,
                   head);
    }

    trace_.csp("{}: {} at {:06X} - type {:02X}, flags {:02X}, +16 = {}, +18 = +42 = {}, +37..39 = task block {:06X}", call,
               programBlock ? "program block" : "storage block", block, type, flags, arg3, arg4, taskBlock);
    return block;
}

// =====================================================================
// SVC 12 Get Page, SVC 13 Maintain User Area Pages
// =====================================================================

// SVC 12: "expands the user's main storage size up to the region size",
// and returns "the last logical address plus 1" through a pointer the
// caller passes in its two inline parameters, resolved against the
// instruction fetch prefix.  The region grows only when the JCB's counter
// is clear and the program block carries both growable bits; the answer
// is a halfword whose high byte is (load page + pages) * 8.
bool As36ControlStorageProcessor::getPage(SvcRequest& req)
{
    int logical = (req.inline1 << 8) | req.inline2;
    uint8_t piar = m_.readByte(req.requestBlock + RequestBlock::kOffPiar);
    int answerAt;
    if (!m_.resolve(static_cast<uint16_t>(logical), piar, machine::MachineState::kAtrTaskGroup0, true, answerAt)) {
        trace_.csp("SVC 12: the answer address {:04X} under piar {:02X} does not resolve", logical, piar);
        return false;
    }

    int jcb = m_.readAddr24(req.taskBlock + JobControlBlock::kTaskBlockPointer);
    int pb = m_.readAddr24(req.requestBlock + RequestBlock::kOffProgramBlock);

    if (jcb == 0 || pb == 0) {
        // A dispatched task always has both on the machine; with a null JCB
        // the region fields would be read out of low storage.  Refusing
        // names the missing block instead of answering out of it.
        trace_.csp("SVC 12: task block {:04X} has JCB {:06X} and request block {:04X} has program block {:06X}; both are "
                   "needed and the region fields live in the JCB",
                   req.taskBlock, jcb, req.requestBlock, pb);
        return false;
    }

    int loadPage = ProgramBlock::loadPage(m_, pb);
    int pages;

    bool grow = (m_.readHalf(jcb + JobControlBlock::kOffGrowthCounter) & 0x7F) == 0 &&
                (m_.readByte(pb + ProgramBlock::kOffFlags) & kGrowableFlags) == kGrowableFlags;

    if (grow) {
        pages = ProgramBlock::pageCount(m_, pb) & 0xFF;
        int region = JobControlBlock::regionPages(m_, jcb);
        if (pages < region) {
            // The smaller of the region size and 32 - load page is the only
            // reading consistent with a 32-entry translation window.
            pages = std::min(region, 32 - loadPage);
            if (!ensureModuleStoragePages(pb, pages, "SVC 12")) {
                trace_.csp("SVC 12: cannot grow program block {:06X} backing to {} page(s); the old page count and ATRs "
                           "remain in force",
                           pb, pages);
                return false;
            }
            m_.writeHalf(pb + ProgramBlock::kOffPageCount, static_cast<uint16_t>(pages));
        }
        JobControlBlock::setCurrentPages(m_, jcb, pages);
    } else {
        pages = JobControlBlock::currentPages(m_, jcb);
    }

    // Both arms end with the same two stores, and the high byte wraps on
    // the real machine exactly as it does here.
    int end = ((pages & 0x1F) + (loadPage & 0x1F)) * 8;
    m_.writeByte(answerAt, static_cast<uint8_t>(end));
    m_.writeByte(answerAt + 1, 0);

    int count = ProgramBlock::pageCount(m_, pb);
    // The non-grow arm can still observe a page count enlarged by the
    // region-maintenance path before this call.  Enforce the backing
    // invariant on both arms, not only where this routine itself changes
    // PB+18.
    if (!ensureModuleStoragePages(pb, count, "SVC 12")) {
        trace_.csp("SVC 12: cannot provide backing for program block {:06X}'s {} published page(s); ATRs are unchanged",
                   pb, count);
        return false;
    }
    m_.writeHalf(pb + ProgramBlock::kOffPagesReady, static_cast<uint16_t>(count));
    m_.writeHalf(pb + ProgramBlock::kOffPagesThird, static_cast<uint16_t>(count));

    buildTranslationRegisters(req.taskBlock);

    trace_.csp("SVC 12: {} region at JCB {:04X}, load page {}, {} page(s) -> last logical address + 1 = {:04X} stored at "
               "{:06X} (inline {:02X} {:02X}, piar {:02X})",
               grow ? "grew the" : "did not grow the", jcb, loadPage, pages, (end & 0xFF) << 8, answerAt, req.inline1,
               req.inline2, piar);
    return true;
}

// SVC 13, six functions in inline parameter 1.  On the Advanced/36
// pinning, unpinning, creating and deleting a swappable region are no-ops;
// only "change the region" leaves a trace, the new size in pages at
// JCB+137.  The manual agrees: "functions requested by hex 00, 02, and 05
// cannot fail".  Every function returns WR6 = the current number of pages
// in the user area, guest 0x0845.
bool As36ControlStorageProcessor::maintainUserAreaPages(SvcRequest& req)
{
    constexpr uint8_t kChangeRegion = 0x04;
    constexpr uint8_t kHighestFunction = 0x05;

    // The low THREE bits of the PSR are cleared before the function code is
    // even fetched.
    uint8_t psr = static_cast<uint8_t>(m_.readByte(req.requestBlock + RequestBlock::kOffPsr) & 0xF8);

    if (req.inline1 > kHighestFunction) {
        m_.writeByte(req.requestBlock + RequestBlock::kOffPsr, static_cast<uint8_t>(psr | kPsrLow));
        trace_.csp("SVC 13: function {:02X} is above the highest defined (05) - Low", req.inline1);
        return true;
    }

    int block = RequestBlock::readXr1Field(m_, req.requestBlock);

    if (req.inline1 == kChangeRegion) {
        if (block == 0) {
            // With XR1 zero the new size would land in low storage; refuse
            // instead.
            trace_.csp("SVC 13: function 04 changes the region of the JCB in XR1, which is zero; the new size would land in "
                       "low storage");
            return false;
        }
        m_.writeByte(block + JobControlBlock::kOffRegionPages, static_cast<uint8_t>(RequestBlock::readWr(m_, req.requestBlock, 6)));
    }

    m_.writeByte(req.requestBlock + RequestBlock::kOffPsr, static_cast<uint8_t>(psr | kPsrEqual));
    uint16_t userPages = m_.readHalf(GuestLowStorage::kUserAreaPages);
    RequestBlock::writeWr(m_, req.requestBlock, 6, userPages);

    trace_.csp("SVC 13: function {:02X} ({}), XR1 = {:06X} - Equal, WR6 = {} user area page(s) from guest {:04X}",
               req.inline1, userAreaFunction(req.inline1), block, userPages, GuestLowStorage::kUserAreaPages);
    return true;
}

const char* As36ControlStorageProcessor::userAreaFunction(uint8_t f)
{
    switch (f) {
        case 0x00: return "report page count";
        case 0x01: return "pin";
        case 0x02: return "unpin";
        case 0x03: return "create region";
        case 0x04: return "change region";
        case 0x05: return "delete region";
        default: return "?";
    }
}

// =====================================================================
// the task work area allocator: SVC 33 TWAL, SVC 34 DTWAL, SVC 35 WRK
// =====================================================================

// Walk the headers, best-fit over each one's free element chain, and
// carve the request off the END of the element that wins.  Three things
// are the machine's and copied because they are observable: the walk
// stops at the first header whose base identifier is 254 or more; the
// smallest run that fits wins; and an exact fit dequeues the element while
// a partial one shrinks it in place.  First-wins among equal sizes is
// emulator policy.
int As36ControlStorageProcessor::allocateTaskWorkArea(int sectors, std::string& why)
{
    int relative = 0;
    return takeTaskWorkArea(sectors, relative, why) ? relative : 0;
}

// The same walk, with the answer apart from the success flag: relative 0
// (base 0, displacement 0) is a real address.
bool As36ControlStorageProcessor::takeTaskWorkArea(int sectors, int& relative, std::string& why)
{
    ensureTaskWorkArea();
    why.clear();
    relative = 0;
    int at = m_.readAddr24(GuestLowStorage::queueHeader(TaskWorkAreaQueue::kAnchorHeader));
    int bestLink = 0, bestSize = 0x10000;

    for (int steps = 0; at != 0 && steps < 256; steps++) {
        if (m_.readByte(at + TaskWorkAreaQueue::kOffBaseIdentifier) >= TaskWorkAreaQueue::kFirstReservedBase) break;
        if ((m_.readByte(at + TaskWorkAreaQueue::kOffFlags) & TaskWorkAreaQueue::kFlagCheckExtent) != 0) {
            why = fmt::format("QH {:04X} has +6 bit 0x80 set, which makes the element search call the heap's extent "
                              "check before it searches; that check is not decoded",
                              at);
            return false;
        }

        // The cursor starts at header + 5, so the chain head at +7..9 and
        // an element's +2..4 are the same field.
        int link = at + TaskWorkAreaElement::kHeaderAsElement;
        for (int hops = 0; hops < 4096; hops++) {
            int element = m_.readAddr24(link + TaskWorkAreaElement::kOffNext);
            if (element == 0) break;
            int size = m_.readHalf(element + TaskWorkAreaElement::kOffSectors);
            if (size >= sectors && size < bestSize) {
                bestSize = size;
                bestLink = link;
            }
            link = element;
        }
        if (bestLink != 0) break;   // the walk stops at the first header that answers
        at = m_.readAddr24(at + TaskWorkAreaQueue::kOffNext);
    }

    if (bestLink == 0) {
        if (why.empty())
            why = "no free element of that many sectors on any allocatable QH block. At IPL that is the machine's own "
                  "answer, not a gap: the IPL builds only base FE and base FF, both of which the assign's base bound "
                  "excludes, and the ordinary extents are created later by the heap's extension - which attaches an SSP "
                  "task through a task-creation call, gated on guest 0x08AB bit 0x40 and 0x08B1 bit 0x80, and so needs the "
                  "task dispatcher";
        return false;
    }

    int best = m_.readAddr24(bestLink + TaskWorkAreaElement::kOffNext);
    int remaining = bestSize - sectors;
    relative = (m_.readByte(best + TaskWorkAreaElement::kOffBaseIdentifier) << 16) |
               ((m_.readHalf(best + TaskWorkAreaElement::kOffDisplacement) + remaining) & 0xFFFF);

    if (remaining == 0)
        m_.writeAddr24(bestLink + TaskWorkAreaElement::kOffNext, m_.readAddr24(best + TaskWorkAreaElement::kOffNext));
    else
        m_.writeHalf(best + TaskWorkAreaElement::kOffSectors, static_cast<uint16_t>(remaining));

    return true;
}

// Give a run of sectors back to the header its base identifier names,
// coalescing with a neighbour that abuts on either side.  The machine keeps
// the chain sorted and reuses the element it dequeues; this appends and
// only merges neighbours, so the free set is identical and the chain order
// is not (allocator policy).  A zero count and a base with no header both
// return without touching the chain.  The sectors are zero-filled before
// they are returned: SSP relies on a newly allocated work space being
// blank.
bool As36ControlStorageProcessor::freeTaskWorkArea(int relative, int sectors, std::string& why)
{
    int key = (relative >> 16) & 0xFF;
    why.clear();

    if (sectors == 0) {
        why = "a zero sector count - the task-work-area free returns without touching the chain";
        return false;
    }
    if (taskWorkAreaHeader(key) == 0) {
        why = fmt::format("no QH block carries base identifier {:02X}; the task-work-area free returns without touching "
                          "the chain when the header lookup finds none",
                          key);
        return false;
    }

    if (!clearTaskWorkArea(relative, sectors, why)) return false;
    return returnTaskWorkArea(relative, sectors, why);
}

// The task-work-area free's chain update alone: the run goes back on its header's free
// chain, merged with a neighbour that abuts it.  The caller has cleared it.
bool As36ControlStorageProcessor::returnTaskWorkArea(int relative, int sectors, std::string& why)
{
    int key = (relative >> 16) & 0xFF;
    int displacement = relative & 0xFFFF;
    why.clear();
    int header = taskWorkAreaHeader(key);
    if (header == 0 || sectors <= 0) {
        why = fmt::format("no QH block carries base identifier {:02X}, or the count is zero", key);
        return false;
    }

    int link = header + TaskWorkAreaElement::kHeaderAsElement;
    int before = 0, after = 0;
    for (int hops = 0; hops < 4096; hops++) {
        int element = m_.readAddr24(link + TaskWorkAreaElement::kOffNext);
        if (element == 0) break;
        int at = m_.readHalf(element + TaskWorkAreaElement::kOffDisplacement);
        int len = m_.readHalf(element + TaskWorkAreaElement::kOffSectors);
        if (at + len == displacement) before = element;
        if (displacement + sectors == at) after = element;
        link = element;
    }

    if (before != 0) {
        int grown = m_.readHalf(before + TaskWorkAreaElement::kOffSectors) + sectors;
        if (after != 0) {
            grown += m_.readHalf(after + TaskWorkAreaElement::kOffSectors);
            unchainTaskWorkAreaElement(header, after);
        }
        m_.writeHalf(before + TaskWorkAreaElement::kOffSectors, static_cast<uint16_t>(grown));
        return true;
    }
    if (after != 0) {
        m_.writeHalf(after + TaskWorkAreaElement::kOffDisplacement, static_cast<uint16_t>(displacement));
        m_.writeHalf(after + TaskWorkAreaElement::kOffSectors,
                     static_cast<uint16_t>(m_.readHalf(after + TaskWorkAreaElement::kOffSectors) + sectors));
        return true;
    }

    int block = heap_.allocate(TaskWorkAreaElement::kBytes);
    if (block == 0) {
        why = "the heap has no room for a free element (16 bytes)";
        return false;
    }
    for (int i = 0; i < TaskWorkAreaElement::kBytes; i++) m_.writeByte(block + i, 0);
    m_.writeByte(block + TaskWorkAreaElement::kOffBaseIdentifier, static_cast<uint8_t>(key));
    m_.writeHalf(block + TaskWorkAreaElement::kOffDisplacement, static_cast<uint16_t>(displacement));
    m_.writeHalf(block + TaskWorkAreaElement::kOffSectors, static_cast<uint16_t>(sectors));
    m_.writeAddr24(block + TaskWorkAreaElement::kOffNext, m_.readAddr24(header + TaskWorkAreaQueue::kOffFreeChain));
    m_.writeAddr24(header + TaskWorkAreaQueue::kOffFreeChain, block);
    return true;
}

void As36ControlStorageProcessor::unchainTaskWorkAreaElement(int header, int element)
{
    int link = header + TaskWorkAreaElement::kHeaderAsElement;
    for (int hops = 0; hops < 4096; hops++) {
        int at = m_.readAddr24(link + TaskWorkAreaElement::kOffNext);
        if (at == 0) return;
        if (at == element) {
            m_.writeAddr24(link + TaskWorkAreaElement::kOffNext, m_.readAddr24(element + TaskWorkAreaElement::kOffNext));
            heap_.free(element, TaskWorkAreaElement::kBytes);
            return;
        }
        link = at;
    }
}

// True once SSP has put free space on an allocatable header of the task work
// area heap: a header the walk reaches before the first base of 254 or more
// whose free chain is not empty.  Read-only, and it does not build the IPL's
// own headers when the anchor is still empty.
bool As36ControlStorageProcessor::taskWorkAreaHeapHasSpace()
{
    int at = m_.readAddr24(GuestLowStorage::queueHeader(TaskWorkAreaQueue::kAnchorHeader));
    for (int steps = 0; at != 0 && steps < 256; steps++) {
        if (m_.readByte(at + TaskWorkAreaQueue::kOffBaseIdentifier) >= TaskWorkAreaQueue::kFirstReservedBase) return false;
        if (m_.readAddr24(at + TaskWorkAreaQueue::kOffFreeChain) != 0) return true;
        at = m_.readAddr24(at + TaskWorkAreaQueue::kOffNext);
    }
    return false;
}

// A swap area: the storage-block builder's task-work-area allocation.  That
// allocation is a tail call into the task-work-area heap's assign,
// so a swap area comes from the same heap as an SVC 33 allocation, and the
// two can never be handed the same sector.  SSP keeps records of its own in
// that extent - on SSP 5.1 the system's copy of the communications line
// configuration sits at base 0 displacement 07D8, the record STATUS COMM
// reads with SVC 51 - so a swap area placed over them, then cleared by
// the task-work-area clear action when it is freed, wipes them.
//
// Before SSP has put any free space on the heap - early in the IPL - the
// machine takes the assign's IPL arm (the FE extent) or
// the heap's extension, neither of which is modelled; the swap area then comes from
// the emulator's own extent (twa_), at base 0 displacements SSP leaves out
// of its free list.  The relative address, or -1.
int As36ControlStorageProcessor::allocateSwapArea(int sectors, std::string& why)
{
    why.clear();
    if (!taskWorkAreaHeapHasSpace()) {
        int at = twa_.allocate(sectors);
        if (at < 0)
            why = fmt::format("the stand-in extent has no {} free sector(s)", sectors);
        else
            trace_.csp("task-work-area allocation: the heap has no free space yet; {} sector(s) from the stand-in extent at "
                       "relative {:06X}",
                       sectors, at);
        return at;
    }
    int relative = 0;
    if (!takeTaskWorkArea(sectors, relative, why)) return -1;
    return relative;
}

// The task-work-area release's give-back, after the area has been cleared: to the stand-in
// extent when that is where the area came from, otherwise to the heap.
void As36ControlStorageProcessor::freeSwapArea(int relative, int sectors, const std::string& call)
{
    if (twa_.allocated(relative, sectors)) {
        twa_.free(relative, sectors);
        return;
    }
    std::string why;
    if (!returnTaskWorkArea(relative, sectors, why))
        trace_.csp("{}: the swap area of {} sector(s) at relative {:06X} was not put back on the task work area heap: {}",
                   call, sectors, relative, why);
}

// SVC 33, TWAL: "allocates a task work area.  The value returned in XR2 is
// a relative disk address and not an actual disk address" (SA21-9436
// 3-128).  The sector count is WR6; the answer is split across the two
// halves of XR2 (the base identifier is XR2's PACT prefix); a failure is
// High, the manual's own "not available".  Q bit 7's wait is decoded and
// deliberately not taken: the only poster of its mask is the SSP task the
// task work area extender attaches, which this machine does not model, so
// the wait could never end.
bool As36ControlStorageProcessor::taskWorkAreaAllocate(SvcRequest& req)
{
    constexpr uint8_t kWaitForWorkArea = 0x01;   // Q bit 7

    int rb = req.requestBlock;
    int sectors = RequestBlock::readWr(m_, rb, 6);

    if (sectors == 0) {
        trace_.csp("SVC 33: WR6 is zero, and TWAL takes the SVC error return with code 109 before it reaches the heap");
        return supervisorCallError(req, 109, "SVC 33");
    }

    std::string why;
    int relative = allocateTaskWorkArea(sectors, why);
    if (relative == 0) {
        constexpr int kTaskWorkAreaFailureMask = 0x4000;

        setCondition(req, kPsrHigh);
        if ((req.q & kWaitForWorkArea) != 0)
            trace_.csp("SVC 33: {} sector(s) NOT allocated. Q bit 7 set takes TWAL's unconditional wait arm - the "
                       "event wait with general-wait mask {:04X} - but the only poster is the heap extension's SSP task (behind the "
                       "emulator layer's heap-extend word), which this emulator does not model, so the wait can never end. "
                       "Answering High, the manual's own \"not available\" (SA21-9436 3-128) and the closer approximation of the "
                       "real machine, which posts the wait and goes on. {}",
                       sectors, kTaskWorkAreaFailureMask, why);
        else
            trace_.csp("SVC 33: {} sector(s) NOT allocated - High. Q bit 7 clear and the heap-extend word is zero, so TWAL's "
                       "second arm returns the condition rather than waiting. {}",
                       sectors, why);
        return true;
    }

    RequestBlock::writeXr2(m_, rb, relative);
    setCondition(req, kPsrEqual);
    trace_.csp("SVC 33: allocated {} sector(s) -> XR2 = {:06X}, base identifier {:02X} displacement {:04X} (1-based sector {})",
               sectors, relative, (relative >> 16) & 0xFF, relative & 0xFFFF, taskWorkAreaSectorOf(relative));
    return true;
}

// SVC 34, DTWAL: "frees the task work area specified by the calling task"
// (SA21-9436 3-129).  XR2's prefix is the base identifier, XR2 the
// displacement, WR6 the sector count.  The call has no output and never
// touches the PSR; the free is asynchronous on the real machine and inline
// here.
bool As36ControlStorageProcessor::taskWorkAreaFree(SvcRequest& req)
{
    int rb = req.requestBlock;
    int relative = RequestBlock::readXr2Field(m_, rb);
    int sectors = RequestBlock::readWr(m_, rb, 6);

    std::string why;
    if (!freeTaskWorkArea(relative, sectors, why)) {
        trace_.csp("SVC 34: {} sector(s) at relative {:06X} NOT freed - {}", sectors, relative, why);
        return true;   // the machine reports nothing either way
    }

    // System event counter 27 is stepped, when the measurement block is
    // present and carries its eyecatcher.
    incrementEventCounter(req.taskBlock, 27);
    trace_.csp("SVC 34: freed {} sector(s) at relative {:06X} - base identifier {:02X} displacement {:04X}; system event "
               "counter 27 incremented",
               sectors, relative, (relative >> 16) & 0xFF, relative & 0xFFFF);
    return true;
}

// SVC 35, WRK: "provides work space maintenance.  A work space can be
// created or freed for the system or for a task" (SA21-9436 3-130).  "For
// creation the WRK SVC assigns and builds a storage block to describe the
// work space and allocates a swap area on disk from the task work area ...
// For deletion the SVC frees the swap area, storage block, and any main
// storage associated with the area."  XR1 names the list, resolved the way
// MAP resolves XR2.
bool As36ControlStorageProcessor::workSpaceMaintenance(SvcRequest& req)
{
    int rb = req.requestBlock;
    int xr1 = RequestBlock::readXr1Field(m_, rb);
    uint8_t list[WrkParameterList::kBytes] = {};
    if (!m_.readGuest24Range(xr1, list, sizeof list)) {
        return refuse("SVC 35: the {}-byte parameter list at {:06X} is not fully mapped (SVC 35 resolves XR1 "
                      "the same way MAP resolves XR2)",
                      sizeof list, xr1);
    }

    const auto addr24 = [&](int at) { return (list[at] << 16) | (list[at + 1] << 8) | list[at + 2]; };
    uint8_t command = list[WrkParameterList::kOffCommand];
    uint8_t type = list[WrkParameterList::kOffType];
    int size = addr24(WrkParameterList::kOffSizeBytes);
    uint8_t flags = list[WrkParameterList::kOffFlags];
    int taskId = (list[WrkParameterList::kOffTaskId] << 8) | list[WrkParameterList::kOffTaskId + 1];
    bool task = type >= WrkParameterList::kTaskWorkSpaceFloor;

    // The optional candidate at +9..11, masked to 23 bits as the machine
    // does: raw 800000 is translated zero.
    const int anchor = addr24(WrkParameterList::kOffAnchor);
    const int candidate = anchor & 0x7FFFFF;

    trace_.csp("SVC 35: parameter list at {:06X}: command {} ({}), type {:02X} ({} work space), size {} byte(s) = {} page(s), "
               "flags {:02X}, task id {:04X}, candidate {:06X}",
               xr1, command,
               command == WrkParameterList::kConditionalCreate     ? "conditional create"
               : command == WrkParameterList::kUnconditionalCreate ? "unconditional create"
               : command == WrkParameterList::kDelete              ? "delete"
                                                                   : "INVALID",
               type, task ? "task" : "system", size,
               (size + machine::MachineState::kPageBytes - 1) >> machine::MachineState::kPageShift, flags, taskId, anchor);

    if (command != WrkParameterList::kConditionalCreate && command != WrkParameterList::kUnconditionalCreate &&
        command != WrkParameterList::kDelete) {
        trace_.csp("SVC 35: command {} is not 1, 2 or 3 - the SVC error return with code 998; list={:06X}, "
                   "type={:02X}, size={:06X}, flags={:02X}, task-id={:04X}",
                   command, xr1, type, size, flags, taskId);
        return supervisorCallError(req, 998, "SVC 35");
    }

    if (command == WrkParameterList::kDelete) {
        // Find, then the same teardown DTASK uses.  A referenced work space
        // is retained: its pin is cleared, it is dequeued and its owner
        // cleared; the final map-reference release deletes it.
        std::string delWhy;
        int victim = findWorkSpace(req.taskBlock, type, taskId, delWhy, candidate);
        if (victim == 0) {
            setCondition(req, kPsrLow);
            trace_.csp("SVC 35: delete found no {} work space of type {:02X} - Low ({})", task ? "task" : "system", type,
                       delWhy);
            return true;
        }
        uint8_t references = m_.readByte(victim + ControlBlock::kOffUseCount);
        if (references == 0) {
            deleteControlBlock(victim, "SVC 35");
        } else {
            uint8_t victimFlags = m_.readByte(victim + StorageBlock::kOffFlags);
            m_.writeByte(victim + StorageBlock::kOffFlags, static_cast<uint8_t>(victimFlags & ~ControlBlock::kFlagPinned));
            dequeueControlBlock(victim, "SVC 35 delete");
            m_.writeAddr24(victim + ProgramBlock::kOffOwningTask, 0);
            trace_.csp("SVC 35: delete detached referenced workspace {:06X} (+27={}), cleared pin 02 and owner +37..39; its "
                       "last map release will delete it",
                       victim, references);
        }
        setCondition(req, kPsrEqual);
        trace_.csp("SVC 35: deleted the {} work space of type {:02X} at {:04X} - Equal", task ? "task" : "system", type,
                   victim);
        return true;
    }

    if (command == WrkParameterList::kConditionalCreate) {
        if (anchor != candidate && candidate == 0)
            trace_.csp("SVC 35: raw anchor {:06X} is translated zero; SVC 35 masks bit 800000 and uses the "
                       "ordinary queue search by type",
                       anchor);
        std::string findWhy;
        int existing = findWorkSpace(req.taskBlock, type, taskId, findWhy, candidate);
        if (existing != 0) {
            // A found conditional create returns the EXISTING block in XR1
            // as well as High.
            RequestBlock::writeXr1(m_, rb, existing);
            setCondition(req, kPsrHigh);
            trace_.csp("SVC 35: a {} work space of type {:02X} already exists at {:04X} - returned in XR1 with High, nothing "
                       "built (the common store of both create arms)",
                       task ? "task" : "system", type, existing);
            return true;
        }
        // Not found falls through to the create below.
    }

    // The page count is (size + 2047) >> 11, and the one builder is the
    // control-block factory, task work area allocation included.
    int pages = (size + machine::MachineState::kPageBytes - 1) >> machine::MachineState::kPageShift;
    if (pages == 0) {
        trace_.csp("SVC 35: a size of {} byte(s) rounds to zero pages, so there is nothing to build", size);
        setCondition(req, kPsrLow);
        return true;
    }

    // Flags 0x40 owns task-work-area backing and 0x02 pins the work space
    // while it remains on its chain; a system work space also gets 0x08.
    // Input bit 0x02 selects the unpinned form; input bit 0x01 makes the
    // whole newly created work space initially mapped.
    uint8_t storageFlags = ControlBlock::kFlagSwapArea;
    if ((flags & ControlBlock::kFlagPinned) == 0) storageFlags |= ControlBlock::kFlagPinned;
    if (!task) storageFlags |= 0x08;

    int failureCode;
    int initiallyMappedPages = (flags & 0x01) != 0 ? pages : 0;
    int sb = buildControlBlock(type, storageFlags, pages, initiallyMappedPages, req.taskBlock, 0, "SVC 35", failureCode);
    if (sb == 0) {
        setCondition(req, kPsrLow);
        trace_.csp("SVC 35: TWA allocate failure ({:06X}) - Low, the manual's own answer (3-131)", failureCode);
        return true;
    }

    // The finished block is queued LIFO on the head the type selects, the
    // same two heads a later conditional create searches.
    int anchorTask = task ? findTaskById(taskId, req.taskBlock) : 0;
    if (task && anchorTask == 0) {
        // No task with this id: queueing on the null anchor would write low
        // storage, so the block is built and returned but queued NOWHERE.
        trace_.csp("SVC 35: task id {:04X} names no task block on queue header 39 - the work space is built but queued "
                   "nowhere (the task-id lookup answers 0; the machine's own null-anchor behaviour is unestablished)",
                   taskId);
    } else {
        int anchorFirst = task ? anchorTask + ControlBlock::kTaskWorkSpaceChain - 2
                               : GuestLowStorage::kQueueHeaderTable + 4 * ControlBlock::kSystemWorkSpaceQueue + 1;
        queueOperation(anchorFirst, sb, 11, ControlBlock::kQueueLifo);
    }

    RequestBlock::writeXr1(m_, rb, sb);
    setCondition(req, kPsrEqual);
    trace_.csp("SVC 35: created a {}-page {} work space of type {:02X} - storage block {:04X} in XR1; Equal", pages,
               task ? "task" : "system", type, sb);

    // The reference's experimental JCB+0x35 map-gate stand-in (its
    // flag, off by default) is not ported.
    return true;
}

// =====================================================================
// SVC 36 SMFC
// =====================================================================

// SVC 36, SMFC (SA21-9436 3-132): the BSC communications interrupt handler
// tells the system measurement facility that an error occurred on the
// line.  A notification with no output; when the device has no measurement
// record the machine's own handler returns having done nothing, and
// nothing on this machine starts the facility for a line.
bool As36ControlStorageProcessor::smfc(SvcRequest& req)
{
    int rb = req.requestBlock;

    if ((req.q & ~kSmfcReceiveError) != 0) {
        trace_.csp("SVC 36: Q-byte {:02X} has bits the manual reserves; only bit 2 (0x20) is defined (3-132)", req.q);
    }

    int iob = RequestBlock::readXr1Field(m_, rb);
    bool receive = (req.q & kSmfcReceiveError) != 0;

    trace_.csp("SVC 36 SMFC: {} error reported on the communications line, IOB XR1 = {:06X}. The measurement facility's "
               "communications SVC returns when the device has no SMF record, and nothing has started the system measurement facility on this "
               "machine, so there is nothing to collect into",
               receive ? "RECEIVE" : "TRANSMIT", iob);
    return true;
}

// =====================================================================
// SVC 26 Prepare Print Buffer
// =====================================================================

// One routine taking a (skip, space) pair.  The skip is a LINE NUMBER to
// reach: a form feed is emitted when the requested line is below the
// current one, and a skip past the end of the form is ignored outright.
// The space is a COUNT added to that base, itself ignored when it exceeds
// the forms length, and produces a form feed and a wrap when the sum runs
// off the page.
void As36ControlStorageProcessor::PrintWork::skipSpace(int skip, int space)
{
    lastCode = kScsCarriageReturn;   // primed with the carriage return
    int baseLine = line;

    if (skip != 0 && skip <= forms) {
        if (skip < baseLine) {
            lastCode = kScsFormFeed;
            formFeeds++;
            emit(kScsFormFeed);
        }
        baseLine = skip;
    }

    int newLine = baseLine;
    if (space <= forms) {
        int sum = (baseLine + space) & 0xFF;
        if (sum > forms) {
            lastCode = kScsFormFeed;
            formFeeds++;
            emit(kScsFormFeed);
            sum = (sum - forms) & 0xFF;
        }
        newLine = sum;
    }
    line = newLine;
}

// SVC 26, Prepare Print Buffer: ONE supervisor call, which SA21-9436 prints
// twice (3-113 not ideographic, 3-115 ideographic); the ideographic
// behaviour is selected by the SSP Ideographic feature indicator, guest
// 0x808 bit 0x80.  XR1 is the print IOB, reached as a real address; the
// Q-byte must be zero.
bool As36ControlStorageProcessor::preparePrintBuffer(SvcRequest& req)
{
    if (req.q != 0)
        trace_.csp("SVC 26: Q-byte {:02X} - the manual says it is not used and must be zero (3-113, 3-115)", req.q);

    int iob = RequestBlock::readXr1Field(m_, req.requestBlock);
    if (iob <= 0 || iob + kIobpFormFeedsAfter >= m_.backingBytes()) {
        trace_.csp("SVC 26: XR1 = {:06X} is not a usable print IOB address", iob);
        return false;
    }

    int buffer = m_.readAddr24(iob + kIobpBuffer);
    int length = m_.readHalf(iob + kIobpLength);
    uint8_t control = m_.readByte(iob + kIobpControl);
    uint8_t flags = m_.readByte(iob + kIobpFlags);
    int formsLength = m_.readByte(iob + kIobpFormsLength);
    int currentLine = m_.readByte(iob + kIobpCurrentLine);

    if (buffer <= 0 || buffer + kPrintBufferDataOffset + length > m_.backingBytes()) {
        trace_.csp("SVC 26: the print buffer at {:06X} plus {} bytes of data is not inside main storage", buffer, length);
        return false;
    }

    // The scan's own output bits are reset, and so is the before-count.
    m_.writeByte(iob + kIobpControl, static_cast<uint8_t>(control & ~kIobpCtlScanOutputs));
    control = static_cast<uint8_t>(control & ~kIobpCtlScanOutputs);
    m_.writeByte(iob + kIobpFormFeedsBefore, 0);

    bool ideographic = (m_.readByte(kScaDsspf) & kScaMkkkf) != 0;
    bool spooled = (flags & kIobpFlagSpooled) != 0;
    if ((control & kIobpCtl2ByteMode) != 0) {
        // The begin-scan indicator is set from the mode bit when the IOB
        // arrives already in 2-byte mode, whether or not the feature is
        // installed.
        control |= kIobpCtl2ByteBeginScan;
        m_.writeByte(iob + kIobpControl, control);
    }

    PrintWork work(m_, buffer, formsLength, currentLine);

    // ---- the skip and space BEFORE printing ---------------------------
    work.formFeeds = 0;
    work.skipSpace(m_.readByte(iob + kIobpSkipBefore), m_.readByte(iob + kIobpSpaceBefore));

    // If no form feed was emitted the last code is the carriage return it
    // was primed with, written out before the line is positioned; if one
    // was, the line is positioned only when it is not already line 1.
    if (work.lastCode != kScsFormFeed) {
        work.emit(work.lastCode);
        work.insertSkip();
    } else if (work.line != 1) {
        work.insertSkip();
    }

    m_.writeByte(iob + kIobpCurrentLine, static_cast<uint8_t>(work.line));
    m_.writeByte(iob + kIobpFormFeedsBefore, static_cast<uint8_t>(work.formFeeds));

    // ---- the data ------------------------------------------------------
    if ((control & kIobpCtlPrint) != 0) {
        if (!scanData(iob, work, length, ideographic, spooled, control)) return false;

        // ---- the skip and space AFTER printing -------------------------
        work.read = work.write;
        work.line = m_.readByte(iob + kIobpCurrentLine);
        work.formFeeds = 0;
        uint8_t skipAfter = m_.readByte(iob + kIobpSkipAfter);
        uint8_t spaceAfter = m_.readByte(iob + kIobpSpaceAfter);
        work.skipSpace(skipAfter, spaceAfter);
        if (work.lastCode != kScsFormFeed) {
            if (spaceAfter != 0 || skipAfter != 0) work.insertSkip();
            work.emitCarriageReturn();
        } else if (work.line != 1) {
            work.insertSkip();
        }
    } else if (work.lastCode != kScsFormFeed) {
        // No data, and no form feed, so the buffer still needs its
        // carriage return.
        work.emitCarriageReturn();
    }

    // ---- the update ------------------------------------------------------
    m_.writeByte(iob + kIobpCurrentLine, static_cast<uint8_t>(work.line));
    m_.writeByte(iob + kIobpFormFeedsAfter, static_cast<uint8_t>(work.formFeeds));
    int produced = work.write - buffer;
    m_.writeHalf(iob + kIobpLength, static_cast<uint16_t>(produced));

    if ((flags & kIobpFlagSpooled) == 0) {
        // 3-113: "If the data is to be routed directly to the printer
        // instead of being spooled, this instruction updates the forms
        // length and current line fields of the associated printer unit
        // block".  The unit block is guest storage.
        int pub = m_.readAddr24(iob + kIobpUnitBlock);
        if (pub > 0 && pub + kPubCurrentLine < m_.backingBytes()) {
            m_.writeByte(pub + kPubFormsLength, static_cast<uint8_t>(work.forms));
            m_.writeByte(pub + kPubCurrentLine, static_cast<uint8_t>(work.line));
            trace_.csp("SVC 26: direct to printer - unit block {:04X} forms length {}, current line {}", pub, work.forms,
                       work.line);
        } else {
            trace_.csp("SVC 26: the output is not spooled but IOB {:04X} names no printer unit block at +21", iob);
        }
    }

    trace_.csp("SVC 26: IOB {:04X} buffer {:06X} - {} byte(s) in, {} out; line {} of {}; {} form feed(s) after{}", iob, buffer,
               length, produced, work.line, work.forms, work.formFeeds,
               (control & kIobpCtlPrint) != 0 ? "" : "; no print operation requested");
    return true;
}

// The scan loop.  In single-byte mode it is 3-113's paragraph as code:
// compress runs of more than three blanks into a relative horizontal
// position code, replace anything below hex 40 with hex FF, and discard
// the blanks at the end of the record.  With the Ideographic feature
// installed, an SO switches into the 2-byte arm, which reads the data as
// ward/point PAIRS until an SI switches back; the point byte of a pair is
// copied verbatim, whereas a ward byte below hex 40 becomes hex FF.  The
// direct (not spooled) ideographic path stays refused.
bool As36ControlStorageProcessor::scanData(int iob, PrintWork& work, int length, bool ideographic, bool spooled,
                                           uint8_t& control)
{
    work.read = work.buffer + kPrintBufferDataOffset;
    work.blankRun = 0;

    bool twoByteMode = ideographic && (control & kIobpCtl2ByteMode) != 0;
    // After a ward byte is emitted while 2-byte mode is on, the loop reads
    // the POINT byte next.
    bool expectPoint = false;

    if (twoByteMode && !refuseDirectIdeographic(iob, spooled)) return false;

    for (int i = 0; i < length; i++) {
        uint8_t ch = m_.readByte(work.read++);

        if (expectPoint) {
            // The point byte is copied as-is.  A blank point byte is counted
            // only when a run is already open.
            if (ch == kScsBlank) {
                if (work.blankRun != 0) work.blankRun++;
                work.emit(ch);
            } else {
                work.blankRun = 0;
                work.emit(ch);
            }
            expectPoint = false;
            continue;
        }

        if (twoByteMode) {
            if (ch == kScsShiftIn) {
                // SI leaves 2-byte mode: flush, emit the SI, clear the mode
                // bit.  No point byte follows an SI.
                work.flushBlankRun();
                work.emit(ch);
                twoByteMode = false;
                control = static_cast<uint8_t>(control & ~kIobpCtl2ByteMode);
                m_.writeByte(iob + kIobpControl, control);
                continue;
            }
            if (ch > kScsBlank) work.flushBlankRun();
            if (ch == kScsBlank) work.blankRun++;
            if (ch < kScsBlank) {
                // SO while already in mode, or any other byte below hex 40,
                // is 3-115's "processed as a character less than hex 40".
                work.flushBlankRun();
                ch = kScsGraphicError;
            }
            work.emit(ch);
            expectPoint = true;
            continue;
        }

        // ---- single-byte mode -----------------------------------------
        if (ideographic && ch == kScsShiftOut) {
            // SO enters 2-byte mode: flush, emit the SO, set the mode bit.
            // The byte after an SO is a ward, not a point.
            if (!refuseDirectIdeographic(iob, spooled)) return false;
            work.flushBlankRun();
            work.emit(ch);
            twoByteMode = true;
            control = static_cast<uint8_t>(control | kIobpCtl2ByteMode);
            m_.writeByte(iob + kIobpControl, control);
            continue;
        }
        if (ch > kScsBlank) {
            work.flushBlankRun();
            work.emit(ch);
            continue;
        }
        if (ch == kScsBlank) {
            work.blankRun++;
            work.emit(ch);
            continue;
        }

        // The run is flushed and hex FF takes the character's place.  An SI
        // outside 2-byte mode lands here too.
        work.flushBlankRun();
        work.emit(kScsGraphicError);
    }

    // The trailing blank run is simply rewound over.
    work.write -= work.blankRun;
    work.blankRun = 0;
    return true;
}

// The direct (not spooled) ideographic path is refused: the machine would
// rewrite ward/point bytes to hex 40 from the control byte's printer
// ideographic-capability bit, whose semantics are not placed.  True when it
// is safe to proceed.
bool As36ControlStorageProcessor::refuseDirectIdeographic(int iob, bool spooled)
{
    if (spooled) return true;
    trace_.csp("SVC 26: IOB {:04X} carries ideographic 2-byte data with the output direct (not spooled). The printer checkpoint "
               "would replace bytes with hex 40 from $IOBPCTL bit 01, the printer ideographic capability, whose semantics "
               "this corpus does not place",
               iob);
    return false;
}

// =====================================================================
// the control storage transient bodies
// =====================================================================

// Run a control storage transient.  False when the identifier has no body
// here, which is the area's cue to trace it as unimplemented rather than
// to pretend it ran.  Control returns to the caller only after the
// transient has executed completely (SA21-9436 3-142), so a transient that
// does nothing is not a harmless stub.
bool As36ControlStorageProcessor::runTransient(uint8_t transientId, uint8_t inline2, uint8_t inline3, int xr1, int xr2,
                                               int taskBlock, int requestBlock)
{
    if (transientId == 0x18 && microcodeIdentity()) return transientControlStorageModule(transientId);
    if (TransientArea::isReleaseOnly(transientId)) {
        // The table entry releases the action control element and returns;
        // it reads neither its inline parameters nor XR1/XR2.
        trace_.csp("transient {:02X}: completes with no action (the table entry only releases the ACE)", transientId);
        return true;
    }
    switch (transientId) {
        case 0x03: return transientLoadControl(xr2);
        case 0x05: return transientIplControl(requestBlock);
        case 0x09: return transientStorageCleanup(xr1, xr2, requestBlock);
        case 0x0A: return transientTimer(inline2, xr2, taskBlock, requestBlock);
        case 0x0E: return transientTraceStatus(xr2);
        case 0x3F: return transientDeviceInquiry(inline2, inline3, requestBlock);
        case 0x37: return transientTimeOfDay(xr1);
        case 0x3E: return transientTransferM36(inline2, inline3, xr1, requestBlock);
        default: return false;
    }
}

// A transient that, on a System/36 system unit, runs the control storage
// module its direct area 2 word names.  The word holds the module's sector:
// as the generation puts it (and the IPL sets it again), twelve bits of
// sector under a length nibble; as SSP's #MSTWA puts it before SVC 50 18,
// the whole sector the loader gave for module 8084 (`$IPLOG`, "Initialize Logging
// Tables"), restored afterwards.  The module initialises control storage
// this processor does not keep, so the transient completes as the
// Advanced/36's release-only entry does; the trace names the module.
bool As36ControlStorageProcessor::transientControlStorageModule(uint8_t id)
{
    const int word = MicrocodeDirectory::kTransientWordBase + id;
    const int value = (directArea_.readHigh(word) << 16) | directArea_.read(word);
    std::optional<std::vector<MicrocodeEntry>> directory = readMicrocodeDirectory("transient");
    const MicrocodeEntry* e = nullptr;
    if (directory) {
        // SSP 5.1 puts the word with three bytes and 80 in the high byte;
        // the sector is the low sixteen bits.
        for (int sector : {value, value & 0xFFFF, value & 0x0FFF}) {
            e = MicrocodeDirectory::startingAt(*directory, sector);
            if (e != nullptr) break;
        }
    }
    if (e == nullptr) {
        trace_.csp("transient {:02X}: direct area word {} = {:06X} names no module {}; completes with no action", id, word,
                   value, directory ? "of the load-module directory" : "(there is no load-module directory)");
        return true;
    }
    trace_.csp("transient {:02X}: direct area word {} = {:06X} -> control storage module {:04X} ({}) at sector {}, {} "
               "sector(s); it works on control storage this processor does not keep, so it completes with no action",
               id, word, value, e->id, MicrocodeDirectory::describe(e->id), e->sector, e->length);
    return true;
}

// Transient 3E, the hosted-M36 TFRM36 parameter-list service: function 01
// retrieves, 02 ends, selected from rb+17.  WR4's low byte identifies the
// work station and WR5 receives the status: 00FE no station/display, 00FF
// a display with no transfer plist, 0003 a plist present.  A configured
// display whose transfer has been bound answers 03 for both AUTOSIGNON
// settings and supplies the complete 80-byte guest copy of the list; a
// configured display that has not crossed that bind gets the exact no-list
// answer.
bool As36ControlStorageProcessor::transientTransferM36(uint8_t function, uint8_t subFunction, int xr1, int requestBlock)
{
    if (requestBlock == 0) return refuse("transient 3E: no request block to answer through");
    if (function != 0x01 && function != 0x02)
        return refuse("transient 3E: function {:02X} is neither 01 (retrieve) nor 02 (end); the native transient "
                      "dispatcher takes the I/O error stop, code 79, which is not modelled",
                      function);

    int unit = RequestBlock::readWr(m_, requestBlock, 4) & 0xFF;
    int tub = resolveConfiguredTubByUnit(unit);
    bool autoSignOn = false;
    bool displayPresent = tub != 0;
    bool plistPresent = false;
    if (displayPresent) {
        auto bound = transferredWorkStations_.find(tub);
        if (bound != transferredWorkStations_.end()) {
            plistPresent = true;
            autoSignOn = bound->second;
        }
    }
    uint16_t status = !displayPresent ? static_cast<uint16_t>(0x00FE)
                      : !plistPresent ? static_cast<uint16_t>(0x00FF)
                                      : static_cast<uint16_t>(0x0003);
    RequestBlock::writeWr(m_, requestBlock, 5, status);
    if (!plistPresent) {
        trace_.csp("transient 3E: {} station {:02X}, TU {:06X}, saved XR1 {:06X}, subfunction {:02X} -> WR5={:04X}; {}",
                   function == 0x01 ? "retrieve transfer" : "end transfer", unit, tub, xr1, subFunction, status,
                   displayPresent ? "display has no transfer plist" : "no station/display");
        return true;
    }

    if (function == 0x01 && subFunction == 0x02) {
        int destination;
        if (!resolveThreeByteAddress(xr1, destination)) return false;
        std::vector<uint8_t> payload = buildTfrm36GuestPayload(unit, autoSignOn);
        m_.write(destination, payload.data(), static_cast<int>(payload.size()));
        trace_.csp("transient 3E: retrieve transfer station {:02X}, TU {:06X}, subfunction 02 copied the verified 80-byte plist+60 "
                   "payload to saved XR1 {:06X}; WR5=0003, AUTOSIGNON(*{})",
                   unit, tub, xr1, autoSignOn ? "YES" : "NO");
        return true;
    }

    trace_.csp("transient 3E: {} station {:02X}, TU {:06X}, saved XR1 {:06X}, subfunction {:02X} -> WR5=0003; transfer plist "
               "present",
               function == 0x01 ? "retrieve transfer" : "end transfer", unit, tub, xr1, subFunction);
    return true;
}

// The 80-byte guest copy of the transfer plist for the display at `unit`,
// with the user name its session announced (none for a printer or an
// absent station).
std::vector<uint8_t> As36ControlStorageProcessor::buildTfrm36GuestPayload(int unit, bool autoSignOn)
{
    devices::WorkStationSlot* slot = devices_.workStations().find(unit);
    std::string user = slot == nullptr || slot->isPrinter ? std::string() : slot->backend()->userName();
    return tfrm36GuestPayload(user, autoSignOn);
}

std::vector<uint8_t> As36ControlStorageProcessor::tfrm36GuestPayload(const std::string& user, bool autoSignOn)
{
    std::vector<uint8_t> payload(80, 0);
    payload[0] = autoSignOn ? 1 : 0;
    payload[1] = 1;
    for (int i = 8; i < 50; i++) payload[static_cast<std::size_t>(i)] = 0x40;

    std::string trimmed;
    for (char c : user)
        if (!std::isspace(static_cast<unsigned char>(c))) trimmed += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (!trimmed.empty()) {
        std::vector<uint8_t> encoded = storage::Ebcdic::fromAscii(trimmed);
        for (std::size_t i = 0; i < std::min<std::size_t>(8, encoded.size()); i++) payload[8 + i] = encoded[i];
        for (std::size_t i = 0; i < std::min<std::size_t>(10, encoded.size()); i++) payload[40 + i] = encoded[i];
    }
    return payload;
}

// Transient 05, IPL control: it does not return, it reboots the machine.
// The request word is the IPL source the guest has just written through
// SVC 0F as direct area word 1074; bit 0x02 asks for the next IPL from
// disk, bit 0x10 from tape, and the body then performs a pseudo IPL.  This
// is the last instruction of an SSP generation.  The closest a control
// processor with no persistent machine object can get is to STOP; taking
// the restart is the operator's move.
bool As36ControlStorageProcessor::transientIplControl(int requestBlock)
{
    (void)requestBlock;
    int request = directArea_.read(DirectArea::kIplSource);

    if ((request & 0xFF) == 0) {
        trace_.csp("transient 05 (IPL control): request word {:04X} has a zero low byte, so the body frees the "
                   "action element and returns without doing anything. No IPL is being asked for",
                   request);
        return true;
    }

    const char* source = (request & 0x02) != 0 ? "disk" : (request & 0x10) != 0 ? "tape" : nullptr;
    const char* arm = (request & 0x02) != 0   ? "bit 02: IPL type 2 and IPL from disk allowed, so the next IPL is FROM DISK"
                      : (request & 0x10) != 0 ? "bit 10: a tape located and IPL type 0, so the next IPL is FROM TAPE"
                                              : "no arm decoded for these bits";

    // The machine's IPL source becomes the requested one.  The machine
    // definition is immutable on this side, so the new source is recorded
    // here for the operator's `ipl` to consult; the name reported is the
    // one the reference would show.
    std::string iplSourceName = source != nullptr ? std::string(source) : cfg_.iplSourceName;
    if (source != nullptr) pseudoIplSource_ = source;
    pseudoIplRequested_ = true;

    msp_->halt(fmt::format("transient 05: the guest asked for a PSEUDO IPL (SVC 50 inline 05, request word {:04X}; {}). "
                           "The A/36 host's pseudo IPL copies the install data, flushes S/36 storage to disk and restarts, so "
                           "control does not return "
                           "here - `$IPS Psuedo IPL` on the microcode volumes. The IPL source is now '{}' and the machine "
                           "is stopped at the point the restart would happen; `ipl` to take it.",
                           request, arm, iplSourceName));
    trace_.csp("transient 05 (IPL control): PSEUDO IPL requested, request word {:04X} - {}. IPL source is now '{}'",
               request, arm, iplSourceName);
    return true;
}

// Transient 09, storage block cleanup, dispatched on the request block's
// byte 9.  Only the shared free-and-return tail is modelled: the 0x60 walk
// deletes guest storage blocks reached through a native table this
// emulator does not represent.
bool As36ControlStorageProcessor::transientStorageCleanup(int xr1, int xr2, int requestBlock)
{
    (void)xr1;
    (void)xr2;
    int function = requestBlock != 0 ? m_.readByte(requestBlock + 9) : -1;
    if (function == 0x60 || function == 0x50)
        trace_.csp("transient 09 (storage cleanup): rb+9 = {:02X}, which is the {} arm - it walks a table in the "
                   "emulator layer and deletes storage blocks, and neither the table nor the walk is modelled. Returning without deleting "
                   "anything; blocks it would have freed stay allocated",
                   function, function == 0x60 ? "block-chain delete" : "sub-coded");
    else
        trace_.csp("transient 09 (storage cleanup): rb+9 = {:02X} takes the body's shared tail - free the action "
                   "element and return, which is what this does",
                   function);
    return true;
}

// Transient 0E (set trace), reached through saved XR2: the native system
// trace's control request.  The native transient dispatcher's entry for 0E
// calls it unconditionally and then frees the ACE.  Byte +0 of
// the XR2 block is a set of request flags and +1 a modifier.  SSP sends
// A6 (80 20 04 02) and then 66 (40 20 04 02) from #MSTR at every IPL;
// Release 1 sends 46 in place of 66.
//
// The trace control area is the #SYSTRAC disk sector whose 1-based address
// low storage 0A0F holds (read through the disk-address conversion, which
// takes the address minus one).  The transient reads it first, whatever the
// request.  If it does not begin "#SYSTRAC" with +1A nonzero, the answer is
// +06 = 01 and +0E = the trace status byte, and SSP writes a fresh area with SVC 40 and asks again.
// Otherwise:
//
//   no 40: if any of 20/04/02 is set, the block receives the
//      area's image (block +00..+45 = area +08..+4D), the status byte takes
//      bits 20/02 from the new +0E, and +3C..+3D gets the disk-trace count.
//   40 with 04: status bits 20/02 from +0E; the 16-byte
//      function trace ID table +16..+25 goes to the area and to guest 0250;
//      +02 sets the trace options; +26..+31 are the per-SVC trace flags.
//   40 with 02: +0F..+11, +12 and +13..+15 describe the main
//      storage trace table (start, size in sectors, end).
//   40 with 20: +37..+39 and +3A..+3B describe the disk trace.
//   40 with 10 or 08: start or stop logging to disk - not
//      modelled, refused before anything changes.
//
// The area goes back to disk with the status byte at +16, and
// the block gets +0E = status, +06 = 00.  Request bit 01 (answer in the
// ACE) and modifier bit 02 (alternate trace control blocks) are refused.
bool As36ControlStorageProcessor::transientTraceStatus(int xr2)
{
    static constexpr int kAreaBytes = storage::DiskBackend::kSectorBytes;
    static constexpr uint8_t kEyeCatcher[8] = {0x7B, 0xE2, 0xE8, 0xE2, 0xE3, 0xD9, 0xC1, 0xC3};   // #SYSTRAC
    static constexpr int kFunctionTraceIdTable = 0x0250;

    if (xr2 == 0) return refuse("transient 0E (set trace): XR2 is zero - the transient's no-block arm is not modelled");
    int block;
    if (!resolveThreeByteAddress(xr2, block)) return false;
    if (!m_.inRange(block, 0x46))
        return refuse("transient 0E (set trace): XR2 block {:06X} runs past main storage", block);
    const uint8_t request = m_.readByte(block);
    const uint8_t modifier = m_.readByte(block + 1);
    if ((request & 0x01) != 0)
        return refuse("transient 0E (set trace): XR2 block {:06X}, request {:02X} {:02X}: bit 01 returns the code in the "
                      "ACE, which is not modelled; block UNCHANGED",
                      block, request, modifier);
    if ((modifier & 0x02) != 0)
        return refuse("transient 0E (set trace): XR2 block {:06X}, request {:02X} {:02X}: modifier bit 02 queues an "
                      "alternate trace control block, which is not modelled; block UNCHANGED",
                      block, request, modifier);
    if ((request & 0x40) != 0 && (request & 0x18) != 0)
        return refuse("transient 0E (set trace): XR2 block {:06X}, request {:02X} {:02X}: bits 10/08 start or stop "
                      "logging the trace to disk, which is not modelled; block UNCHANGED",
                      block, request, modifier);

    int sector;
    if (!traceAreaSector(sector)) return false;
    std::array<uint8_t, kAreaBytes> area{};
    diskRead(sector, area.data(), "transient 0E #SYSTRAC");
    NativeTrace& t = nativeTrace_;

    auto answer = [&](uint8_t rc, const char* why) {
        m_.writeByte(block + 0x0E, t.status);
        m_.writeByte(block + 0x06, rc);
        trace_.csp("transient 0E (set trace): XR2 block {:06X}, request {:02X} {:02X} -> +06 = {:02X}, +0E = {:02X} ({})",
                   block, request, modifier, rc, t.status, why);
        return true;
    };
    if (!std::equal(std::begin(kEyeCatcher), std::end(kEyeCatcher), area.begin()) || area[0x1A] == 0)
        return answer(0x01, "no #SYSTRAC trace control area in the sector named by 0A0F");

    auto copyBlock = [&](int blockOffset, int areaOffset, int length) {
        for (int i = 0; i < length; i++) area[static_cast<std::size_t>(areaOffset + i)] = m_.readByte(block + blockOffset + i);
    };
    auto statusFromBlock = [&]() {
        t.status = static_cast<uint8_t>((t.status & ~0x22) | (m_.readByte(block + 0x0E) & 0x22));
    };

    if ((request & 0x40) != 0) {
        if ((request & 0x04) != 0) {
            statusFromBlock();
            copyBlock(0x16, 0x1E, 16);
            for (int i = 0; i < 16; i++) m_.writeByte(kFunctionTraceIdTable + i, m_.readByte(block + 0x16 + i));
            const uint8_t options = m_.readByte(block + 2);
            t.flags = static_cast<uint8_t>(((options & 0x08) != 0 ? 0x01 : 0) | ((options & 0x80) != 0 ? 0x02 : 0) |
                                           ((options & 0x20) != 0 ? 0x04 : 0));
            copyBlock(0x26, 0x2E, 16);
            for (int i = 0; i < 96; i++)
                t.svcFlags[static_cast<std::size_t>(i)] =
                    static_cast<uint8_t>((m_.readByte(block + 0x26 + i / 8) & (0x80 >> (i % 8))) != 0 ? 1 : 0);
            t.options = static_cast<uint8_t>((options & 0xF8) | (t.options & 0x07));
            area[0x0A] = options;
        }
        if ((request & 0x02) != 0) {
            if ((t.status & 0x10) != 0) return answer(0x08, "the trace is being logged to disk");
            t.tableSectors = m_.readByte(block + 0x12);
            area[0x1A] = static_cast<uint8_t>(t.tableSectors);
            t.start = t.next = m_.readAddr24(block + 0x0F);
            copyBlock(0x0F, 0x17, 3);
            t.end = m_.readAddr24(block + 0x13);
            copyBlock(0x13, 0x1B, 3);
            t.status = static_cast<uint8_t>(t.status & ~0x05);
        }
        if ((request & 0x20) != 0) {
            if ((t.status & 0x10) != 0) return answer(0x08, "the trace is being logged to disk");
            const int limit = m_.readHalf(block + 0x3A);
            if (t.tableSectors == 0)
                return refuse("transient 0E (set trace): XR2 block {:06X}, request {:02X}: arm 20 with no table size "
                              "set; the transient's sizing loop would never end",
                              block, request);
            t.diskWritten = 0;
            area[0x44] = 0;
            area[0x45] = 0;
            t.diskSector = m_.readAddr24(block + 0x37);
            copyBlock(0x37, 0x3F, 3);
            int span = 0;
            while (span <= limit) span += t.tableSectors;
            t.diskSpan = span - t.tableSectors;
            area[0x42] = static_cast<uint8_t>(t.diskSpan >> 8);
            area[0x43] = static_cast<uint8_t>(t.diskSpan);
            copyBlock(0x3E, 0x46, 8);
        }
    } else if ((request & 0x26) != 0) {
        for (int i = 0; i < 0x46; i++) m_.writeByte(block + i, area[static_cast<std::size_t>(8 + i)]);
        statusFromBlock();
        m_.writeHalf(block + 0x3C, static_cast<uint16_t>(t.diskWritten));
    }

    area[0x16] = t.status;
    diskWrite(sector, area.data(), "transient 0E #SYSTRAC");
    return answer(0x00, (request & 0x40) != 0 ? "trace control set from the block; #SYSTRAC rewritten"
                                              : "block filled from #SYSTRAC");
}

// The #SYSTRAC sector: low storage 0A0F holds its 1-based disk address.
bool As36ControlStorageProcessor::traceAreaSector(int& sector)
{
    static constexpr int kTraceAreaPointer = 0x0A0F;
    const int address = m_.readAddr24(kTraceAreaPointer);
    sector = address - 1;
    if (address < 1 || sector >= disk_.sectorCount())
        return refuse("transient 0E (set trace): the #SYSTRAC disk address {:06X} in 0A0F is outside the volume ({} "
                      "sectors)",
                      address, disk_.sectorCount());
    return true;
}

std::vector<int> As36ControlStorageProcessor::captureNativeTrace() const
{
    const NativeTrace& t = nativeTrace_;
    std::vector<int> v = {t.status, t.options, t.flags, t.next, t.end, t.start, t.tableSectors, t.diskSector,
                          t.diskSpan, t.diskWritten};
    v.insert(v.end(), t.svcFlags.begin(), t.svcFlags.end());
    return v;
}

bool As36ControlStorageProcessor::restoreNativeTrace(const std::vector<int>& v, std::string& failure)
{
    if (v.size() != 10 + 96) {
        failure = fmt::format("native trace record has {} values, not {}", v.size(), 10 + 96);
        return false;
    }
    NativeTrace t;
    t.status = static_cast<uint8_t>(v[0]);
    t.options = static_cast<uint8_t>(v[1]);
    t.flags = static_cast<uint8_t>(v[2]);
    t.next = v[3];
    t.end = v[4];
    t.start = v[5];
    t.tableSectors = v[6];
    t.diskSector = v[7];
    t.diskSpan = v[8];
    t.diskWritten = v[9];
    for (std::size_t i = 0; i < 96; i++) t.svcFlags[i] = static_cast<uint8_t>(v[10 + i]);
    nativeTrace_ = t;
    return true;
}

// Transient 3F (device inquiry) answers in the caller's WR4 (request block
// +32).  Its entry takes the unit byte at XR2+12 and looks the device up in
// the native work-station map; when there is no native device it stores
// 0000 in WR4 and returns without touching either block.  Only its found-device arms build a native
// object, store its identifier at XR1+51 and can return FFFE.  This
// emulator keeps no such native device object, so it takes the not-found
// exit.  SSP calls it from #CAPT+04CF with inline 00 00 when XR1+51 is
// zero, then tests WR4 for 0000 (carry on), FFFE or anything else (two
// messages).  Any other inline shape is refused.
bool As36ControlStorageProcessor::transientDeviceInquiry(uint8_t inline2, uint8_t inline3, int requestBlock)
{
    if (inline2 != 0x00 || inline3 != 0x00)
        return refuse("transient 3F (device inquiry): inline {:02X} {:02X} is not the modelled 00 00 shape; WR4 UNCHANGED", inline2,
                      inline3);
    RequestBlock::writeWr(m_, requestBlock, 4, 0x0000);
    trace_.csp("transient 3F (device inquiry): no native device object for the unit at XR2+12 -> WR4 = 0000, blocks "
               "unchanged (the work-station map's not-found exit)");
    return true;
}

// Write a two-digit positive value as EBCDIC zoned decimal F0..F9.
void As36ControlStorageProcessor::writeZonedTwoDigits(int address, int value)
{
    m_.writeByte(address, static_cast<uint8_t>(0xF0 | ((value / 10) % 10)));
    m_.writeByte(address + 1, static_cast<uint8_t>(0xF0 | (value % 10)));
}

// Write a two-digit positive value as one packed-BCD byte.
void As36ControlStorageProcessor::writePackedTwoDigits(int address, int value)
{
    m_.writeByte(address, static_cast<uint8_t>((((value / 10) % 10) << 4) | (value % 10)));
}

// Transient 37 operation 04: the guest sets its date and time.  The block
// carries packed hour, minute, second, year, month and day at +2..+7, the
// layout operation 05 returns (observed: the attended IPL panel's confirmed
// date and time arrive here).  As the machine's time-of-day routine moves the persisted TOD offset and
// never a counter, this moves the guest clock's epoch only; machine time and
// every armed native timer are untouched.  A two-digit year below 40 is
// taken as 20yy, otherwise 19yy (emulator policy).  A block whose digits do
// not form a valid date and time is left unchanged and reported.
bool As36ControlStorageProcessor::setTimeOfDayFromTransient(int block)
{
    auto packed = [this](int address, int& value) {
        uint8_t b = m_.readByte(address);
        int hi = b >> 4, lo = b & 0x0F;
        if (hi > 9 || lo > 9) return false;
        value = hi * 10 + lo;
        return true;
    };
    int hour = 0, minute = 0, second = 0, year = 0, month = 0, day = 0;
    bool digits = packed(block + 2, hour) && packed(block + 3, minute) && packed(block + 4, second) &&
                  packed(block + 5, year) && packed(block + 6, month) && packed(block + 7, day);
    static const int kDaysInMonth[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    machine::GuestClock::Civil when;
    when.year = year < 40 ? 2000 + year : 1900 + year;
    bool leap = (when.year % 4 == 0 && when.year % 100 != 0) || when.year % 400 == 0;
    bool valid = digits && hour < 24 && minute < 60 && second < 60 && month >= 1 && month <= 12 && day >= 1 &&
                 day <= (month == 2 && !leap ? 28 : kDaysInMonth[month - 1]);
    if (!valid) {
        return refuse("transient 37 (time of day): XR1 block {:06X}, operation 04 with +2..+7 = {:02X} {:02X} {:02X} {:02X} "
                      "{:02X} {:02X}, which is not a packed time and date; block UNCHANGED",
                      block, m_.readByte(block + 2), m_.readByte(block + 3), m_.readByte(block + 4),
                      m_.readByte(block + 5), m_.readByte(block + 6), m_.readByte(block + 7));
    }
    when.month = month;
    when.day = day;
    when.hour = hour;
    when.minute = minute;
    when.second = second;
    m_.clock.setTimeOfDay(when);
    m_.writeByte(block + 1, 0x00);
    trace_.csp("transient 37 (time of day): XR1 block {:06X}, operation 04 -> +1 = 00, guest clock set to {:02}:{:02}:{:02} "
               "{:04}-{:02}-{:02} from packed +2..+7; the guest epoch moved, machine time and native timers did not",
               block, hour, minute, second, when.year, month, day);
    return true;
}

// Transient 37, the time-of-day transient, addressed through saved XR1.
// Operation 05 places packed hour, minute, second, year, month and day at
// request+2..+7 and returns status zero (the guest clock, as SVC 2E);
// operation 04 sets them.  Operation 0A returns machine status: bit 02 is
// the manual key state, the one native flag this emulator models; the +8
// native query result is left unchanged.
bool As36ControlStorageProcessor::transientTimeOfDay(int xr1)
{
    int block;
    if (!resolveThreeByteAddress(xr1, block)) return false;

    uint8_t operation = m_.readByte(block);
    if (operation < 1 || operation > 11) {
        m_.writeByte(block + 1, 0x80);
        trace_.csp("transient 37 (time of day): XR1 block {:06X}, operation {:02X} outside 01..0B -> +1 = 80",
                   block, operation);
        return true;
    }

    if (operation == 0x05) {
        machine::GuestClock::Civil now = m_.clock.timeOfDay();
        m_.writeByte(block + 1, 0x00);
        writePackedTwoDigits(block + 2, now.hour);
        writePackedTwoDigits(block + 3, now.minute);
        writePackedTwoDigits(block + 4, now.second);
        writePackedTwoDigits(block + 5, now.year % 100);
        writePackedTwoDigits(block + 6, now.month);
        writePackedTwoDigits(block + 7, now.day);
        trace_.csp("transient 37 (time of day): XR1 block {:06X}, operation 05 -> +1 = 00, packed {:02}:{:02}:{:02} "
                   "{:02}-{:02}-{:02} at +2..+7 (guest clock)",
                   block, now.hour, now.minute, now.second, now.year % 100, now.month, now.day);
        return true;
    }

    if (operation == 0x04) return setTimeOfDayFromTransient(block);

    if (operation != 0x0A) {
        return refuse("transient 37 (time of day): XR1 block {:06X}, operation {:02X} is valid but its time-of-day operation body is not "
                      "implemented; block UNCHANGED",
                      block, operation);
    }

    bool manual = sameIgnoringCase(cfg_.iplType, "attend");
    uint8_t status = manual ? 0x02 : 0x00;
    m_.writeByte(block + 1, status);
    trace_.csp("transient 37 (time of day): XR1 block {:06X}, operation 0A -> +1 = {:02X}; native status bit 14/manual key is {}, "
               "native status bits 12, 13 and 31 are not represented and therefore clear. +8 native-query result remains "
               "unchanged (not decoded; #CPTS does not consume it)",
               block, status, manual ? "set (attend)" : "clear (unattend)");
    return true;
}

// Transient 03, the system disk area locator.  The caller points XR2 at a
// block, puts a two-byte area identifier in +2..3, and gets back the
// area's disk sector in +2..4 and a second value in +8; block+0 bit 0x08
// makes the block a chain of 90-byte entries and bit 0x10 asks for the
// entry to be resolved.
bool As36ControlStorageProcessor::transientLoadControl(int xr2)
{
    int block;
    if (!resolveThreeByteAddress(xr2, block)) return false;

    uint8_t control = m_.readByte(block + 0);

    // Bits 08 and 80 together: a control storage read, which only a System/36
    // control processor answers (the Advanced/36 host never receives one) and which leaves +1
    // alone.
    if ((control & kLoaderReadControlStorage) == kLoaderReadControlStorage) return readControlStorage(block, control);

    // +1 is cleared before anything is decided.
    m_.writeByte(block + 1, 0);

    if ((control & kLoaderChained) != 0) return loadControlChain(block, control);

    resolveArea(block, control);
    return true;
}

// The chained sub-form: a singly linked list of fixed 90-byte entries.  An
// entry with both 0x08 and 0x10 is a link the walk steps over (clearing the
// next entry's +1); the walk stops at the first entry with 0x08 clear,
// which is resolved, or with 0x08 set and 0x10 clear, the end of the chain
// with nothing resolved.  The header itself must carry 0x10.
bool As36ControlStorageProcessor::loadControlChain(int block, uint8_t control)
{
    if ((control & kLoaderResolve) == 0) {
        trace_.csp("transient 03 (loader): chained header at block {:06X} has +0 = {:02X} (bit 08 without bit 10) - chain not "
                   "walked",
                   block, control);
        return true;
    }

    int entry = block;
    for (int step = 0; step < kLoaderChainMaxEntries; step++) {
        m_.writeByte(entry + kLoaderChainStride + 1, 0);
        entry += kLoaderChainStride;
        uint8_t c = m_.readByte(entry + 0);

        if ((c & kLoaderChained) == 0) {
            trace_.csp("transient 03 (loader): chained walk resolves entry {:06X} (+0 = {:02X})", entry, c);
            resolveArea(entry, c);
            return true;
        }

        if ((c & kLoaderResolve) == 0) {
            trace_.csp("transient 03 (loader): chained walk ends at entry {:06X} (+0 = {:02X}, bit 08 without bit 10) - no entry "
                       "resolved",
                       entry, c);
            return true;
        }
        // 0x18: a link; loop to the next entry.
    }

    // Not the machine's behaviour: it would walk a malformed all-links chain
    // until it ran off mapped storage.  The links are guest data, so the
    // walk is bounded and refused rather than spun.
    trace_.csp("transient 03 (loader): chained walk from block {:06X} passed {} entries with no terminator - refusing (guard has "
               "no counterpart in the Advanced/36 host code)",
               block, kLoaderChainMaxEntries);
    return true;
}

// The control storage loader on a System/36 ($NULC, module 0003, which is
// transient 03) treats a block with +0 bit 08 as a move of control storage
// words rather than a load: +2..3 is the word count, +4..5 the control
// storage word address, +6..8 the main storage buffer.  Bit 80 reads the
// words into the buffer, high byte first; bit 80 clear would write the
// buffer into control storage, and bit 10 chains a further 9-byte block.
// SSP R4 and R5 #MSIPL read the task table this way before "IPL from disk"
// (CspControlStorage.h).  Only that table is modelled: a read reaching
// outside it is refused before any byte is written, and a chained block is
// not followed (no SSP sets bit 10 here).
bool As36ControlStorageProcessor::readControlStorage(int block, uint8_t control)
{
    const int words = m_.readHalf(block + 2);
    const int address = m_.readHalf(block + 4);
    const int pointer = m_.readAddr24(block + 6);

    for (int i = 0; i < words; i++) {
        if (!CspTaskTable::word(address + i).has_value()) {
            return refuse("transient 03 ($NULC): +0 = {:02X} reads {} control storage words from {:04X}, but word {:04X} "
                          "is outside the one table modelled ({:04X}..{:04X}); buffer {:06X} UNCHANGED",
                          control, words, address, address + i, CspTaskTable::kFirstWord, CspTaskTable::kEndWord - 1,
                          pointer);
        }
    }

    for (int i = 0; i < words * 2; i++) {
        const uint16_t value = *CspTaskTable::word(address + i / 2);
        const uint8_t byte = static_cast<uint8_t>((i % 2) == 0 ? value >> 8 : value & 0xFF);
        int real;
        if (!resolveThreeByteAddress((pointer & 0xFF0000) | ((pointer + i) & 0xFFFF), real)) return false;
        m_.writeByte(real, byte);
    }

    trace_.csp("transient 03 ($NULC): +0 = {:02X} reads {} control storage words from {:04X} into buffer {:06X} (the task "
               "table: no other task)",
               control, words, address, pointer);
    if ((control & kLoaderResolve) != 0)
        trace_.csp("transient 03 ($NULC): +0 bit 10 chains a further block; not followed (not modelled)");
    return true;
}

// Resolve one area-locator entry in place.  The keyboard translate tables
// (FB10..FBEF, keyed by guest 0x097F) are at sector 592 but their INDEX
// comes from a computed jump through a runtime pointer, so they are
// answered not-found and the divergence is said.
void As36ControlStorageProcessor::resolveArea(int entry, uint8_t control)
{
    if ((control & kLoaderResolve) == 0) {
        trace_.csp("transient 03 (loader): entry {:06X} has +0 = {:02X}, neither bit 08 nor bit 10 - nothing to resolve", entry,
                   control);
        return;
    }

    int key = m_.readHalf(entry + 2);

    if (key >= kKeyboardTableFirst && key <= kKeyboardTableLast) {
        m_.writeAddr24(entry + 2, kLoaderNotFound);
        trace_.csp("transient 03 (loader): area {:04X} is a keyboard translate table (FBxx, this machine's is {:04X} from guest "
                   "097F = {:02X}) -> sector 592, but the table INDEX comes from a computed jump through TOC[0x358], a runtime "
                   "pointer. Answering not-found; DIVERGES from the machine, which would answer.",
                   key, kKeyboardTableFirst + m_.readByte(kKeyboardTableSelector), m_.readByte(kKeyboardTableSelector));
        return;
    }

    // A System/36 system unit locates an area through its load-module
    // directory.  An area the directory does not name gets the answer the
    // Advanced/36 host gives from constants: before SSP is first generated
    // the directory holds only the baseline, and SSP's generation start
    // reads $LEVEL (F010) wherever the loader says without testing for not found,
    // so the constant is what keeps a blank volume's level at 00.
    if (microcodeIdentity()) {
        std::optional<std::vector<MicrocodeEntry>> directory = readMicrocodeDirectory("transient 03");
        if (const MicrocodeEntry* e = directory ? MicrocodeDirectory::find(*directory, static_cast<uint16_t>(key)) : nullptr;
            e != nullptr) {
            m_.writeAddr24(entry + 2, e->sector);
            m_.writeByte(entry + 8, e->length);
            trace_.csp("transient 03 (loader): area {:04X} ({}) -> sector {}, +8 = {}, from the load-module directory",
                       key, MicrocodeDirectory::describe(e->id), e->sector, e->length);
            return;
        }
        if (directory)
            trace_.csp("transient 03 (loader): area {:04X} is not in the load-module directory at sector {} ({} entries); "
                       "the constant table answers",
                       key, MicrocodeDirectory::kFirstSector, directory->size());
    }

    int sector, plus8;
    if (!loadControlArea(key, sector, plus8)) {
        m_.writeAddr24(entry + 2, kLoaderNotFound);
        trace_.csp("transient 03 (loader): area {:04X} is not one of the six the table names (and the keyboard-table key at "
                   "guest 097F is not modelled) -> +2..4 = FF0000, not found",
                   key);
        return;
    }

    m_.writeAddr24(entry + 2, sector);
    m_.writeByte(entry + 8, static_cast<uint8_t>(plus8));
    trace_.csp("transient 03 (loader): area {:04X} -> sector {}, +8 = {}", key, sector, plus8);
}

// The area table, in the order the machine tests it.  The sectors are
// literals in the instruction stream, properties of the machine rather
// than of the volume.
bool As36ControlStorageProcessor::loadControlArea(int key, int& sector, int& plus8)
{
    switch (key) {
        case 0xC104: sector = 27;   plus8 = 4; return true;
        case 0xF010: sector = 580;  plus8 = 1; return true;
        case 0xF020: sector = 580;  plus8 = 1; return true;
        case 0xFEFE: sector = 8191; plus8 = 0; return true;
        case 0x804E: sector = 581;  plus8 = 9; return true;
        case 0xFCF7: sector = 7217; plus8 = 0; return true;
        default: sector = 0; plus8 = 0; return false;
    }
}

// The machine's one rule for a three-byte guest address: below 0x800000
// it is real, at or above it the low sixteen bits are task-translated.
bool As36ControlStorageProcessor::resolveThreeByteAddress(int value, int& real)
{
    if ((value & kThreeByteTranslated) == 0) {
        real = value;
        return true;
    }
    machine::StorageProtection fault;
    if (m_.resolve(static_cast<uint16_t>(value), machine::MspRegisters::kPactTranslate, machine::MachineState::kAtrTaskGroup0,
                   false, real, &fault))
        return true;
    real = 0;
    return refuse("transient parameter address {:06X} is translated and does not resolve - {}", value, fault.message());
}

}  // namespace sim36::processors::controlstorage
