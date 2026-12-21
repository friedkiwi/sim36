// The Advanced/36 control storage processor: transfer control, the request
// block stack, the loader and task termination.
//
// SVC 04/10/14 (transfer by identifier, by address, by array), SVC 11 (main
// storage exit), SVC 05 (free second request block), SVC 0C/0D (fast
// transfer and exit), SVC 22 (dump / terminate task), SVC 52 (the relocating
// loader), the program block build and readiness, and the task-root
// termination path with its dependency scan.
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"

#include <algorithm>

#include <fmt/format.h>

#include "Devices/WorkStationIob.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/MapParameterList.h"
#include "Processors/ControlStorage/ProgramBlock.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Storage/Ebcdic.h"

namespace sim36::processors::controlstorage {

namespace {

// The library extent of the phase-2 job entry module whose asynchronous
// attach the dispatcher orders after the console's job pointer is linked.
constexpr long long kSvatJobEntryExtent = 99816;

const char* continuationName(As36ControlStorageProcessor::NativeTransferContinuation c)
{
    return c == As36ControlStorageProcessor::NativeTransferContinuation::AbnormalEnd ? "AbnormalEnd" : "TaskTermination";
}

}  // namespace

void As36ControlStorageProcessor::pushNativeTransferContinuation(int tb, NativeTransferContinuation kind)
{
    nativeTransferContinuations_[tb].push_back(kind);
}

// ---- SVC 10, 14 and 04 ----------------------------------------------------------

// SVC 10, Transfer Control by Address.  Inline 1-2 address a transfer
// control table entry: a 3-byte disk sequential sector address, a 1-byte
// length in sectors and an attribute byte.  Inline 3 is an entry point
// number.  The entry address is resolved against the CALLER'S instruction
// fetch prefix, as the manual requires.
bool As36ControlStorageProcessor::transferControlByAddress(SvcRequest& req)
{
    int entryLogical = (req.inline1 << 8) | req.inline2;
    uint8_t piar = m_.readByte(req.requestBlock + RequestBlock::kOffPiar);
    int entry;
    if (!m_.resolve(static_cast<uint16_t>(entryLogical), piar, machine::MachineState::kAtrTaskGroup0, false, entry))
        return refuse("SVC 10: table entry {:04X} resolved against piar {:02X} is not addressable - the page is "
                      "protected or unmapped",
                      entryLogical, piar);

    trace_.csp("SVC 10: table entry {:04X} resolved against piar {:02X} -> {:06X}", entryLogical, piar, entry);
    return transferControl(req, "SVC 10", entry, req.inline3);
}

// SVC 14, the Advanced/36 array transfer: inline 1-2 are a REAL 16-bit
// guest address of a four-byte descriptor whose byte 0 is the largest valid
// selector and bytes 1-3 name a five-byte transfer control table; inline 3
// is the selector.  The entry is table + 5 * selector, entered at point 0.
bool As36ControlStorageProcessor::arrayTransfer(SvcRequest& req)
{
    int descriptor = (req.inline1 << 8) | req.inline2;
    if (descriptor < 0 || descriptor + 3 >= m_.backingBytes())
        return refuse("SVC 14: array transfer descriptor {:04X} is outside main storage (inline {:02X} {:02X} {:02X})",
                      descriptor, req.inline1, req.inline2, req.inline3);

    uint8_t selector = req.inline3;
    uint8_t lastSelector = m_.readByte(descriptor);
    // Only selector > last is invalid: equality selects the last entry.
    if (lastSelector < selector)
        return refuse("SVC 14: array transfer descriptor {:04X} last selector {:02X} is below requested selector {:02X}; "
                      "the array transfer takes the SVC error exit with code 6",
                      descriptor, lastSelector, selector);

    int table = m_.readAddr24(descriptor + 1);
    long long entryLong = static_cast<long long>(table) + 5LL * selector;
    if (entryLong < 0 || entryLong + 4 >= m_.backingBytes())
        return refuse("SVC 14: array transfer descriptor {:04X} selects entry {:06X} (table {:06X} + 5 * {:02X}), outside main "
                      "storage",
                      descriptor, entryLong, table, selector);
    int entry = static_cast<int>(entryLong);

    trace_.csp("SVC 14: array transfer descriptor {:04X} last selector {:02X}, table {:06X} + 5 * selector {:02X} -> "
               "entry {:06X}; the transfer entry, entry point 0",
               descriptor, lastSelector, table, selector, entry);
    return transferControl(req, "SVC 14 array transfer", entry, 0);
}

// SVC 04, Transfer Control by ID: the same operation as SVC 10 reached by
// identifier.  The system transfer control table is an array of the same
// five-byte entries, indexed by the identifier, with 80 entries; identifier
// 4 is reserved and terminates the task; the entry point is always 0.
bool As36ControlStorageProcessor::transferControlById(SvcRequest& req)
{
    uint8_t id = req.inline1;

    if (id == kTransferControlTerminate) {
        trace_.csp("SVC 04: identifier 4 is the transfer by identifier's reserved 'terminate this task' (it goes to "
                   "task termination)");
        return terminateTaskRoot(req);
    }

    if (id > kTransferControlLastId) {
        trace_.csp("SVC 04: identifier {} is past the transfer control table's last entry ({}); the transfer by identifier "
                   "takes the SVC error exit with code 6",
                   id, kTransferControlLastId);
        return supervisorCallError(req, 6, "SVC 04");
    }

    int table = directArea_.read(DirectArea::kTransferControlTable);
    if (table == 0) {
        trace_.csp("SVC 04: the system transfer control table's base is zero. The transfer by identifier takes it from the "
                   "emulator layer, which "
                   "is control storage direct area word {} (area {}, displacement {:02X}) and is written by SVC 0F; "
                   "nothing has written it yet",
                   DirectArea::kTransferControlTable, DirectArea::kTransferControlTable >> 8,
                   DirectArea::kTransferControlTable & 0xFF);
        return false;
    }

    int entry = table + kTransferControlEntryBytes * id;
    trace_.csp("SVC 04: identifier {} -> table {:04X} + 5 x {} = entry {:04X}", id, table, id, entry);
    return transferControl(req, "SVC 04", entry, 0);
}

// Monitor seam for the supervisor-only slot-4 termination continuation,
// entered on the current task's real register save.  Nothing is
// manufactured.
bool As36ControlStorageProcessor::enterTerminationContinuationExperiment()
{
    int tb = currentTaskBlock_;
    int rb = currentRequestBlock_;
    int table = directArea_.read(DirectArea::kTransferControlTable);
    if (!TaskBlock::isTaskBlock(m_, tb) || rb == 0 || table == 0) return false;
    // The monitor enters it as a supervisor call would: the running task's
    // registers are spilled first and the current block is loaded after.
    if (!enterSupervisorContext("EXPERIMENT xferterm")) return false;

    SvcRequest req;
    req.r = 0x04;
    req.q = 0x01;
    req.requestBlock = rb;
    req.taskBlock = tb;
    stampRequest(rb, req);
    int entry = table + kTransferControlEntryBytes * kTransferControlTerminate;
    trace_.csp("EXPERIMENT xferterm: task termination internal continuation -> transfer table {:04X} + 5 x 4 = {:04X}; "
               "current task {:04X}, request block {:04X}",
               table, entry, tb, rb);
    bool ok = transferControl(req, "EXPERIMENT xferterm slot 4", entry, 0);
    return leaveSupervisorContext("EXPERIMENT xferterm") && ok;
}

// Shared by SVC 04 and SVC 10: validate the entry, find or build the
// program block for the module it names, and transfer.
bool As36ControlStorageProcessor::transferControl(SvcRequest& req, const std::string& call, int entry, int entryPoint)
{
    constexpr uint8_t kReturnToCaller = 0x01;   // Q bit 7
    constexpr uint8_t kAsynchronous = 0x20;     // Q bit 2

    int sector = m_.readAddr24(entry);           // disk sequential sector, 1-based
    int sectors = m_.readByte(entry + 3);        // length, in sectors
    uint8_t attribute = m_.readByte(entry + 4);  // flags

    trace_.csp("{}: entry {:04X} = sector {} (0-based {}), {} sectors, +4={:02X}; entry point {}, Q={:02X}{}{}", call,
               entry, sector, sector - 1, sectors, attribute, entryPoint, req.q,
               (req.q & kReturnToCaller) != 0 ? " return-to-caller" : " no-return",
               (req.q & kAsynchronous) != 0 ? " async" : "");

    // The privilege gate: an unprivileged caller may not transfer to an
    // entry whose attribute byte has bit 0x20; rb+48 bit 0x40 waives it,
    // which is how a fast exit reaches a privileged routine.
    bool waived = (m_.readByte(req.requestBlock + RequestBlock::kOffTransferFlags) & RequestBlock::kTransferFromFastExit) != 0;
    if (!RequestBlock::isPrivileged(m_, req.requestBlock) && !waived && (attribute & kAttributePrivileged) != 0) {
        return refuse("{}: entry {:04X} attribute {:02X} has bit 20 - the target is privileged and the caller is not "
                      "(rb+19 bit 0 set, rb+48 bit 40 clear); the transfer entry raises error stop 6",
                      call, entry, attribute);
    }

    // SA21-9436 3-75: attribute bit 0x10 means bytes 0-2 are a program BLOCK
    // guest address, not a disk sector.  With a nonzero value the block is
    // taken directly with no hash lookup and no disk read; a zero value
    // falls through to the swapped construction path below.
    if ((attribute & kAttributeResident) != 0 && sector != 0) {
        // A value at or above 0x800000 is translated, and the machine waits
        // on it rather than transferring: a wait that needs a dispatcher this
        // emulator does not model on this path.
        if ((sector & kTranslatedBit) != 0) {
            return refuse("{}: entry {:06X}{} attribute {:02X} is resident and its program block address {:06X} is "
                          "translated (>= 800000); the transfer entry waits on it through the general wait, and there "
                          "is no dispatcher to wait on",
                          call, entry, tagSuffix(entry), attribute, sector);
        }

        int residentPb = sector;
        trace_.csp("{}: entry {:06X}{} attribute {:02X} ({}) is RESIDENT - bytes 0-2 are program block {:04X} directly, "
                   "no hash lookup and no disk read (the transfer entry)",
                   call, entry, tagSuffix(entry), attribute, describeAttribute(attribute), residentPb);

        int residentNeed = ProgramBlock::pageCount(m_, residentPb);
        int residentHave = ProgramBlock::pagesReady(m_, residentPb);
        if (residentHave < residentNeed) {
            m_.writeAddr24(req.taskBlock + kTbTransferInterlock, residentPb);
            return refuse("{}: resident program block {:04X} has {} of {} pages ready; tb+57 set as the transfer "
                          "interlock and the task would wait, but there is no dispatcher to wait on",
                          call, residentPb, residentHave, residentNeed);
        }

        // The direct resident arm and the hash/disk arm converge on the same
        // request-frame lifetime: program exit drops one program-block
        // reference when it releases that frame.  The transfer entry activates
        // the already-known block before transfer activation just as it
        // activates a hash hit.  Omitting the
        // matching increment made repeated resident fast transfers count
        // down through zero and wrap the guest-owned use count.
        activateControlBlock(residentPb, call);
        return performTransfer(req, call, residentPb, entryPoint);
    }

    if (sector == 0) {
        // A zero disk address is the SWAPPED construction path, not a
        // missing address: a block-flags code is picked from the attribute
        // bits and a program block built with (count+7)/8 pages and no disk
        // read, and control RETURNS to the caller.  SA21-9436 3-75's
        // attribute bit 0x40 is "program requires swapping to disk", and
        // IPL phase 2's first job is to initialise the task work area, so a
        // swap-owning block with no disk image is exactly what belongs here.
        uint8_t flags = (attribute & kAttributeSwapped) != 0             ? ControlBlock::kFlagSwapArea
                        : (attribute & kAttributeNeedsTransientArea) == 0 ? static_cast<uint8_t>(0x42)
                                                                          : static_cast<uint8_t>(0x02);
        int pages = (sectors + 7) / 8;
        int failure;
        int swapped = buildControlBlock(ControlBlock::kTypeProgramBlock, flags, pages, pages, req.taskBlock, entry, call,
                                        failure);
        if (swapped == 0) {
            return refuse("{}: entry {:06X}{} is the swapped form and the storage-block build refused it (code {:06X})",
                          call, entry, tagSuffix(entry), failure);
        }

        trace_.csp("{}: entry {:06X}{} attribute {:02X} ({}) is the SWAPPED form - program block {:04X} built with flags "
                   "{:02X}, {} page(s), no disk read, and control RETURNS to the caller - which is what Q bit 0 asks for "
                   "and what the guest goes on to rely on.",
                   call, entry, tagSuffix(entry), attribute, describeAttribute(attribute), swapped, flags, pages);
        return true;
    }

    // Hash the sector to a chain head at guest 0xD03 + 4(n & 7) and walk it
    // comparing pb+48..50.  A hit means the module is already resident.
    int bucket = kProgramBlockHashTable + 4 * (sector & 7) + kProgramBlockChainLast;
    bool hashable = (attribute & ControlBlock::kAttributeNotHashed) == 0;
    int pb = hashable ? findProgramBlock(bucket, sector, call) : 0;
    bool resident = pb != 0;

    if (!resident) {
        pb = buildProgramBlock(sector, sectors, attribute, call);
        if (pb == 0)
            return refuse("{}: no program block could be built for sector {} ({} sector(s), attribute {:02X})", call,
                          sector, sectors, attribute);
        if (!makeProgramBlockReady(pb, call))
            return refuse("{}: program block {:04X} (sector {}) could not be made ready", call, pb, sector);
        // Attribute bit 40 gives a program block no queue head: such a
        // one-shot block must not be inserted in the resident hash.
        if (hashable)
            chainProgramBlock(bucket, pb, call);
        else
            trace_.csp("{}: program block {:04X} attribute {:02X} bit 40 is not hashable; the queue-head selection "
                       "gives it no resident queue",
                       call, pb, attribute);
    } else {
        trace_.csp("{}: sector {} is already resident, program block {:04X}", call, sector, pb);
        // A hashed block can outlive its bytes in the single real system
        // transient area; pb+20 alone does not prove it still owns 0x1000.
        if ((ProgramBlock::attribute(m_, pb) & kAttributeNeedsTransientArea) != 0 && currentTransientProgramBlock_ != pb) {
            trace_.csp("{}: resident transient PB {:04X} is not current owner {:04X}; reacquiring it before transfer", call,
                       pb, currentTransientProgramBlock_);
            if (!makeProgramBlockReady(pb, call + " transient reacquire"))
                return refuse("{}: resident transient program block {:04X} could not be reacquired into the system "
                              "transient area",
                              call, pb);
        }
    }

    // Every successful lookup/build takes one use-count reference before
    // testing readiness and constructing the request block; the release of
    // the frame drops exactly this reference.
    activateControlBlock(pb, call);

    // The last test, and note the sense: NOT less-than takes the transfer.
    int need = ProgramBlock::pageCount(m_, pb);
    int have = ProgramBlock::pagesReady(m_, pb);
    if (have < need) {
        m_.writeAddr24(req.taskBlock + kTbTransferInterlock, pb);
        return refuse("{}: program block {:04X} has {} of {} pages ready; tb+57 set as the transfer interlock and the task "
                      "would wait, but there is no dispatcher to wait on",
                      call, pb, have, need);
    }

    return performTransfer(req, call, pb, entryPoint);
}

// Render an attribute byte the way SA21-9436 3-75 names its bits.
std::string As36ControlStorageProcessor::describeAttribute(uint8_t a)
{
    std::vector<std::string> parts;
    if ((a & kAttributeTranslated) != 0) parts.push_back("translated");
    if ((a & kAttributeSwapped) != 0) parts.push_back("swapped to disk");
    if ((a & kAttributePrivileged) != 0) parts.push_back("privileged");
    if ((a & kAttributeResident) != 0) parts.push_back("RESIDENT: 0-2 is a program block address");
    if ((a & kAttributeCoreSizeDiffers) != 0) parts.push_back("core size != program size");
    if ((a & kAttributeNeedsTransientArea) != 0) parts.push_back("needs the system transient area");
    if ((a & 0x09) != 0) parts.push_back("bits 08/01 set, which the manual calls NOT USED");
    if (parts.empty()) return "none";
    std::string s;
    for (std::size_t i = 0; i < parts.size(); i++) {
        if (i != 0) s += ", ";
        s += parts[i];
    }
    return s;
}

// The four EBCDIC characters an SSP module writes in front of a transfer
// table entry, plus a 0A.  Not architected, but every entry in the phase 1
// member carries one, and naming it turns a refusal into a diagnosis.
std::string As36ControlStorageProcessor::tagSuffix(int entry)
{
    std::string t = entryTag(entry);
    return t.empty() ? std::string() : " (" + t + ")";
}

std::string As36ControlStorageProcessor::entryTag(int entry)
{
    uint8_t b[4];
    for (int i = 0; i < 4; i++) b[i] = m_.readByte(entry - 5 + i);
    for (uint8_t c : b)
        if (c < 0x40) return std::string();
    std::string s = storage::Ebcdic::toAscii(b, 4);
    // Trim as the reference does.
    std::size_t first = s.find_first_not_of(' ');
    if (first == std::string::npos) return std::string();
    std::size_t last = s.find_last_not_of(' ');
    return s.substr(first, last - first + 1);
}

// Give the callee a fresh request block, an address space and an
// instruction address, and hand the processor to it.  Both arms are here:
// the synchronous one, a call in the caller's own task, and the
// asynchronous one, which builds a whole new task for the module.
// Everything after the choice is common to both.
bool As36ControlStorageProcessor::performTransfer(SvcRequest& req, const std::string& call, int pb, int entryPoint)
{
    constexpr uint8_t kKeepCallersBlock = 0x21;   // Q bits 2 and 7 together
    constexpr uint8_t kAsynchronousBit = 0x20;    // Q bit 2

    // When pb+52 bit 0x10 (RESIDENT) is set the 3-byte value at pb+48..50 is
    // the module's byte address DIRECTLY: a resident module placed by SVC 52
    // into a system-queue-space load area is not page aligned and cannot be
    // expressed as a load page.
    bool residentInPlace = (ProgramBlock::attribute(m_, pb) & kAttributeResident) != 0;
    int moduleAt = residentInPlace ? m_.readAddr24(pb + ProgramBlock::kOffSector) : moduleBytes(pb);

    bool asynchronous = (req.q & kAsynchronousBit) != 0;
    int taskBlock = req.taskBlock;
    int units = requestBlockUnits(pb, req.requestBlock);
    int rb;

    if (asynchronous) {
        // The task block, the return ACE and the request block are allocated
        // as ONE chunk, built, and the NEW task is relinked and made current.
        taskBlock = attachNewTask(pb, req.taskBlock, req.requestBlock, req.q, call, rb);
        if (taskBlock == 0)
            return refuse("{}: task allocation could not attach a task for the asynchronous transfer to program block "
                          "{:04X}",
                          call, pb);
    } else {
        // The size is in 16-byte units and pb+63 is a floor rather than the
        // answer.
        rb = heap_.allocate(units * GuestHeap::kGranularity, call + " request block");
        if (rb == 0) {
            return refuse("{}: the request-block assign could not assign a {}-byte request block ({} units) for program "
                          "block {:04X} - {}",
                          call, units * 16, units, pb,
                          heap_.lastRefusal().empty() ? std::string("no reason recorded") : heap_.lastRefusal());
        }

        for (int i = 0; i < units * GuestHeap::kGranularity; i++) m_.writeByte(rb + i, 0);

        m_.writeHalf(rb, GuestLowStorage::kEyeRequestBlock);
        m_.writeByte(rb + RequestBlock::kOffLengthUnits, static_cast<uint8_t>(units));
        m_.writeAddr24(rb + RequestBlock::kOffProgramBlock, pb);
        m_.writeAddr24(rb + RequestBlock::kOffSentinel, 0xFFFFFF);

        // The new block chains to the CALLER's: a transfer pushes a frame
        // and this is the link SVC 11 returns along.
        m_.writeAddr24(rb + RequestBlock::kOffPrevious, req.requestBlock);

        // A synchronous transfer with no return replaces the caller's
        // program, rather than making an ordinary call frame.  Its program
        // request area therefore survives the replacement.  This is the
        // pb+63-sized area following the 64-byte supervisor portion of the
        // request block; map entries begin after it and are copied separately
        // by the common area copy below.  Copy only the common part when the two
        // programs request different-sized areas, leaving any larger callee
        // tail zero.
        if ((req.q & kKeepCallersBlock) == 0 && req.requestBlock != 0) {
            int callerPb = m_.readAddr24(req.requestBlock + RequestBlock::kOffProgramBlock);
            int callerUnits = callerPb == 0 ? 0 : m_.readByte(callerPb + ProgramBlock::kOffRequestBlockUnits);
            int calleeUnits = m_.readByte(pb + ProgramBlock::kOffRequestBlockUnits);
            int bytes = std::min(callerUnits, calleeUnits) * GuestHeap::kGranularity;
            for (int i = 0; i < bytes; i++)
                m_.writeByte(rb + RequestBlock::kOffMapTableBase + i,
                             m_.readByte(req.requestBlock + RequestBlock::kOffMapTableBase + i));
            trace_.csp("{}: no-return transfer carried {} byte(s) of program request area from rb {:06X} to rb {:06X}",
                       call, bytes, req.requestBlock, rb);
        }
    }

    // The callee's instruction-fetch and direct-operand prefixes both come
    // from pb+56 bit 0x80: the module's own header byte says whether it runs
    // translated.
    uint8_t prefix = static_cast<uint8_t>(ProgramBlock::mode(m_, pb) & machine::MspRegisters::kPactTranslate);
    m_.writeByte(rb + RequestBlock::kOffPiar, prefix);
    m_.writeByte(rb + RequestBlock::kOffPdir, prefix);

    // ... and bits 0x81 of the mode byte are cleared.  Bit 0 clear is
    // privileged.
    m_.writeByte(rb + RequestBlock::kOffPrivilege, static_cast<uint8_t>(m_.readByte(rb + RequestBlock::kOffPrivilege) & ~0x81));

    int target = resolveEntryPoint(moduleAt, entryPoint);

    // The entry point table is not always consulted: a zero entry point
    // number, or a module header whose +10..11 table offset is zero, enters
    // the module at its own load address.
    int tableOffset = m_.readHalf(moduleAt + kEntryPointTableOffset);
    if (entryPoint == 0 || tableOffset == 0) {
        target = residentInPlace ? moduleAt : ProgramBlock::moduleAddress(m_, pb);
        trace_.csp("{}: entry point {} with table offset {:04X} - transfer activation skips the lookup and enters the "
                   "module at its load address {:04X}",
                   call, entryPoint, tableOffset, target);
    }

    m_.writeHalf(rb + RequestBlock::kOffIar, static_cast<uint16_t>(target));

    // The callee INHERITS the caller's index registers and work registers:
    // the fresh request block is the callee's register save area and was
    // cleared, so without this the reload would hand the module zeros.  The
    // machine relocates the pair for the callee's addressing; that
    // relocation is NOT modelled, only the propagation, which is correct
    // wherever caller and callee address the same storage the same way.
    m_.writeByte(rb + RequestBlock::kOffXr1High, m_.msp.pactXr1);
    m_.writeHalf(rb + RequestBlock::kOffXr1Low, m_.msp.xr1);
    m_.writeByte(rb + RequestBlock::kOffXr2High, m_.msp.pactXr2);
    m_.writeHalf(rb + RequestBlock::kOffXr2Low, m_.msp.xr2);
    for (int n = 4; n <= 7; n++) RequestBlock::writeWr(m_, rb, n, m_.msp.wr[n]);
    trace_.csp("{}: the callee inherits XR1 {:02X}{:04X}, XR2 {:02X}{:04X}, and WR4..WR7 {:04X}/{:04X}/{:04X}/{:04X} "
               "(the SVC 2F map routine's register relocation; its 2 KB relocation is passed verbatim - faithful where caller and callee "
               "address the same storage the same way, which is every reached transfer)",
               call, m_.msp.pactXr1, m_.msp.xr1, m_.msp.pactXr2, m_.msp.xr2, m_.msp.wr[4], m_.msp.wr[5], m_.msp.wr[6],
               m_.msp.wr[7]);

    // On a call in the caller's own task the callee also inherits the ARR
    // and the PSR.  The request-block build does not build the new block
    // from zeros: it COPIES the caller's current request block into it (a
    // memcpy of the new length x 16) and only then writes the fields a new
    // frame owns.  Neither the request-block build nor transfer activation
    // writes rb+23 or rb+30, so the callee starts with
    // the caller's PSR and ARR - the ARR still holding the address after the
    // caller's last branch.  R3 SSP relies on it: #IANZ, entered by SVC 10
    // from #IAN4+22BB, saves the ARR on its stack and branches back to it
    // (#IANZ+0028..+0046).
    if (!asynchronous) {
        m_.writeByte(rb + RequestBlock::kOffPsr, m_.msp.psr());
        m_.writeHalf(rb + RequestBlock::kOffArr, m_.msp.arr);
        trace_.csp("{}: the callee inherits ARR {:04X} and PSR {:02X} (the request-block build copies the caller's "
                   "request block)",
                   call, m_.msp.arr, m_.msp.psr());
    }

    // Relink the task and make both blocks current.  The relink has to come
    // BEFORE the register build, which reaches the new request block through
    // tb+65 and the program block through rb+41.  On the asynchronous arm
    // the attach has already done both into the NEW task block.
    m_.writeAddr24(taskBlock + TaskBlock::kOffRequestBlock, rb);
    repointSavedContext(currentTaskBlock_, rb, call);
    saveTaskWorkBase(taskBlock, call);

    // The new block gets its OWN ATR file, which is what makes the caller's
    // survive the call.
    createTranslationFile(rb, call);

    // The register build's argument is the task block the transfer is now
    // working in: the LOCAL taskBlock, which differs from the request's
    // exactly when the transfer forked a task.
    buildTranslationRegisters(taskBlock);

    // Every callee whose mode is not A0-class gets the incoming request
    // block's map table copied into the fresh block, with every mapped
    // object pinned.  The request-block sizing reserves exactly this room.
    bool inheritedMap = copyCallerAddressability(req.requestBlock, rb, pb, call);

    // When the load-member header carries a non-zero MAP-list offset at
    // +12, the list embedded in the module is applied as part of every
    // transfer.
    int transferMapOffset = m_.readHalf(moduleAt + 12);
    if (transferMapOffset != 0) {
        SvcRequest transferMap;
        transferMap.r = 0x2F;
        transferMap.q = 0;
        transferMap.requestBlock = rb;
        transferMap.taskBlock = taskBlock;
        if (!mapParameterListCore(transferMap, rb, pb, moduleAt + transferMapOffset, call + " transfer MAP"))
            return refuse("{}: the callee's header MAP list at {:04X}+{:04X} was refused, so transfer activation cannot "
                          "complete the transfer (this is NOT a missing SVC variant - see the reason above)",
                          call, moduleAt, transferMapOffset);
    } else if (inheritedMap) {
        // The final register rebuild is conditional on either the copy or
        // the header MAP having changed addressability.
        buildTranslationRegisters(taskBlock);
    }

    // The task is no longer mid-transfer.
    m_.writeAddr24(taskBlock + kTbTransferInterlock, 0);

    // With neither Q bit 2 (asynchronous) nor Q bit 7 (return control to
    // the requesting program) set the transfer is a jump, not a call, and
    // the caller's frame is discarded here.
    if ((req.q & kKeepCallersBlock) == 0)
        freeChainedRequestBlock(rb + RequestBlock::kOffPrevious, req.taskBlock, call,
                                "the caller's frame is discarded, Q bits 2 and 7 both off");

    if (asynchronous) {
        // The processor does NOT go to the new task: the attach left it
        // waiting on TB_STAT2 bit 0x40 with no place on the ready list, so
        // the dispatcher selects somebody else, and the caller is the
        // obvious somebody.  This emulator's dispatcher runs only when
        // asked, so the asynchronous arm asks.
        redispatch_ = true;
        pendingAsyncChildren_.push_back(taskBlock);
        trace_.csp("{}: ASYNCHRONOUS transfer - task {:04X} built, entry {:04X}; waiting on TB_STAT2 40 until the "
                   "deferred program load posts it",
                   call, taskBlock, target);

        // Console sign-on phase ordering: an asynchronous transfer into the
        // phase-2 job entry module attaches the job task whose copy of the
        // console unit block's job pointer must see phase 1's link; the
        // dispatcher orders its continuation after it.
        auto entryMember = memberByProgramBlock_.find(pb);
        if (entryMember != memberByProgramBlock_.end() && entryMember->second.extentSector == kSvatJobEntryExtent) {
            phase2SvatJobTask_ = taskBlock;
            phase2SvatDispatched_ = false;
        }
    } else {
        m_.msp.iar = static_cast<uint16_t>(target);
        m_.msp.pactIar = prefix;
        m_.msp.pactDir = prefix;
        // XR1 and XR2 address through their own prefixes at rb+9 and rb+11,
        // which a freshly zeroed request block leaves untranslated: indexed
        // operands run real until something sets them.
        m_.msp.pactXr1 = m_.readByte(rb + RequestBlock::kOffXr1High);
        m_.msp.pactXr2 = m_.readByte(rb + RequestBlock::kOffXr2High);
    }

    // The active member for any task is read live from its request block
    // stack; this only annotates the transfer trace with the member entered.
    auto active = memberByProgramBlock_.find(pb);
    bool activeFound = active != memberByProgramBlock_.end();
    std::string activeDesc =
        activeFound ? fmt::format(", member {} (extent {})", active->second.name, active->second.extentSector) : std::string();

    trace_.csp("{}: transferred to {:04X} - module at {:04X}, program block {:04X}, task block {:04X}{}, request block "
               "{:04X} ({} units), prefix {:02X} ({}), returns to {:04X}",
               call, target, moduleAt, pb, taskBlock, activeDesc, rb, units, prefix, prefix == 0 ? "real" : "translated",
               m_.readAddr24(rb + RequestBlock::kOffPrevious));

    // Read-only: record the terminal-unit-block builder's replacement/clone
    // decision at every entry, since its configuration record only exists
    // during IPL and cannot be recovered after the fact.
    if (activeFound && active->second.name == "SVTUB") traceSvtubCloneGate(m_.msp.xr1, m_.msp.xr2);

    // The reference's forced display-write probe (SignonWddqWrite) is an
    // experiment that is off by default and is not ported.
    return true;
}

// ---- the request block stack -----------------------------------------------------

// The one primitive all three request-block releases go through: read the
// 3-byte pointer at p+3, unlink the block it names by storing THAT block's
// own +3..5 back into the field, and free it for rb+2 sixteen-byte units.
void As36ControlStorageProcessor::freeChainedRequestBlock(int pointerField, const std::string& call, const std::string& why)
{
    freeChainedRequestBlock(pointerField, 0, call, why);
}

void As36ControlStorageProcessor::freeChainedRequestBlock(int pointerField, int, const std::string& call,
                                                          const std::string& why)
{
    int rb = m_.readAddr24(pointerField);
    if (rb == 0) {
        trace_.csp("{}: nothing to free at {:04X} ({})", call, pointerField, why);
        return;
    }

    int deadPb = m_.readAddr24(rb + RequestBlock::kOffProgramBlock);
    int next = m_.readAddr24(rb + RequestBlock::kOffPrevious);
    m_.writeAddr24(pointerField, next);

    releaseRequestMappedBlocks(rb, deadPb, call);

    // Before the free: the block's ATR file goes back on the free list and
    // its ownership word is cleared.
    releaseTranslationFile(rb, call);

    int bytes = m_.readByte(rb + RequestBlock::kOffLengthUnits) * GuestHeap::kGranularity;
    trace_.csp("{}: request block {:04X} unlinked from {:04X} (now {:04X}) and freed, {} bytes - {}", call, rb, pointerField,
               next, bytes, why);

    // The IPL's own request block is not an allocation; freeing it would
    // corrupt the allocator's accounting rather than reclaim anything.
    if (heap_.contains(rb) && bytes > 0)
        heap_.free(rb, bytes);
    else
        trace_.csp("{}: {:04X} is outside the supervisor's pool - not returned to it (this is where IPL put the initial "
                   "pair)",
                   call, rb);

    // Drop the use-count reference the transfer took for this frame; the
    // shared-module decision and the deletion belong to the release.
    if (deadPb != 0 && heap_.contains(deadPb) && m_.readHalf(deadPb) == GuestLowStorage::kEyeProgramBlock)
        deactivateControlBlock(deadPb, call);
}

// The termination routine frees the task block itself: 160 bytes, the task
// block's share of the one composite allocation.  MEASURED DEAD END on
// this host, kept as a record and not wired in: the machine keeps the
// terminating task block in a native register across the free, while this
// emulator re-reads it from guest storage after termination returns, so a
// reused allocation overwrites it under a live task.
void As36ControlStorageProcessor::freeTerminatedTaskBlock(int tb, const std::string& call)
{
    if (!heap_.contains(tb)) {
        trace_.csp("{}: task block {:04X} is outside the system queue space - IPL's own task block is not an assignment "
                   "and the storage free would abort on it",
                   call, tb);
        return;
    }
    heap_.free(tb, kTaskBlockBytes, call + " terminated task block");
    trace_.csp("{}: task block {:04X} freed, {} bytes - task termination", call, tb, kTaskBlockBytes);
}

// The termination routine's repeated frame releases, restricted to the
// independently allocated state this emulator can safely return.  The
// request block bytes themselves are part of the one composite task
// allocation and remain as the documented bounded leak.
int As36ControlStorageProcessor::releaseTerminatingTaskProgramState(int tb, const std::string& call)
{
    int rb = m_.readAddr24(tb + TaskBlock::kOffRequestBlock);
    int released = releaseRequestChainProgramState(rb, call);
    m_.writeAddr24(tb + TaskBlock::kOffRequestBlock, 0);
    trace_.csp("{}: task termination released translation/program state for {} request block(s) on task {:04X}; "
               "retained their composite task allocation bytes",
               call, released, tb);
    return released;
}

// Release the independently owned state referenced by a request block
// chain while retaining the block bytes.  Clearing rb+41 afterwards
// prevents a later walk from treating a reused program block address as
// another live reference.
int As36ControlStorageProcessor::releaseRequestChainProgramState(int rb, const std::string& call)
{
    int released = 0;
    for (int guard = 0; rb != 0 && guard < 256; guard++) {
        int next = m_.readAddr24(rb + RequestBlock::kOffPrevious);
        int pb = m_.readAddr24(rb + RequestBlock::kOffProgramBlock);
        releaseRequestMappedBlocks(rb, pb, call);
        releaseTranslationFile(rb, call);
        if (pb != 0 && heap_.contains(pb) && m_.readHalf(pb) == GuestLowStorage::kEyeProgramBlock)
            deactivateControlBlock(pb, call);
        m_.writeAddr24(rb + RequestBlock::kOffProgramBlock, 0);
        released++;
        rb = next;
    }
    return released;
}

// The first half of the frame release: rb+40 is the map entry count, the
// table begins at rb+64+pb[63]*16, and each eight-byte entry's +5..7 block
// address receives one release unless it is the FFFFFF sentinel.  The final
// program block deactivation is left to the caller.
void As36ControlStorageProcessor::releaseRequestMappedBlocks(int rb, int pb, const std::string& call)
{
    int count = m_.readByte(rb + RequestBlock::kOffMapEntryCount);
    if (count == 0 || pb == 0 || !heap_.contains(pb) || m_.readHalf(pb) != GuestLowStorage::kEyeProgramBlock) return;

    int table = MapTable::base(m_, rb, pb);
    int released = 0;
    for (int i = 0; i < count; i++) {
        int block = m_.readAddr24(table + i * MapTable::kEntryBytes + MapTable::kOffBlock);
        if (block == 0xFFFFFF) continue;
        if (!heap_.contains(block)) {
            trace_.csp("{}: mapped-block release: map entry {} in rb {:04X} names out-of-pool block {:06X}; not "
                       "deactivated",
                       call, i, rb, block);
            continue;
        }
        uint16_t eye = m_.readHalf(block);
        if (eye != GuestLowStorage::kEyeProgramBlock && eye != GuestLowStorage::kEyeSystemBlock) {
            trace_.csp("{}: mapped-block release: map entry {} in rb {:04X} names block {:06X} with eyecatcher {:04X}; "
                       "not deactivated",
                       call, i, rb, block, eye);
            continue;
        }
        deactivateControlBlock(block, call + " mapped block");
        released++;
    }
    if (released != 0)
        trace_.csp("{}: mapped-block release: released {} mapped control-block reference(s) from rb {:04X}", call,
                   released, rb);
}

// The termination routine's task-workspace loop: the queue head is the
// three-byte field ending at tb+43.  An unused block is deleted; a
// referenced block has its pin bit cleared, is detached, and has its owner
// cleared.  Repeated because the dequeue rewrites tb+41.
int As36ControlStorageProcessor::releaseTaskWorkSpaces(int tb, const std::string& call)
{
    int headField = tb + ControlBlock::kTaskWorkSpaceChain - 2;
    int released = 0;
    for (int guard = 0; guard < 4096; guard++) {
        int block = m_.readAddr24(headField);
        if (block == 0) break;
        if (!heap_.contains(block) || m_.readHalf(block) != GuestLowStorage::kEyeSystemBlock) {
            trace_.csp("{}: task termination workspace cleanup stops at malformed tb+41 head {:06X}", call, block);
            break;
        }

        uint8_t references = m_.readByte(block + ControlBlock::kOffUseCount);
        if (references == 0) {
            trace_.csp("{}: task termination deletes unused task workspace {:06X}", call, block);
            deleteControlBlock(block, call);
        } else {
            uint8_t flags = m_.readByte(block + StorageBlock::kOffFlags);
            m_.writeByte(block + StorageBlock::kOffFlags, static_cast<uint8_t>(flags & ~ControlBlock::kFlagPinned));
            dequeueControlBlock(block, call);
            m_.writeAddr24(block + ProgramBlock::kOffOwningTask, 0);
            trace_.csp("{}: task termination detaches referenced task workspace {:06X} (+27={})", call, block,
                       references);
        }
        released++;
    }
    trace_.csp("{}: task termination released/detached {} task workspace(s); tb+41..43={:06X}", call, released,
               m_.readAddr24(headField));
    return released;
}

// Make a terminal task invisible to every task-directory view: queue 39
// (chain 27), queue 40 (chain 35), and the created-task chain rooted at the
// IPL task's +29..31.  The last one is not a scheduler queue, but SSP walks
// it while entering restricted procedures such as CNFIGSSP option 12 and
// rejects an element which has already disappeared from queue 39.  Retaining
// a terminated task's composite allocation therefore must not retain its
// link on this live directory.
void As36ControlStorageProcessor::retireTerminatingTaskFromScheduler(int tb, const std::string& call)
{
    constexpr uint8_t kDequeueSystem = 0x60;
    bool wasOnTaskQueue =
        queueOperation(GuestLowStorage::queueHeader(kTaskPriorityQueue), tb, TaskBlock::kChainLastQueue39, kDequeueSystem);
    bool wasOnReadyQueue =
        queueOperation(GuestLowStorage::queueHeader(kTaskReadyQueue), tb, TaskBlock::kChainLastQueue40, kDequeueSystem);
    bool wasOnCreatedTaskChain =
        queueOperation(GuestLowStorage::kTaskBlock + kTbChildChainLast - 2, tb, kTbChildChainLast, kDequeueSystem);
    trace_.csp("{}: task termination scheduling retirement removed task {:04X} from queue 39={}, queue 40={}, "
               "created-task chain={} (the system dequeue and the task-directory unlink before the storage free)",
               call, tb, wasOnTaskQueue ? "True" : "False", wasOnReadyQueue ? "True" : "False",
               wasOnCreatedTaskChain ? "True" : "False");
}

// Remove the dying task's timer and termination-I/O registrations: queue 54
// with the task field ending at element+7 and the chain at +11 (the
// timer-queue purge), then queues 32, 30 and 29 with the task field ending
// at +21 and the chain at +4 (the I/O-queue purge).  The I/O-queue purge
// purges only elements whose +28 bit 80 is set (it keeps that bit and skips the element
// when the result is not greater than zero); the others stay queued.
int As36ControlStorageProcessor::releaseTaskTerminationIoQueues(int tb, const std::string& call)
{
    int released = 0;
    released += releaseTaskQueueMatches(kTimerQueue, tb, 7, 11, false, "timer-queue purge", call);
    for (uint8_t q : {static_cast<uint8_t>(32), static_cast<uint8_t>(30), static_cast<uint8_t>(29)})
        released += releaseTaskQueueMatches(q, tb, 21, 4, true, "I/O-queue purge", call);

    // Retained workstation and printer requests have left the guest system
    // queues but are still owned by the device controller.  They must not
    // outlive their task: a later response would otherwise post through a
    // freed ACE and could corrupt a newly assigned queue-space cell.
    const int queuedReleased = released;
    int retainedReleased = 0;
    for (auto it = pendingDeviceAces_.begin(); it != pendingDeviceAces_.end();) {
        int iob = it->first, ace = it->second;
        if (m_.readAddr24(ace + ActionControlElement::kOffTaskBlock) != tb) {
            ++it;
            continue;
        }
        devices_.cancelPendingOperation(iob);
        aces_.release(ace);
        it = pendingDeviceAces_.erase(it);
        retainedReleased++;
    }
    deferredWsInput_.erase(tb);
    released += retainedReleased;
    trace_.csp("{}: task termination timer/I-O queue cleanup removed {} element(s) for task {:04X} from "
               "Q54/Q32/Q30/Q29 and {} retained device operation(s) (the timer-queue and I/O-queue purges)",
               call, queuedReleased, tb, retainedReleased);
    return released;
}

int As36ControlStorageProcessor::releaseTaskQueueMatches(uint8_t queue, int tb, int keyLastByte, int chainLastByte,
                                                         bool honorRetainFlag, const std::string& routine,
                                                         const std::string& call)
{
    int header = GuestLowStorage::queueHeader(queue);
    int at = m_.readAddr24(header);
    int steps = 0, released = 0;
    while (at != 0) {
        if (!chainStepValid(at, steps++, header)) break;
        int next = m_.readAddr24(at + chainLastByte - 2);
        bool matches = m_.readAddr24(at + keyLastByte - 2) == tb;
        bool retained = honorRetainFlag && (m_.readByte(at + ActionControlElement::kOffFlags) & 0x80) == 0;
        if (matches && !retained && queue == kTimerQueue) {
            // The timer-queue purge: the timer delete, then a 16-byte storage
            // free when +3 is zero.
            trace_.csp("{}: task termination: {} dequeued task {:04X} element {:06X} from queue {} (key +{}, chain +{})",
                       call, routine, tb, at, queue, keyLastByte, chainLastByte);
            releaseTimerEntryAtTaskEnd(at, call + ": task termination timer-queue purge");
            released++;
        } else if (matches && !retained) {
            // The I/O-queue purge: an element whose event control mask is a
            // timer entry ('TQ' at ace+13..15) takes the entry off queue 54
            // first, so the timer cannot outlive the task.
            const int ecm = m_.readAddr24(at + ActionControlElement::kOffXr1);
            if (ecm > 0 && ecm + kTimerEntryBytes <= m_.backingBytes() && m_.readHalf(ecm) == kTimerEntryEyecatcher)
                releaseTimerEntryAtTaskEnd(ecm,
                                           fmt::format("{}: task termination: {} task {:04X} element {:06X}", call,
                                                       routine, tb, at));
            bool dequeued = queueOperation(header, at, chainLastByte, 0x20);
            trace_.csp("{}: task termination: {} {} task {:04X} element {:06X} from queue {} (key +{}, chain +{})", call,
                       routine, dequeued ? "dequeued" : "could not dequeue", tb, at, queue, keyLastByte,
                       chainLastByte);
            if (dequeued) {
                releaseQueueSpaceElement(at);
                released++;
            }
        } else if (matches) {
            trace_.csp("{}: task termination: {} retains task {:04X} element {:06X} on queue {}: element+28 bit 80 is "
                       "clear",
                       call, routine, tb, at, queue);
        }
        at = next;
    }
    return released;
}

// Recompute the task's scratch base, tb+69..71, and publish it in queue
// header 38: walk the request block chain from tb+65..67 back through
// rb+3..5 and take the FIRST block whose program block asks for scratch
// space (pb+63); the answer is that block's address + 64.  Zero when no
// block on the chain asks for any.
void As36ControlStorageProcessor::saveTaskWorkBase(int taskBlock, const std::string& call)
{
    int rb = m_.readAddr24(taskBlock + TaskBlock::kOffRequestBlock);
    int firstRb = rb;
    int found = 0;
    std::string inspected;
    for (int guard = 0; rb != 0 && guard < 64; guard++) {
        int pb = m_.readAddr24(rb + RequestBlock::kOffProgramBlock);
        uint8_t units = pb == 0 ? static_cast<uint8_t>(0) : m_.readByte(pb + ProgramBlock::kOffRequestBlockUnits);
        if (!inspected.empty()) inspected += "; ";
        inspected += fmt::format("rb {:06X} -> pb {:06X} scratch {:02X}", rb, pb, units);
        if (pb != 0 && units != 0) {
            found = rb + 64;
            break;
        }
        rb = m_.readAddr24(rb + RequestBlock::kOffPrevious);
    }
    m_.writeAddr24(taskBlock + TaskBlock::kOffWorkBase, found);
    m_.writeAddr24(GuestLowStorage::queueHeader(kTaskWorkBaseQueue), found);
    trace_.csp("{}: task work base tb+69..71 = {:06X}, queue header {} (the work-base save)", call, found,
               kTaskWorkBaseQueue);
    if (firstRb != 0 && found == 0)
        trace_.csp("{}: the work-base save found no scratch-bearing frame: {}", call, inspected);
}

// ---- SVC 11 ----------------------------------------------------------------------

// Main Storage Exit: "returns control to the caller of a routine ... at the
// next sequential instruction following the transfer supervisor call".  The
// exiting block's rb+3..5 names the frame to return to; zero means the
// block is a task's ROOT frame and the task terminates.
bool As36ControlStorageProcessor::mainStorageExit(SvcRequest& req)
{
    int prev = m_.readAddr24(req.requestBlock + RequestBlock::kOffPrevious);
    if (prev == 0) return terminateTaskRoot(req);

    freeChainedRequestBlock(req.taskBlock + TaskBlock::kOffRequestBlock, "SVC 11",
                            "the request-block free, the exiting routine's own frame");
    repointSavedContext(currentTaskBlock_, prev, "SVC 11");

    // The caller's registers are RESTORED by repointing its own ATR file;
    // there is nothing to rebuild unless the block is not fully ready or
    // rb+44 bit 0x40 says so.
    selectTranslationFile(prev, "SVC 11");

    int pb = m_.readAddr24(prev + RequestBlock::kOffProgramBlock);
    if (!reacquireSystemTransient(prev, "SVC 11", "caller")) return false;
    uint8_t stale = m_.readByte(prev + RequestBlock::kOffAtrStale);
    bool ready = pb != 0 && ProgramBlock::pageCount(m_, pb) == ProgramBlock::pagesReady(m_, pb);
    if (pb != 0) {
        if (ready && (stale & kAtrStaleFlag) == 0) {
            trace_.csp("SVC 11: program exit skips the ATR-file rebuild - program block {:04X} is ready and rb+44 bit 40 "
                       "is clear, and the caller's own ATR file was never touched",
                       pb);
        } else {
            m_.writeByte(prev + RequestBlock::kOffAtrStale, static_cast<uint8_t>(stale & ~kAtrStaleFlag));
            buildTranslationRegisters(req.taskBlock);
        }
    }

    trace_.csp("SVC 11: returned to request block {:04X}, program block {:04X}, {:04X} with prefix {:02X}", prev, pb,
               m_.readHalf(prev + RequestBlock::kOffIar), m_.readByte(prev + RequestBlock::kOffPiar));

    // The callee's transfer set queue header 38 to ITS scratch base; the
    // resumed caller re-derives its continuation through it, so it is
    // republished as the caller's.
    saveTaskWorkBase(req.taskBlock, "SVC 11 program exit");
    return true;
}

// Task termination's termination exit.  A task whose tb+40 bit
// 0x01 is on has a 45-byte exit block at tb+61..63.  When the block's +14
// bit 0x80 is on, termination is suspended: the task's registers are saved in
// the block and the task transfers, as SVC 10 with Q=01 would, to the transfer
// entry at block+2, with XR1 the block and XR2 the task block.  The exit
// program disarms the block and ends the task again; this second pass finds
// the block disarmed, gives it back and ends the task in the ordinary way.
// SSP's pass-through program #WPTS arms #WPAS so, which takes the display out
// of the pass-through state (TU+7E bit 0x01 among it) however the session
// ends.
As36ControlStorageProcessor::TerminationExit As36ControlStorageProcessor::takeTerminationExit(const SvcRequest& req, int tb,
                                                                                             int rb)
{
    using Exit = TerminationExitBlock;
    uint8_t exitFlags = m_.readByte(tb + TaskBlock::kOffExitFlags);
    int block = m_.readAddr24(tb + TaskBlock::kOffExitBlock);
    if ((exitFlags & TaskBlock::kExitBlockPresent) == 0 || block == 0 || rb == 0) return TerminationExit::None;

    uint8_t status = m_.readByte(tb + TaskBlock::kOffStatus);
    uint8_t flags = m_.readByte(block + Exit::kOffFlags);
    bool armed = (flags & Exit::kArmed) != 0;
    bool eligible = (exitFlags & TaskBlock::kExitOnlyOnAbnormal) == 0 ||
                    (status & TaskBlock::kStatusAbnormalTermination) != 0;

    if (!armed || !eligible) {
        // The exit is not taken.  The cleanup arm also gives the
        // block back, moving its MIC to tb+62 where the block address was.
        m_.writeByte(block + Exit::kOffFlags, static_cast<uint8_t>(flags & ~Exit::kActive));
        if ((status & TaskBlock::kStatusTerminationScanEligible) != 0) {
            uint16_t mic = m_.readHalf(block + Exit::kOffMic);
            m_.writeByte(tb + TaskBlock::kOffExitFlags, static_cast<uint8_t>(exitFlags & ~TaskBlock::kExitBlockPresent));
            m_.writeHalf(tb + TaskBlock::kOffMic, mic);
            heap_.free(block, GuestHeap::roundedSize(Exit::kBytes), "task termination exit block");
            trace_.csp("task termination: task {:04X} exit block {:06X} is {} - cleared +14 bit 02, tb+40 bit 01, MIC "
                       "{:04X} to tb+62, and freed the block",
                       tb, block, armed ? "armed only for abnormal termination" : "not armed", mic);
        } else {
            trace_.csp("task termination: task {:04X} exit block {:06X} is not taken; +14 bit 02 cleared, tb+32 bit 40 "
                       "is off so the block stays",
                       tb, block);
        }
        return TerminationExit::None;
    }

    if ((flags & Exit::kActive) != 0) {
        // The exit program ended without disarming its block.  Task
        // termination raises code 235 here: the invalid-request abend in an
        // abnormally ending task, the program manager otherwise.  Neither is
        // modelled.
        m_.writeByte(block + Exit::kOffFlags, static_cast<uint8_t>(flags & ~(Exit::kArmed | Exit::kActive)));
        refuse("task termination: task {:04X} ended again inside its termination exit (block {:06X} +14 = {:02X}); "
               "task termination raises code 235 through {}, which is not modelled",
               tb, block, flags,
               (status & TaskBlock::kStatusAbnormalTermination) != 0 ? "the invalid-request abend" : "the program manager");
        return TerminationExit::Refused;
    }

    // The copy of tb+40 the block keeps.
    uint8_t savedExitFlags = exitFlags;
    if ((exitFlags & 0x20) != 0) {
        savedExitFlags |= 0x10;
    } else {
        if ((exitFlags & 0x40) != 0) savedExitFlags |= 0x08;
        if ((status & TaskBlock::kStatusAbnormalTermination) != 0)
            savedExitFlags = static_cast<uint8_t>((savedExitFlags & ~0x08) | 0x10);
    }

    // Termination is no longer active, and the block
    // records two status bits and that its exit is running.
    m_.writeByte(tb + TaskBlock::kOffTerminationState,
                 static_cast<uint8_t>(m_.readByte(tb + TaskBlock::kOffTerminationState) & ~TaskBlock::kTerminationActive));
    uint8_t newFlags = static_cast<uint8_t>(flags & ~Exit::kStatusBits);
    if ((status & 0x02) != 0) newFlags |= 0x20;
    if ((status & 0x01) != 0) newFlags |= 0x10;
    m_.writeByte(block + Exit::kOffExitFlags, savedExitFlags);
    m_.writeByte(block + Exit::kOffFlags, static_cast<uint8_t>(newFlags | Exit::kActive));
    m_.writeByte(block + Exit::kOffTaskByte10, m_.readByte(tb + 10));

    // The PSR becomes 04, and the interrupted registers
    // are saved in the block.
    m_.writeByte(rb + RequestBlock::kOffPsr, 0x04);
    m_.writeHalf(block + Exit::kOffArr, m_.readHalf(rb + RequestBlock::kOffArr));
    m_.writeByte(block + Exit::kOffIar, m_.readByte(rb + RequestBlock::kOffPiar));
    m_.writeHalf(block + Exit::kOffIar + 1, m_.readHalf(rb + RequestBlock::kOffIar));
    m_.writeByte(block + Exit::kOffPrivilege, m_.readByte(rb + RequestBlock::kOffPrivilege));
    m_.writeByte(block + Exit::kOffPsr, m_.readByte(rb + RequestBlock::kOffPsr));
    m_.writeByte(block + Exit::kOffXr1, m_.readByte(rb + RequestBlock::kOffXr1High));
    m_.writeHalf(block + Exit::kOffXr1 + 1, m_.readHalf(rb + RequestBlock::kOffXr1Low));
    m_.writeByte(block + Exit::kOffXr2, m_.readByte(rb + RequestBlock::kOffXr2High));
    m_.writeHalf(block + Exit::kOffXr2 + 1, m_.readHalf(rb + RequestBlock::kOffXr2Low));

    // XR1 addresses the block and XR2 the task block.
    m_.writeByte(rb + RequestBlock::kOffXr1High, static_cast<uint8_t>(block >> 16));
    m_.writeHalf(rb + RequestBlock::kOffXr1Low, static_cast<uint16_t>(block));
    m_.writeByte(rb + RequestBlock::kOffXr2High, static_cast<uint8_t>(tb >> 16));
    m_.writeHalf(rb + RequestBlock::kOffXr2Low, static_cast<uint16_t>(tb));
    // The request-block build builds the callee's frame from this one; the
    // live registers the transfer hands on are loaded from it.
    if (!enterSavedContext(tb, rb, "task termination exit")) return TerminationExit::Refused;

    trace_.csp("task termination: task {:04X} takes its termination exit - block {:06X} +14 {:02X} -> {:02X}, +26 = "
               "{:02X}; XR1 = block, XR2 = task block, and the transfer entry transfers through the entry at block+2 "
               "with R=10 Q=01",
               tb, block, flags, m_.readByte(block + Exit::kOffFlags), savedExitFlags);

    // Task termination stores R=10 Q=01 for the transfer entry; entry point 0.
    SvcRequest exit = req;
    exit.r = 0x10;
    exit.q = 0x01;
    exit.requestBlock = rb;
    exit.taskBlock = tb;
    return transferControl(exit, "task termination exit", block + Exit::kOffEntry, 0) ? TerminationExit::Transferred
                                                                                     : TerminationExit::Refused;
}

// The task-root arm the exit reaches when the exiting request block is a
// task's root: post the "return control to the requesting program" element
// to the task named at ace+19, run the cleanup the status byte selects, and
// continue in the TERMINATING task through transfer slot 4.
bool As36ControlStorageProcessor::terminateTaskRoot(SvcRequest& req)
{
    int tb = req.taskBlock;
    int terminatingRb = m_.readAddr24(tb + TaskBlock::kOffRequestBlock);
    int terminatingPb = terminatingRb == 0 ? 0 : m_.readAddr24(terminatingRb + RequestBlock::kOffProgramBlock);
    auto terminatingMember = memberByProgramBlock_.find(terminatingPb);
    std::string terminatingIdentity =
        terminatingMember != memberByProgramBlock_.end()
            ? fmt::format("{} extent {}", terminatingMember->second.name, terminatingMember->second.extentSector)
            : std::string("unattributed");

    trace_.csp("SVC 11: task termination entry task {:04X}, rb {:06X}, pb {:06X} ({}): +24={:02X} +32={:02X} "
               "+40={:02X} +48={:02X} +52/+60={:02X}/{:02X} MIC={:04X} +130/+150={:04X}/{:04X}",
               tb, terminatingRb, terminatingPb, terminatingIdentity, m_.readByte(tb + TaskBlock::kOffTerminationState),
               m_.readByte(tb + TaskBlock::kOffStatus), m_.readByte(tb + 40),
               m_.readByte(tb + TaskBlock::kOffTerminationDependencyFlags), m_.readByte(tb + TaskBlock::kOffTerminationDepth),
               m_.readByte(tb + TaskBlock::kOffTerminationPass), m_.readHalf(tb + TaskBlock::kOffMic),
               m_.readHalf(tb + TaskBlock::kOffTerminationWait130), m_.readHalf(tb + TaskBlock::kOffTerminationWait150));

    // Entry bookkeeping: advance the two counters and mark this task as
    // actively terminating; the dependency scan uses the same fields.
    m_.writeByte(tb + TaskBlock::kOffTerminationDepth, static_cast<uint8_t>(m_.readByte(tb + TaskBlock::kOffTerminationDepth) + 1));
    m_.writeByte(tb + TaskBlock::kOffTerminationPass, static_cast<uint8_t>(m_.readByte(tb + TaskBlock::kOffTerminationPass) + 1));
    m_.writeByte(tb + TaskBlock::kOffTerminationState,
                 static_cast<uint8_t>(m_.readByte(tb + TaskBlock::kOffTerminationState) | TaskBlock::kTerminationActive));

    // An armed termination exit runs before anything is released, and the
    // task does not end yet (task termination returns early).
    switch (takeTerminationExit(req, tb, terminatingRb)) {
    case TerminationExit::Transferred: return true;
    case TerminationExit::Refused: return false;
    case TerminationExit::None: break;
    }

    int ace = m_.readAddr24(tb + TaskBlock::kOffReturnAce);
    bool aceIsElement = ace != 0 && m_.readHalf(ace + ActionControlElement::kOffEyecatcher) == ActionControlElement::kEyecatcher;
    int target = aceIsElement ? m_.readAddr24(ace + ActionControlElement::kOffTaskBlock) : 0;

    if (ace != 0 && (!aceIsElement || !TaskBlock::isTaskBlock(m_, target))) {
        // A nonzero malformed return ACE is not a context in which it is
        // safe to approximate the post.  A zero ACE is valid: only the post
        // is skipped and the routine still reaches its slot-4 continuation.
        trace_.csp("SVC 11: request block {:04X} is a task root (rb+3..5 = 0), so program exit reaches task "
                   "termination, but task block {:04X} carries a malformed return ACE at tb+17..19 ({:04X})",
                   req.requestBlock, tb, ace);
        return false;
    }

    // The worker of a native SSP call hands the call back to its
    // native caller before its resources are released.
    returnNativeSspCall(tb, terminatingRb);

    // Drain tb+53..55 through the ordinary resource dequeue path, then
    // remove this task's timer and termination-I/O registrations, before
    // considering dependent tasks.
    releaseTaskResources(tb, "SVC 11");
    releaseTaskTerminationIoQueues(tb, "SVC 11");

    int immediateDependents;
    int dependents = scanTerminationDependents(tb, immediateDependents, "SVC 11 task termination");

    bool posted = true;
    if (aceIsElement) {
        // The return ACE's event type is stamped 0x13 before posting and
        // tb+17..19 is cleared once taken.  The post readies the target if
        // it is in an event wait; it does not become current, and no
        // dispatch runs inline: the dying task must first restore itself
        // and enter slot 4.
        m_.writeHalf(ace + ActionControlElement::kOffEventType, kReturnAceEventType);
        m_.writeAddr24(tb + TaskBlock::kOffReturnAce, 0);
        posted = completeToTask(ace, 0, "SVC 11 task termination", true, true);
    } else {
        trace_.csp("SVC 11: task termination: task {:04X} has no return ACE; the post is skipped but the "
                   "terminating-task slot-4 continuation is retained",
                   tb);
    }

    // The cleanup predicate: a task with tb+32 bit 0x40 CLEAR skips the
    // request-block, workspace and task cleanup; a SET bit performs it.  A
    // posted return ACE cannot turn a clear bit into cleanup.
    uint8_t terminationStatus = m_.readByte(tb + TaskBlock::kOffStatus);
    bool cleanupFromStatus = (terminationStatus & 0x40) != 0;
    bool cleanupTaskEnvironment = cleanupFromStatus;
    if (cleanupTaskEnvironment) {
        trace_.csp("SVC 11: task termination cleanup for task {:04X}: tb+32={:02X} supplies a nonzero status-derived "
                   "value; the zero branch is not taken{}",
                   tb, terminationStatus,
                   aceIsElement ? "; the posted-return-ACE path later replaces r31 with tb+65..67" : "");
        releaseTaskWorkSpaces(tb, "SVC 11 task termination cleanup");
        retireTerminatingTaskFromScheduler(tb, "SVC 11 task termination cleanup");
    } else {
        trace_.csp("SVC 11: task termination: {} task {:04X} has tb+32={:02X}, so the status-derived value is 0; the "
                   "retain arm keeps its workspaces and Q39/Q40 membership",
                   aceIsElement ? "return-ACE" : "no-return-ACE", tb, terminationStatus);

        // The retained-context arm is conditional on the status byte's bit
        // 0x80: it stores the status with that bit cleared and posts the
        // task with condition 08.
        uint8_t statusAtRetain = m_.readByte(tb + TaskBlock::kOffStatus);
        if ((statusAtRetain & 0x80) != 0) {
            uint8_t retainedStatus = static_cast<uint8_t>(statusAtRetain & 0x7F);
            m_.writeByte(tb + TaskBlock::kOffStatus, retainedStatus);
            postTaskConditionsDirect(tb, 0x08, "SVC 11 task termination retained-context task post");
            trace_.csp("SVC 11: task termination retained context: tb+32 bit 80 was set, so it stores tb+32 = {:02X} & "
                       "7F = {:02X} and posts the task block with 08",
                       statusAtRetain, retainedStatus);
        } else {
            trace_.csp("SVC 11: task termination retained context: tb+32 = {:02X} has bit 80 clear - no status "
                       "store and no task post",
                       statusAtRetain);
        }
    }

    // Return from a nested native call rather than start another
    // termination continuation: the abnormal-termination path entered slot
    // 1D from native code, and the guest termination program eventually
    // invokes termination again; the machine observes the outstanding
    // native state and unwinds to its native caller.  No host call stack
    // survives across guest execution, so that frame is per-task state.
    // The native-state escape is reached only through the cleanup arm.  A
    // retained job step branches straight to the retain arm, balances its
    // counters, and enters slot 4 again; its older synchronous transfer-entry
    // frames remain suspended until the guest marks the
    // actual end of job with TB_STAT bit 0x40.  Unwinding one here resumes
    // the supposedly terminated MSP frame after its root SVC 11 (on SSP
    // 7.5, $FREX's fatal ID-0011 path).
    auto frames = cleanupTaskEnvironment ? nativeTransferContinuations_.find(tb) : nativeTransferContinuations_.end();
    if (frames != nativeTransferContinuations_.end() && !frames->second.empty()) {
        int nativeDepth = static_cast<int>(frames->second.size());
        NativeTransferContinuation innermost = frames->second.back();
        nativeTransferContinuations_.erase(frames);
        // The return itself is not a second cleanup predicate; the
        // independently-owned program state is released here only because
        // the cleanup arm deferred it until the retained request chain has
        // been read.
        if (cleanupTaskEnvironment) releaseTerminatingTaskProgramState(tb, "SVC 11 native continuation return after cleanup");
        redispatch_ = true;
        enableDispatching("SVC 11 native continuation return", "guest termination returned to the native transfer-entry caller");
        std::string nativeReturn =
            innermost == NativeTransferContinuation::AbnormalEnd
                ? "the A/36 host's abnormal end resumes, requeues its 32-byte native context, and clears the emulator "
                  "layer's direct current fields (the context payload is not represented by this host continuation)"
                : "the outer task termination resumes after its transfer-entry call and immediately returns into "
                  "program exit";
        trace_.csp("SVC 11: task {:04X} completes {} pending native transfer-entry continuation(s), innermost {}; nested "
                   "task termination returns and {}; slot 4 is not entered again; request state was {}",
                   tb, nativeDepth, continuationName(innermost), nativeReturn,
                   cleanupTaskEnvironment ? "released by the cleanup arm" : "retained by tb+32.40 clear");
        if (!dispatch("SVC 11 native continuation return")) {
            // The native frame has unwound and the exit finds an empty ready
            // queue: the ordinary external-event idle, exactly as after a
            // guest wait, not a refused SVC.
            parkAtNoTaskExit(fmt::format("SVC 11: task block {:04X} completed its native termination continuation and no "
                                         "task is ready - the dispatcher's no-task exit{}",
                                         tb, undischargedActionsSuffix()));
            trace_.csp("SVC 11: task {:04X} completed its native transfer-entry continuation; no runnable task remains, so "
                       "the dispatcher takes its normal no-task exit and waits for external work",
                       tb);
            return posted;
        }
        return posted;
    }

    // An ordinary asynchronous task returns through its ACE.  Once that
    // post and the cleanup above have completed, task termination returns to
    // the dispatcher; transfer slot 4 is the CTE termination continuation for
    // tasks which have no requester to return to.  Entering #CTEI for every
    // successful child task made its initial guard reject the task: normal
    // allocated IDs are neither the IPL/CTE IDs it admits, nor do they carry
    // TB_STAT's abnormal-termination bit.  #CTEI consequently issued MIC
    // 015F, and FETDP recorded SYS-1887 / "No task dump taken" for each
    // otherwise successful command task.
    if (aceIsElement && cleanupTaskEnvironment) {
        releaseTerminatingTaskProgramState(tb, "SVC 11 return-ACE termination after cleanup");
        redispatch_ = true;
        enableDispatching("SVC 11 return-ACE termination", "terminating child returned through its completion ACE");
        trace_.csp("SVC 11: task {:04X} returned through ACE {:04X}; ordinary child termination dispatches without "
                   "entering transfer slot 4 (#CTEI)",
                   tb, ace);
        if (!dispatch("SVC 11 return-ACE termination"))
            parkAtNoTaskExit(fmt::format("SVC 11: task block {:04X} returned through its ACE and no task is ready - "
                                         "the dispatcher's no-task exit{}",
                                         tb, undischargedActionsSuffix()));
        return posted;
    }

    // The final continuation is not an ordinary dispatch: the terminating
    // task and its request block are made current, Q=01/R=04 is stamped,
    // and slot 4 is entered directly.  The ACE target is only the
    // completion recipient above, never this context.
    bool continued = false;
    int table = directArea_.read(DirectArea::kTransferControlTable);
    if (posted && terminatingRb != 0 && table != 0) {
        // The final handoff balances the entry increments before entering
        // the termination program.
        m_.writeByte(tb + TaskBlock::kOffTerminationDepth, static_cast<uint8_t>(m_.readByte(tb + TaskBlock::kOffTerminationDepth) - 1));
        m_.writeByte(tb + TaskBlock::kOffTerminationPass, static_cast<uint8_t>(m_.readByte(tb + TaskBlock::kOffTerminationPass) - 1));
        trace_.csp("SVC 11: task termination final handoff decremented +52/+60 to {:02X}/{:02X}",
                   m_.readByte(tb + TaskBlock::kOffTerminationDepth), m_.readByte(tb + TaskBlock::kOffTerminationPass));

        // The terminating task's own frame becomes the context the
        // continuation runs in: its register image is what slot 4 inherits.
        enterSavedContext(tb, terminatingRb, "SVC 11 task termination slot 4");

        SvcRequest continuation;
        continuation.r = 0x04;
        continuation.q = 0x01;
        continuation.requestBlock = terminatingRb;
        continuation.taskBlock = tb;
        stampRequest(terminatingRb, continuation);
        int entry = table + kTransferControlEntryBytes * kTransferControlTerminate;
        trace_.csp("SVC 11: task termination internal continuation -> transfer table {:04X} + 5 x 4 = {:04X}; "
                   "terminating task {:04X}, request block {:04X}",
                   table, entry, tb, terminatingRb);
        continued = transferControl(continuation, "SVC 11 task termination slot 4", entry, 0);
        if (continued) {
            pushNativeTransferContinuation(tb, NativeTransferContinuation::TaskTermination);
            // The native continuation keeps using the terminating frame's
            // addressability after the transfer itself.  #CTEI can call
            // #DPCL, whose MAP action 7 names that retained request block;
            // releasing its PB and map references here made Cmd7 on HISTORY
            // inherit an empty address space and fault on the next read.
            // The cleanup arm releases the chain when the native continuation
            // returns.  With tb+32.40 clear, the A/36 host deliberately retains the
            // whole context and so do we.
            trace_.csp("SVC 11: task termination slot-4 retained old request frame addressability through the native "
                       "continuation; current rb is {:04X}",
                       currentRequestBlock_);
        }
        // The post may have requested a dispatch when the return target was
        // waiting; the termination program is nevertheless entered at once
        // in the terminating task and decides its own disposition.
        if (continued) redispatch_ = false;
    } else {
        trace_.csp("SVC 11: task termination cannot enter internal transfer slot 4: posted={}, terminating rb={:04X}, "
                   "table={:04X}",
                   posted ? "True" : "False", terminatingRb, table);
    }

    trace_.csp("SVC 11: task termination - task block {:04X} root-exits; return ACE {:04X} post target {:04X} (zero "
               "means no post); slot-4 continuation entered in the terminating task={} (the ACE's delivery to the "
               "task's complete queue, then the transfer entry)",
               tb, ace, target, continued ? "True" : "False");
    trace_.csp("SVC 11: task termination dependency scan selected {} task(s), {} entered CTEI immediately and {} were "
               "armed for deferred termination",
               dependents, immediateDependents, dependents - immediateDependents);
    return posted && continued;
}

// Walk queue 39, then each task's ACE chain rooted at tb+17.  An ACE whose
// task field equals the dying task is a termination dependency
// registration.  Eligible tasks either enter transfer slot 4 now or
// receive tb+6=FF so their next wait enters termination.
int As36ControlStorageProcessor::scanTerminationDependents(int terminatingTb, int& immediate, const std::string& call)
{
    immediate = 0;
    int selected = 0;
    int header = GuestLowStorage::queueHeader(kTaskPriorityQueue);
    int task = m_.readAddr24(header);
    int taskSteps = 0;
    int table = directArea_.read(DirectArea::kTransferControlTable);

    while (task != 0) {
        if (!chainStepValid(task, taskSteps++, header) || task + TaskBlock::kOffRequestBlock + 3 > m_.backingBytes() ||
            !TaskBlock::isTaskBlock(m_, task)) {
            trace_.csp("{}: task termination dependency scan stops at malformed Queue-39 task {:06X}", call, task);
            break;
        }

        // Save links before a post or transfer can change task state.
        int nextTask = m_.readAddr24(task + TaskBlock::kOffQueue39Link);
        int ace = m_.readAddr24(task + TaskBlock::kOffReturnAce);
        int aceSteps = 0;
        while (ace != 0) {
            if (!chainStepValid(ace, aceSteps++, task + TaskBlock::kOffReturnAce) ||
                ace + ActionControlElement::kSize > m_.backingBytes() ||
                m_.readHalf(ace + ActionControlElement::kOffEyecatcher) != ActionControlElement::kEyecatcher) {
                trace_.csp("{}: task termination dependency scan stops malformed ACE chain {:06X} owned by task {:04X}",
                           call, ace, task);
                break;
            }

            int nextAce = m_.readAddr24(ace + ActionControlElement::kOffChainLink);
            bool targetsDyingTask = m_.readAddr24(ace + ActionControlElement::kOffTaskBlock) == terminatingTb;
            uint8_t status = m_.readByte(task + TaskBlock::kOffStatus);
            bool eligible = targetsDyingTask && (status & TaskBlock::kStatusTerminationScanEligible) != 0 &&
                            (m_.readByte(task + TaskBlock::kOffTerminationState) & TaskBlock::kTerminationActive) == 0;

            if (eligible) {
                selected++;
                uint8_t flags = m_.readByte(task + TaskBlock::kOffTerminationDependencyFlags);
                m_.writeByte(task + TaskBlock::kOffTerminationDependencyFlags,
                             static_cast<uint8_t>(flags | TaskBlock::kTerminationDependencySelected));

                bool suspendable = canSuspendAsynchronously(task, call + " scan");
                bool enterNow = suspendable && m_.readByte(task + TaskBlock::kOffTerminationDepth) != 0;
                if (!enterNow) {
                    m_.writeByte(task + TaskBlock::kOffDeferredWait, 0xFF);
                    m_.writeByte(task + TaskBlock::kOffStatus, static_cast<uint8_t>(status | TaskBlock::kStatusDeferredTermination));
                    trace_.csp("{}: task termination dependency ACE {:04X} selects task {:04X} for dying task {:04X}; "
                               "deferred: tb+6=FF, tb+32 {:02X}->{:02X}",
                               call, ace, task, terminatingTb, status, m_.readByte(task + TaskBlock::kOffStatus));
                } else {
                    int rb = m_.readAddr24(task + TaskBlock::kOffRequestBlock);
                    bool entered = rb != 0 && table != 0;
                    if (entered) {
                        entered = enterSavedContext(task, rb, call + " dependency slot 4");
                        SvcRequest continuation;
                        continuation.r = 0x04;
                        continuation.q = 0x01;
                        continuation.requestBlock = rb;
                        continuation.taskBlock = task;
                        stampRequest(rb, continuation);
                        postTaskConditionsDirect(task, 0xFF, call + " scan task post");
                        int entry = table + kTransferControlEntryBytes * kTransferControlTerminate;
                        entered = transferControl(continuation, call + " dependency slot 4", entry, 0);
                    }

                    if (entered) {
                        pushNativeTransferContinuation(task, NativeTransferContinuation::TaskTermination);
                        immediate++;
                        trace_.csp("{}: task termination dependency ACE {:04X} selects task {:04X} for dying task "
                                   "{:04X}; immediate CTEI",
                                   call, ace, task, terminatingTb);
                    } else {
                        m_.writeByte(task + TaskBlock::kOffDeferredWait, 0xFF);
                        m_.writeByte(task + TaskBlock::kOffStatus,
                                     static_cast<uint8_t>(status | TaskBlock::kStatusDeferredTermination));
                        trace_.csp("{}: task termination could not enter dependency task {:04X} immediately (rb={:04X}, "
                                   "table={:04X}); armed deferred termination instead",
                                   call, task, rb, table);
                    }
                }
            }
            ace = nextAce;
        }
        task = nextTask;
    }

    // Restore the original terminating task and request block after every
    // selected task has had its immediate continuation built.
    int terminatingRb = m_.readAddr24(terminatingTb + TaskBlock::kOffRequestBlock);
    if (terminatingRb != 0)
        enterSavedContext(terminatingTb, terminatingRb, call + " dependency scan end");
    else
        repointSavedContext(terminatingTb, currentRequestBlock_, call + " dependency scan end");
    return selected;
}

int As36ControlStorageProcessor::scanTerminationDependentsExperiment(int& immediate)
{
    immediate = 0;
    if (!enterSupervisorContext("EXPERIMENT termscan")) return 0;
    int selected = scanTerminationDependents(currentTaskBlock_, immediate, "EXPERIMENT termscan");
    leaveSupervisorContext("EXPERIMENT termscan");
    return selected;
}

// SVC 05, Free Second Request Block: rb+3..5 is relinked to the freed
// block's own +3..5, so "the RB_RBQ field of the current RB now contains
// the address of what was the 3rd RB on the stack".
bool As36ControlStorageProcessor::freeSecondRequestBlock(SvcRequest& req)
{
    freeChainedRequestBlock(req.requestBlock + RequestBlock::kOffPrevious, "SVC 05",
                            "the unstack: the second block on the task's stack");
    return true;
}

// ---- program blocks -------------------------------------------------------------------

// Walk a chain of program blocks from a 3-byte head, comparing each block's
// pb+48..50 against the sector.  A chain step must be a resident program
// block before its key is read or its link followed: a reused slot left in
// the chain is treated as the end of the chain rather than faulted on.
int As36ControlStorageProcessor::findProgramBlock(int bucket, int sector, const std::string& call)
{
    int at = m_.readAddr24(bucket - 2);
    int guard = 0;
    while (at != 0) {
        if (at + ProgramBlock::kBytes > m_.backingBytes() ||
            m_.readHalf(at + ProgramBlock::kOffEyecatcher) != GuestLowStorage::kEyeProgramBlock) {
            trace_.csp("{}: SVC 10 hash bucket {:04X} chains to {:06X}, which is not a resident program block (a "
                       "freed/reused slot left in the chain) - treating as end of chain",
                       call, bucket, at);
            return 0;
        }
        if (ProgramBlock::sector(m_, at) == sector) return at;
        if (++guard > 4096) {
            trace_.csp("{}: program block chain at {:04X} does not terminate", call, bucket);
            return 0;
        }
        at = ProgramBlock::chainLink(m_, at);
    }
    return 0;
}

// Push the new block on the front of its bucket.
void As36ControlStorageProcessor::chainProgramBlock(int bucket, int pb, const std::string& call)
{
    m_.writeAddr24(pb + ProgramBlock::kOffChainLink, m_.readAddr24(bucket - 2));
    m_.writeAddr24(bucket - 2, pb);
    trace_.csp("{}: program block {:04X} chained at {:04X}", call, pb, bucket - 2);
}

// A member's identity is captured once, when its bytes are read: its
// 5-character header name, its 0-based extent sector, and the logical base
// it runs at.  The program block is the stable identity, since many members
// load at logical 0x1000 and alias one another.
void As36ControlStorageProcessor::recordLoadedMember(int pb, const uint8_t* nameBytes, int nameLength, long long extentSector)
{
    std::string name = storage::Ebcdic::toAscii(nameBytes, static_cast<std::size_t>(nameLength));
    std::size_t first = name.find_first_not_of(' ');
    if (first == std::string::npos) {
        name.clear();
    } else {
        std::size_t last = name.find_last_not_of(' ');
        name = name.substr(first, last - first + 1);
    }
    LoadedMember member;
    member.name = name;
    member.extentSector = extentSector;
    member.logicalBase = ProgramBlock::moduleAddress(m_, pb);
    memberByProgramBlock_[pb] = member;
}

// Snapshot every loader-attributed program block for monitor diagnostics.
std::vector<As36ControlStorageProcessor::LoadedProgramBlock> As36ControlStorageProcessor::getLoadedProgramBlocks()
{
    std::vector<LoadedProgramBlock> result;
    result.reserve(memberByProgramBlock_.size());
    for (const auto& pair : memberByProgramBlock_) {
        int pb = pair.first;
        const LoadedMember& member = pair.second;
        LoadedProgramBlock b;
        b.programBlock = pb;
        b.name = member.name;
        b.extentSector = member.extentSector;
        b.logicalBase = member.logicalBase;
        b.physicalBase = moduleBytes(pb);
        b.programBlockSector = ProgramBlock::sector(m_, pb);
        b.attribute = ProgramBlock::attribute(m_, pb);
        b.pagesReady = ProgramBlock::pagesReady(m_, pb);
        b.pageCount = ProgramBlock::pageCount(m_, pb);
        b.ready = (m_.readByte(pb + ProgramBlock::kOffFlags) & ProgramBlock::kFlagReady) != 0;
        result.push_back(b);
    }
    return result;
}

// The transfer-time addressability copier: unless the new program is
// A0-class it copies the incoming request block's complete MAP table to the
// new block.  An untranslated callee can additionally get a leading entry
// for the caller program itself.  Each copied block receives the same
// domain and use-count references the frame release later balances.
bool As36ControlStorageProcessor::copyCallerAddressability(int callerRb, int calleeRb, int calleePb, const std::string& call)
{
    uint8_t mode = ProgramBlock::mode(m_, calleePb);
    if ((mode & 0xA0) == 0xA0) {
        // The request-block length calculation reserves no caller-map room for
        // an A0-class callee and transfer activation does not call the
        // common area copy for it: such a
        // program sees the host's low storage through ATR 1 and its own module,
        // plus whatever its header MAP list and SVC 2F build.  Copying the
        // caller's map here hid real page 1 behind the caller's region and
        // fed #DPDM, SPALC and #CAS1 zeros for $0B97/$0B9B.
        return false;
    }
    if (callerRb == 0 || callerRb == calleeRb) return false;

    int callerPb = m_.readAddr24(callerRb + RequestBlock::kOffProgramBlock);
    if (callerPb == 0) return false;

    int sourceCount = MapTable::count(m_, callerRb);
    int sourceTable = MapTable::base(m_, callerRb, callerPb);
    int destinationTable = MapTable::base(m_, calleeRb, calleePb);

    // Translated callees skip the caller-program entry; untranslated ones
    // also skip it when the predecessor program has attribute bit 0x02 or
    // 0x10.
    bool skipCallerProgram = (mode & 0x80) != 0 || (ProgramBlock::attribute(m_, callerPb) & 0x12) != 0;
    int required = sourceCount + (skipCallerProgram ? 0 : 1);
    if (destinationTable + required * MapTable::kEntryBytes > MapTable::blockEnd(m_, calleeRb)) {
        trace_.csp("{}: the common area copy needs {} map entries copied from rb {:06X}, past the end of destination rb "
                   "{:06X} - the SVC error exit with code 83",
                   call, required, callerRb, calleeRb);
        return false;
    }

    int destinationCount = 0;
    if (!skipCallerProgram) {
        int pages = m_.readHalf(callerPb + ProgramBlock::kOffPageCount) & 0xFF;
        int regionPages = m_.readHalf(callerPb + StorageBlock::kOffSizePages);
        int disk = m_.readAddr24(callerPb + StorageBlock::kOffDiskAddress);
        if (disk != 0 && regionPages > pages) pages = regionPages;
        MapTable::write(m_, destinationTable, ProgramBlock::loadPage(m_, callerPb), pages, 0, callerPb);
        referenceInheritedMapObject(callerPb, call + " common area copy, caller program");
        destinationCount++;
    }

    for (int i = 0; i < sourceCount; i++) {
        int source = sourceTable + i * MapTable::kEntryBytes;
        int destination = destinationTable + destinationCount * MapTable::kEntryBytes;
        for (int b = 0; b < MapTable::kEntryBytes; b++) m_.writeByte(destination + b, m_.readByte(source + b));

        int block = m_.readAddr24(destination + MapTable::kOffBlock);
        referenceInheritedMapObject(block, call + " common area copy, map");
        destinationCount++;
    }

    MapTable::setCount(m_, calleeRb, destinationCount);
    trace_.csp("{}: the common area copy copied {} caller map entr{} from rb {:06X} to rb {:06X}{} (callee mode {:02X})",
               call, sourceCount, sourceCount == 1 ? "y" : "ies", callerRb, calleeRb,
               skipCallerProgram ? "" : " and prepended the caller program", mode);
    return destinationCount != 0;
}

// Take the copier's reference on a copied map object.  Request-block
// entries are an emulator-only representation of resident work-area
// storage and have no counters to change.
void As36ControlStorageProcessor::referenceInheritedMapObject(int block, const std::string& call)
{
    if (!heap_.contains(block)) return;
    uint16_t eye = m_.readHalf(block);
    if (eye != GuestLowStorage::kEyeProgramBlock && eye != GuestLowStorage::kEyeSystemBlock) return;
    includeInDomain(block, call);
    activateControlBlock(block, call);
}

// A 64-byte block with the "PB" eyecatcher carrying the transfer control
// table entry field for field.  Unless the attribute says the module is
// addressed in place, its bytes do not live at its logical address, and
// this is where its storage is decided.
int As36ControlStorageProcessor::buildProgramBlock(int sector, int sectors, uint8_t attribute, const std::string& call)
{
    int pb = heap_.allocate(ProgramBlock::kBytes, call + " program block");
    if (pb == 0) {
        trace_.csp("{}: no space for a program block", call);
        return 0;
    }
    ProgramBlock::build(m_, pb, sector, sectors, attribute);

    if ((attribute & ProgramBlock::kAttributeAddressedInPlace) == 0) {
        int modulePages = m_.readHalf(pb + ProgramBlock::kOffPageCount);
        if (modulePages == 0)
            modulePages = (sectors * storage::DiskBackend::kSectorBytes + machine::MachineState::kPageBytes - 1) >>
                          machine::MachineState::kPageShift;
        int storage = allocateModuleStorage(modulePages, call);
        if (storage == 0) return 0;
        moduleStorage_[pb] = storage;
        trace_.csp("{}: module storage {:05X} for program block {:04X} (main storage; IBM uses a transient work area block, "
                   "which a System/36's ATRs cannot address)",
                   call, storage, pb);
    }

    trace_.csp("{}: program block {:04X} built for sector {}, {} sector(s), attribute {:02X}, {} page(s)", call, pb, sector,
               sectors, attribute, (sectors + 7) / 8);
    return pb;
}

// Read the module, then stamp the module's own header into the block.  A
// machine with a real disk reads into the storage the module is addressed
// at, or into the module's own storage when it is not addressed in place.
bool As36ControlStorageProcessor::makeProgramBlockReady(int pb, const std::string& call, bool resumeDisplaced)
{
    int sector = ProgramBlock::sector(m_, pb);
    int sectors = ProgramBlock::sectors(m_, pb);

    // The sector address is 1-based.
    long long first = static_cast<long long>(sector) - 1;
    if (first < 0 || first + sectors > disk_.sectorCount()) {
        trace_.csp("{}: sectors {}..{} are outside the volume", call, first, first + sectors - 1);
        return false;
    }

    std::vector<uint8_t> image(static_cast<std::size_t>(sectors) * storage::DiskBackend::kSectorBytes);
    for (int i = 0; i < sectors; i++)
        diskRead(first + i, image.data() + static_cast<std::ptrdiff_t>(i) * storage::DiskBackend::kSectorBytes, "transient");

    LoadMemberHeader hdr;
    if (!LoadMemberHeader::parse(image.data(), static_cast<int>(image.size()), hdr)) {
        trace_.csp("{}: the module image of {} byte(s) is shorter than a load member header", call, image.size());
        return false;
    }

    // A swapped program whose transfer entry says its core size differs
    // owns the header-sized private core, including its zero-filled tail.
    // ProgramBlock::applyHeader publishes that larger logical page count;
    // reserve the matching physical frames first so the ATR-file rebuild
    // cannot map an unowned arena tail later reused by another module/workspace.  Do not
    // apply this to ordinary core-size-differs overlays (including early IPL
    // modules): their extra logical pages are intentionally supplied by the
    // caller, and expanding them changes the transfer relocation contract.
    const uint8_t attribute = ProgramBlock::attribute(m_, pb);
    const int residentPages = ProgramBlock::pageCount(m_, pb);
    const bool privateCore =
        (attribute & (kAttributeSwapped | kAttributeCoreSizeDiffers)) ==
            (kAttributeSwapped | kAttributeCoreSizeDiffers) &&
        (attribute & ProgramBlock::kAttributeAddressedInPlace) == 0;
    if (privateCore && hdr.pages() > residentPages) {
        if (!ensureModuleStoragePages(pb, hdr.pages(), call + " load-member private core")) {
            trace_.csp("{}: cannot grow swapped program block {:04X} from {} to {} private-core page(s)",
                       call, pb, residentPages, hdr.pages());
            return false;
        }
    }
    ProgramBlock::applyHeader(m_, pb, hdr);

    recordLoadedMember(pb, hdr.name.data(), static_cast<int>(hdr.name.size()), first);

    // pb+52 bit 0x02 clear goes straight to the read; only with the bit SET
    // does the contents manager decide, and only its "unchanged" answer
    // takes the module where it is addressed.
    bool inPlace = (ProgramBlock::attribute(m_, pb) & ProgramBlock::kAttributeAddressedInPlace) != 0;
    int at = inPlace ? ProgramBlock::moduleAddress(m_, pb) : moduleBytes(pb);
    if (at == 0 || at + static_cast<int>(image.size()) > m_.backingBytes()) {
        trace_.csp("{}: module wants guest {:04X} for {} bytes, past the end of main storage", call, at, image.size());
        return false;
    }

    // A returned arena extent can contain a previous owner's bytes.  The
    // member image initializes only its fetched sectors; clear the complete
    // private core first so both the unused part of its last fetched page and
    // every added page have deterministic blank storage.
    if (privateCore) {
        // pb+page-count is a guest halfword: bound the whole private core,
        // not just the image, before clearing it.
        const int coreBytes = ProgramBlock::pageCount(m_, pb) << machine::MachineState::kPageShift;
        if (!m_.inRange(at, coreBytes))
            return refuse("{}: PB {:04X} private core of {} page(s) at guest {:06X} runs past the end of main storage "
                          "({:06X} bytes)",
                          call, pb, ProgramBlock::pageCount(m_, pb), at, m_.backingBytes());
        std::fill_n(m_.raw() + at, static_cast<std::size_t>(coreBytes), static_cast<uint8_t>(0));
    }

    // The contents manager is an IDENTITY cache: the same block still
    // owning the system transient storage restores pb+20 from pb+18 without
    // reading; a different block first invalidates the old owner.
    if (inPlace && currentTransientProgramBlock_ == pb) {
        m_.writeHalf(pb + ProgramBlock::kOffPagesReady, static_cast<uint16_t>(ProgramBlock::pageCount(m_, pb)));
        trace_.csp("{}: PB {:04X} still owns system-transient storage at {:04X}; the main-storage contents manager "
                   "returns 0 without a read",
                   call, pb, at);
    } else {
        if (inPlace) invalidateSystemTransientOwner(call + " transient replacement");
        // A frame suspended inside a displaced block resumes in the image
        // it left: the module's own stores into it survive the other
        // module's stay.  A fresh transfer gets the disk copy, as it would
        // once the area had passed to another transient.
        auto saved = inPlace && resumeDisplaced ? displacedTransientImages_.find(pb) : displacedTransientImages_.end();
        if (saved != displacedTransientImages_.end() && saved->second.sector == sector &&
            saved->second.sectors == sectors && !saved->second.bytes.empty() &&
            at + static_cast<int>(saved->second.bytes.size()) <= m_.backingBytes()) {
            m_.write(at, saved->second.bytes.data(), static_cast<int>(saved->second.bytes.size()));
            trace_.csp("{}: restored PB {:04X}'s displaced image, {} byte(s), to {:05X} (addressed in place)", call, pb,
                       saved->second.bytes.size(), at);
        } else {
            m_.write(at, image.data(), static_cast<int>(image.size()));
            trace_.csp("{}: read {} sector(s) from 0-based {} to {:05X}{}", call, sectors, first, at,
                       inPlace ? " (addressed in place)" : " - the module's own storage");
        }
        if (inPlace) {
            displacedTransientImages_.erase(pb);
            currentTransientProgramBlock_ = pb;
        }
    }

    trace_.csp("{}: header {} -> load page {} (guest {:04X}), {} page(s)", call, hdr.toString(), hdr.loadPage, at,
               ProgramBlock::pageCount(m_, pb));
    return true;
}

// A request block about to run again - a caller returned to, or a task
// dispatched - whose program lives in the system transient area must find
// its own module there.  Another task may have loaded a different transient
// over it while this one was suspended; the displaced owner's pages-ready
// count was cleared for exactly this reason.  Resuming without the reload
// executes the other module's bytes at this task's instruction address.
// The module comes back as it was displaced, including what it had stored
// inside its own image (see invalidateSystemTransientOwner).
bool As36ControlStorageProcessor::reacquireSystemTransient(int rb, const std::string& call, const std::string& why)
{
    int pb = rb == 0 ? 0 : m_.readAddr24(rb + RequestBlock::kOffProgramBlock);
    if (pb == 0 || (ProgramBlock::attribute(m_, pb) & kAttributeNeedsTransientArea) == 0 ||
        currentTransientProgramBlock_ == pb)
        return true;
    trace_.csp("{}: {} PB {:04X} needs the system transient but current owner is {:04X}; reacquiring before resume",
               call, why, pb, currentTransientProgramBlock_);
    return makeProgramBlockReady(pb, call + " transient reacquire", true);
}

// Invalidate the block displaced from real system-transient storage.  It
// remains hashed, but a later transfer or return must reacquire it.
void As36ControlStorageProcessor::invalidateSystemTransientOwner(const std::string& call)
{
    int old = currentTransientProgramBlock_;
    if (old == 0) return;
    if (m_.readHalf(old) == GuestLowStorage::kEyeProgramBlock) {
        // Keep what the outgoing owner left in the area, so a task still
        // suspended inside it resumes with its own working storage.
        int at = ProgramBlock::moduleAddress(m_, old);
        int bytes = ProgramBlock::pageCount(m_, old) << ProgramBlock::kLoadPageShift;
        if (at > 0 && bytes > 0 && at + bytes <= m_.backingBytes()) {
            DisplacedTransientImage& saved = displacedTransientImages_[old];
            saved.sector = ProgramBlock::sector(m_, old);
            saved.sectors = ProgramBlock::sectors(m_, old);
            saved.bytes.assign(m_.raw() + at, m_.raw() + at + bytes);
        }
        m_.writeHalf(old + ProgramBlock::kOffPagesReady, 0);
        m_.writeAddr24(old + ProgramBlock::kOffOwningTask, 0xFF0000);
        m_.writeByte(old + ProgramBlock::kOffFlags57, static_cast<uint8_t>(m_.readByte(old + ProgramBlock::kOffFlags57) & ~0x40));
    }
    currentTransientProgramBlock_ = 0;
    trace_.csp("{}: system-transient owner PB {:04X} invalidated; pages-ready cleared", call, old);
}

// Invalidate the owner's identity when another loader overwrites any part
// of its real system-transient image.
void As36ControlStorageProcessor::invalidateSystemTransientForWrite(int at, int bytes, const std::string& call)
{
    int old = currentTransientProgramBlock_;
    if (old == 0 || bytes <= 0) return;
    int first = ProgramBlock::moduleAddress(m_, old);
    int length = ProgramBlock::pageCount(m_, old) << ProgramBlock::kLoadPageShift;
    if (at < first + length && first < at + bytes) invalidateSystemTransientOwner(call);
}

// Is the module already in main storage where it wants to be?  Compared on
// the header only: a module rewrites its body as it runs but not its first
// nineteen bytes.  Emulator policy.
bool As36ControlStorageProcessor::alreadyResident(int at, const std::vector<uint8_t>& image)
{
    for (int i = 0; i <= LoadMemberHeader::kOffSectors; i++)
        if (m_.readByte(at + i) != image[static_cast<std::size_t>(i)]) return false;
    return true;
}

// pb+63 is a FLOOR, not the length: the block is pb+63 + 4 + (pb+57 & 0x0F)
// units of 16 bytes, plus (rb+40 + 2) / 2 unless pb+56 & 0xA0 == 0xA0.  The
// last term is precisely the space the callee needs for the caller's map
// table plus one unit of slack.
int As36ControlStorageProcessor::requestBlockUnits(int pb, int callerRb)
{
    uint8_t mode = ProgramBlock::mode(m_, pb);
    int units = m_.readByte(pb + ProgramBlock::kOffRequestBlockUnits) + 4 + (m_.readByte(pb + ProgramBlock::kOffFlags57) & 0x0F);
    if ((mode & 0xA0) != 0xA0) units += (m_.readByte(callerRb + RequestBlock::kOffMapEntryCount) + 2) / 2;
    return units;
}

// Resolve an entry point number against a loaded module: 0 is the load
// address; a zero table offset at module+10 likewise; otherwise the
// halfword at module + offset + (n-1)*2.  Entry point 0 meaning "the start
// of the program" is SA21-9436's own sentence, implemented as a skip rather
// than as entry zero of the table, which is why the index is n-1.
int As36ControlStorageProcessor::resolveEntryPoint(int moduleAddress, int entryPointNumber)
{
    if (entryPointNumber == 0) return moduleAddress;

    int tableOffset = m_.readHalf(moduleAddress + kEntryPointTableOffset);
    if (tableOffset == 0) return moduleAddress;

    int at = moduleAddress + tableOffset + (entryPointNumber - 1) * 2;
    int entry = m_.readHalf(at);
    trace_.csp("entry point {}: table at module+{:04X}, halfword at {:04X} = {:04X}", entryPointNumber, tableOffset, at,
               entry);
    return entry;
}

// ---- SVC 0C and 0D --------------------------------------------------------------------

// A fast transfer table word, and the save area, share one four-byte
// shape: byte 0 the mode/privilege byte (rb+19), byte 1 the PACT prefix
// (rb+13 and rb+7), bytes 2-3 the instruction address (rb+24).
int As36ControlStorageProcessor::readTransferVector(int at)
{
    return (m_.readByte(at) << 24) | (m_.readByte(at + 1) << 16) | m_.readHalf(at + 2);
}

void As36ControlStorageProcessor::writeTransferVector(int at, uint8_t mode, uint8_t prefix, uint16_t iar)
{
    m_.writeByte(at, mode);
    m_.writeByte(at + 1, prefix);
    m_.writeHalf(at + 2, iar);
}

// Apply a four-byte transfer vector to a request block: the address to
// rb+24, the prefix to rb+13 AND rb+7.
void As36ControlStorageProcessor::applyTransferVector(int rb, int vector)
{
    uint8_t prefix = static_cast<uint8_t>((vector >> 16) & 0xFF);
    m_.writeHalf(rb + RequestBlock::kOffIar, static_cast<uint16_t>(vector));
    m_.writeByte(rb + RequestBlock::kOffPiar, prefix);
    m_.writeByte(rb + RequestBlock::kOffPdir, prefix);
}

// SVC 0C, Fast Transfer: "passes control from the requester to a routine
// that is resident in main storage ... The requested routine receives
// control with dispatching disabled and in privileged mode."  The caller's
// {rb+19, rb+13, rb+24} are saved into the table's own save area, the mode
// byte rewritten (bit 0x01 clear is privileged), and the new address and
// prefix loaded out of the selected entry.
bool As36ControlStorageProcessor::fastTransfer(SvcRequest& req)
{
    int offset = req.inline1 & 0xFC;
    if (offset > kFastTransferLastEntry) {
        trace_.csp("SVC 0C: inline 1 = {:02X} is past the last documented fast transfer entry ({:02X}, folder "
                   "management); the table's real extent is not established",
                   req.inline1, kFastTransferLastEntry);
        return false;
    }

    int entryAt = kFastTransferEntries + offset;
    int vector = readTransferVector(entryAt);
    if (vector == 0) {
        trace_.csp("SVC 0C: fast transfer table entry {:02X} at guest {:04X} is zero - the resident routine has not "
                   "registered itself. Nothing in the A/36 host code writes this table (it has no store to it), so SSP builds it "
                   "and it is genuinely empty",
                   offset, entryAt);
        return false;
    }

    uint8_t mode = m_.readByte(req.requestBlock + RequestBlock::kOffPrivilege);
    writeTransferVector(kFastTransferSaveArea, mode, m_.readByte(req.requestBlock + RequestBlock::kOffPiar),
                        m_.readHalf(req.requestBlock + RequestBlock::kOffIar));

    m_.writeByte(req.requestBlock + RequestBlock::kOffPrivilege,
                 static_cast<uint8_t>((mode & ~kFastTransferModeClear) | kFastTransferModeSet));

    applyTransferVector(req.requestBlock, vector);

    trace_.csp("SVC 0C: entry {:02X} -> {:04X} prefix {:02X}; saved {:04X} prefix {:02X} mode {:02X} at guest {:04X}. "
               "Dispatching would be disabled but there is no dispatcher to disable",
               offset, vector & 0xFFFF, (vector >> 16) & 0xFF, m_.readHalf(kFastTransferSaveArea + 2),
               m_.readByte(kFastTransferSaveArea + 1), m_.readByte(kFastTransferSaveArea), kFastTransferSaveArea);
    return true;
}

// SVC 0D, Fast Exit: restore all four saved bytes, including the mode byte,
// and with Q bit 7 on rewrite the request block into an SVC 04 with rb+48
// bit 0x40 set ("the fast exit instruction is changed to an overlapped SVC
// with an R-Byte of hex 04"), which is what lets it reach a privileged
// target.
bool As36ControlStorageProcessor::fastExit(SvcRequest& req)
{
    constexpr uint8_t kTransferOnward = 0x01;   // Q bit 7

    int saved = readTransferVector(kFastTransferSaveArea);
    applyTransferVector(req.requestBlock, saved);
    m_.writeByte(req.requestBlock + RequestBlock::kOffPrivilege, static_cast<uint8_t>(static_cast<unsigned>(saved) >> 24));

    if ((req.q & kTransferOnward) == 0) {
        trace_.csp("SVC 0D: returned to {:04X} prefix {:02X} mode {:02X} from the save area at guest {:04X}", saved & 0xFFFF,
                   (saved >> 16) & 0xFF, (static_cast<unsigned>(saved) >> 24) & 0xFF, kFastTransferSaveArea);
        return true;
    }

    m_.writeByte(req.requestBlock + RequestBlock::kOffRByte, 0x04);
    m_.writeByte(req.requestBlock + RequestBlock::kOffTransferFlags,
                 static_cast<uint8_t>(m_.readByte(req.requestBlock + RequestBlock::kOffTransferFlags) |
                                      RequestBlock::kTransferFromFastExit));
    trace_.csp("SVC 0D: Q bit 7 on - rb+22 rewritten to 04 and rb+48 bit 40 set, now transferring by identifier {}",
               req.inline1);

    req.r = 0x04;
    return transferControlById(req);
}

// ---- SVC 22 ----------------------------------------------------------------------------

// Dump Task / Terminate Task: "ends the calling task with the message
// identification (error) code passed in inline parameters 1 and 2".  The
// "this task" case reads queue header 37; the MIC has its top bit stripped;
// MIC 0000 continues; MIC 0038 dumps without terminating; MICs below 0100
// (other than 0010) are a system program check that stops the machine;
// the rest continue through transfer slot 1D, the guest termination
// program.
bool As36ControlStorageProcessor::dumpTask(SvcRequest& req)
{
    constexpr uint8_t kTaskBlockInXr1 = 0x01;   // Q bit 7
    constexpr int kDumpNoAbend = 0x38;

    int tb = (req.q & kTaskBlockInXr1) != 0 ? RequestBlock::readXr1Field(m_, req.requestBlock)
                                             : m_.readAddr24(GuestLowStorage::queueHeader(kDumpTaskQueueHeader));

    int raw = (req.inline1 << 8) | req.inline2;
    int mic = raw >= 0x8000 ? raw - 0x8000 : raw;

    // The dump request tests tb+32 bit 10 first: a dump request on a task
    // already in abnormal termination is a recursive abend and goes directly
    // to the invalid-request abend code 2D.
    if (uint8_t status = m_.readByte(tb + TaskBlock::kOffStatus); (status & TaskBlock::kStatusAbnormalTermination) != 0)
        return refuse("SVC 22: recursive abnormal termination in task block {:04X} (tb+32={:02X}); the dump request goes "
                      "directly to the invalid-request abend with code 2D - system termination: the machine stops",
                      tb, status);

    if (mic == 0) {
        trace_.csp("SVC 22: MIC 0000 - no termination, control continues at {:04X}",
                   m_.readHalf(req.requestBlock + RequestBlock::kOffIar));
        return true;
    }

    // The DECIMAL MIC is what a human sees (the hex-to-decimal conversion),
    // not the hex one.
    int shown = hexToDecimal(mic);
    std::string source = req.sourceIar == 0
                             ? std::string()
                             : fmt::format(" issued at {:04X}{}", req.sourceIar,
                                           req.sourceMember.empty() ? std::string() : " in " + req.sourceMember);
    std::string from = raw != mic ? fmt::format(" (from {:04X})", raw) : std::string();

    if (mic == kDumpNoAbend) {
        m_.writeHalf(GuestLowStorage::kLowStorage, static_cast<uint16_t>(shown));
        m_.writeHalf(tb + TaskBlock::kOffMic, static_cast<uint16_t>(shown));
        trace_.csp("SVC 22: task block {:04X} MIC 0038 - a task dump is taken but the task is NOT terminated (SA21-9436 "
                   "3-109; abnormal end's code-65 arm leaves tb+32 bit 10 clear). tb+62 = 0x0800 = {:04X}, control "
                   "continues at {:04X}",
                   tb, shown, m_.readHalf(req.requestBlock + RequestBlock::kOffIar));
        return true;
    }

    // The dump request calls abnormal end with (tb, 0, 10, MIC).  Abnormal
    // end's code-10 arm sends a MIC of 0100 or more, or 0010, to the general
    // arm every abnormal end shares; any other MIC below 0100 is a system
    // program check, passed straight to the invalid-request abend and so to
    // system termination, whichever task issued it.
    if (mic < 0x0100 && mic != 0x0010)
        return refuse("SVC 22: task block {:04X} ends abnormally with MIC {:04X}{}{} (decimal {:04X}), which is below 0100 - "
                      "abnormal end passes it to the invalid-request abend: system termination with MIC {:04X}, the "
                      "machine stops",
                      tb, mic, from, source, shown, shown);

    return abnormalEnd(tb, mic, "SVC 22",
                       fmt::format("MIC {:04X}{}{} is 0100 or greater (or 0010)", mic, from, source));
}

// Abnormal end's general arm, shared by every abnormal end that does not go
// straight to the invalid-request abend - SVC 22 with a MIC of 0100 or
// more, and the supervisor call error exit:
//   - no task block, or task id (tb+2) 0009 or 0019, a system task: the
//     invalid-request abend with the MIC - system termination, the system
//     terminates and the machine stops;
//   - a task already ending abnormally (tb+32 bit 10): the invalid-request
//     abend again;
//   - any other task: it ends abnormally with the MIC, shown in decimal
//     (the hex-to-decimal conversion), and continues through system
//     transfer slot 1D.
// False when the machine stops, with the reason as the refusal.
bool As36ControlStorageProcessor::abnormalEnd(int tb, int mic, const char* who, const std::string& cause)
{
    constexpr uint16_t kIplTaskId = 0x0009;
    constexpr uint16_t kSystemTaskId = 0x0019;
    const int shown = hexToDecimal(mic);
    if (!TaskBlock::isTaskBlock(m_, tb))
        return refuse("{}: {} with no task block ({:06X}) - abnormal end reaches the invalid-request abend with MIC "
                      "{:04X}: system termination, the machine stops",
                      who, cause, tb, shown);

    const uint16_t taskId = m_.readHalf(tb + TaskBlock::kOffTaskId);
    if (taskId == kIplTaskId || taskId == kSystemTaskId)
        return refuse("{}: {} in system task {:04X} (task block {:06X}) - abnormal end's task-id test reaches "
                      "the invalid-request abend with MIC {:04X}: system termination, the machine stops",
                      who, cause, taskId, tb, shown);

    const uint8_t status = m_.readByte(tb + TaskBlock::kOffStatus);
    if ((status & TaskBlock::kStatusAbnormalTermination) != 0)
        return refuse("{}: {} in task {:04X}, which is already ending abnormally (tb+32 = {:02X}) - abnormal end "
                      "reaches the invalid-request abend with MIC {:04X}: the machine stops",
                      who, cause, taskId, status, shown);

    m_.writeHalf(GuestLowStorage::kLowStorage, static_cast<uint16_t>(shown));
    m_.writeHalf(tb + TaskBlock::kOffMic, static_cast<uint16_t>(shown));
    m_.writeByte(tb + TaskBlock::kOffStatus, static_cast<uint8_t>(status | TaskBlock::kStatusAbnormalTermination));
    trace_.csp("{}: {} - task {:04X} (task block {:06X}) ends abnormally with MIC {:04X}; tb+32 |= 10 (abnormal "
               "termination), tb+62 and guest 0800 = {:04X}; it continues through system transfer slot 1D",
               who, cause, taskId, tb, shown, shown);
    return enterAbnormalTermination(tb, who);
}

// Abnormal end's task-ending tail, shared by SVC 22 and the supervisor call error
// path: the abending task and its live request block stay current, the
// supervisor call is stamped, and table+145 is entered directly.
bool As36ControlStorageProcessor::enterAbnormalTermination(int tb, const char* who)
{
    const std::string label = fmt::format("{} abnormal end slot 1D", who);
    // The dump, message and resource cleanup before this tail are not
    // modelled; reaching the guest termination program is the disposition.
    int table = directArea_.read(DirectArea::kTransferControlTable);
    int rb = m_.readAddr24(tb + TaskBlock::kOffRequestBlock);
    if (table == 0 || rb == 0) {
        trace_.csp("{}: abnormal end cannot enter slot 1D: table={:04X}, rb={:04X}", who, table, rb);
        return false;
    }

    // The abending task's live frame is the continuation's context.
    enterSavedContext(tb, rb, label);
    SvcRequest continuation;
    continuation.r = 0x04;
    continuation.q = 0x01;
    continuation.inline1 = kAbnormalTerminationTransferId;
    continuation.requestBlock = rb;
    continuation.taskBlock = tb;
    stampRequest(rb, continuation);

    // rb+20..23 becomes the encoded SVC image (the inline byte is stored
    // separately at rb+16); tb+4..5 is cleared and tb+52 advanced.
    m_.writeByte(rb + 20, 0xF4);
    m_.writeByte(rb + RequestBlock::kOffPsr, 0x01);
    m_.writeHalf(tb + TaskBlock::kOffState, 0);
    m_.writeByte(tb + 52, static_cast<uint8_t>(m_.readByte(tb + 52) + 1));
    int entry = table + kTransferControlEntryBytes * kAbnormalTerminationTransferId;
    trace_.csp("{}: abnormal end internal continuation -> transfer table {:04X} + 5 x 1D = {:04X}; task {:04X}, "
               "request block {:04X}",
               who, table, entry, tb, rb);
    bool continued = transferControl(continuation, label, entry, 0);
    if (continued) {
        // The native context assignment succeeded before this transfer on
        // the machine and is recorded in tb+32 bit 01; the per-task
        // continuation is the corresponding native context.
        uint8_t liveStatus = m_.readByte(tb + TaskBlock::kOffStatus);
        m_.writeByte(tb + TaskBlock::kOffStatus, static_cast<uint8_t>(liveStatus | TaskBlock::kStatusNuabContextAssigned));
        pushNativeTransferContinuation(tb, NativeTransferContinuation::AbnormalEnd);
        trace_.csp("{}: abnormal end slot 1D is active for task {:04X}; tb+32 {:02X}->{:02X} (the system-queue-space "
                   "assign succeeded, then OR 01); its nested task termination will return to the native continuation "
                   "instead of re-entering slot 4",
                   who, tb, liveStatus, m_.readByte(tb + TaskBlock::kOffStatus));
        redispatch_ = false;
    }
    return continued;
}

// The supervisor call error exit, which every SVC handler that finds an
// invalid request calls with its own code: it calls abnormal end with
// (current task, 0, code, 0), which takes the general arm with the
// code as the MIC, and, for any code but 4, unwinds the supervisor call,
// which therefore never completes.
bool As36ControlStorageProcessor::supervisorCallError(const SvcRequest& req, int code, const char* who)
{
    return abnormalEnd(req.taskBlock, code, who, fmt::format("the SVC error exit code {}", code));
}

// Binary to packed decimal: everything that shows a MIC to a human runs
// it first, so hex 1F is 0031.
int As36ControlStorageProcessor::hexToDecimal(int v)
{
    int r = 0;
    for (int shift = 12; shift >= 0; shift -= 4) {
        int unit = 1;
        for (int i = 0; i < shift / 4; i++) unit *= 10;
        r |= (v / unit % 10) << shift;
    }
    return r;
}

// Read-only: the terminal-unit-block builder's replacement/clone decision,
// decoded from its configuration record at entry.
void As36ControlStorageProcessor::traceSvtubCloneGate(int old, int cfg)
{
    if (cfg <= 0 || cfg + 21 > m_.backingBytes()) {
        trace_.csp("#SVTUB entry: config record {:06X} is not readable", cfg);
        return;
    }
    uint8_t c0 = m_.readByte(cfg), c3 = m_.readByte(cfg + 3);
    uint8_t c13 = m_.readByte(cfg + 13), c20 = m_.readByte(cfg + 20);
    bool oldReadable = old > 0 && old + 0x84 <= m_.backingBytes();
    uint16_t eye = oldReadable ? m_.readHalf(old) : static_cast<uint16_t>(0);
    bool rebuild = (c20 & 0x01) != 0;
    bool terminal = c3 == 0xC0;
    bool cloneKind = (c0 & 0x01) != 0;
    bool cloneRequested = (c13 & 0x02) != 0;
    bool cloneSuppressed = (c13 & 0x01) != 0;
    const char* decision = !rebuild          ? "1576 exits the rebuild tail; 1054 takes the ordinary build path"
                           : !terminal       ? "+3 != C0: printer path exits before cloning"
                           : !cloneKind      ? "1581 rejects the clone"
                           : !cloneRequested ? "15A3 exits before cloning"
                           : cloneSuppressed ? "15B2 diverts around the clone body"
                                             : "all five pass: clone body at 15B6 is eligible";
    trace_.csp("#SVTUB entry: old {:06X} (eye {:04X}{}), cfg {:06X} +0={:02X} id={:04X} +3={:02X} +13={:02X} +20={:02X}; "
               "gates +20.01={} +3=C0={} +0.01={} +13.02={} +13.01clear={} -> {}",
               old, eye, eye == devices::WorkStationIob::kUnitBlockEyecatcher ? " TU" : eye == 0xD7E4 ? " PU" : "", cfg, c0,
               m_.readHalf(cfg + 1), c3, c13, c20, rebuild ? "y" : "n", terminal ? "y" : "n", cloneKind ? "y" : "n",
               cloneRequested ? "y" : "n", !cloneSuppressed ? "y" : "n", decision);
    std::string sb;
    for (int i = 0; i < 32 && cfg + i < m_.backingBytes(); i++) sb += fmt::format("{:02x}", m_.readByte(cfg + i));
    trace_.csp("#SVTUB entry:   cfg bytes {}", sb);
    if (oldReadable) {
        std::string ob;
        for (int i = 0; i < 16; i++) ob += fmt::format("{:02x}", m_.readByte(old + i));
        trace_.csp("#SVTUB entry:   old bytes {}  +2A={:02X} +7C={:02X} +7E={:02X}", ob, m_.readByte(old + 0x2A),
                   m_.readByte(old + 0x7C), m_.readByte(old + 0x7E));
    }
}

// ---- SVC 52, the relocating loader ------------------------------------------------------

// Index register 2 addresses a 17-byte parameter list (+0..2 disk address,
// +3..4 sectors, +5..7 link address, +8..10 start control address, +11 the
// relocation directory's byte offset, +14..16 the explicit load address);
// inline parameter 1 is a bit mask (0x01 relative, 0x02 to address, 0x04
// fetch, 0x08 system, 0x10 memory resident overlay); the answer is a module
// in storage, optionally relocated, optionally with control passed to it.
// Delayed and NOT privileged, so any program may issue it.
bool As36ControlStorageProcessor::mainStorageRelocatingLoader(SvcRequest& req)
{
    uint8_t type = req.inline1;
    int rb = req.requestBlock;
    int tb = req.taskBlock;

    if ((req.q & ~kLoaderQNotRefreshable) != 0) {
        trace_.csp("SVC 52: Q-byte {:02X} has bits the manual reserves; only bit 6 (0x02, reusable program is not "
                   "refreshable) is defined (3-145)",
                   req.q);
    }
    if ((req.q & kLoaderQNotRefreshable) != 0) {
        trace_.csp("SVC 52: Q bit 6 asks that the reusable program not be refreshable. Reusable-program ownership is not "
                   "modelled, so the request is recorded and the load proceeds");
    }

    if ((type & kLoaderMemoryResidentOverlay) != 0) {
        // This arm resolves the relative address and hands off to the
        // memory resident overlay pool, which is the machine's own native
        // state and not a guest control block; no pool can be sourced.
        trace_.csp("SVC 52: request type {:02X} bit 10 is 'load a memory resident overlay by relative address'. The "
                   "loader resolves the address and calls the overlay-pool routines - the overlay POOL, which lives in "
                   "the A/36 host's own object and not in guest storage. No pool can be sourced",
                   type);
        return false;
    }

    const int listAddress = RequestBlock::readXr2Field(m_, rb);
    uint8_t list[kLoaderPlBytes] = {};
    if (!m_.readGuest24Range(listAddress, list, kLoaderPlBytes)) {
        trace_.csp("SVC 52: the {}-byte parameter list XR2 = {:06X} is not fully mapped",
                   kLoaderPlBytes, listAddress);
        return false;
    }

    const auto addr24 = [&](int at) { return (list[at] << 16) | (list[at + 1] << 8) | list[at + 2]; };
    const auto half = [&](int at) { return (list[at] << 8) | list[at + 1]; };
    int diskAddress = addr24(kLoaderPlDiskAddress);
    int sectors = half(kLoaderPlSectors);
    int linkAddress = addr24(kLoaderPlLinkAddress);
    int startControl = addr24(kLoaderPlStartControl);
    int rldOffset = list[kLoaderPlRldOffset];
    int loadAddress = addr24(kLoaderPlLoadAddress);

    // The relocation base: what the post-processing subtracts from the
    // load address.
    int relocationBase = linkAddress;

    if ((type & kLoaderToAddress) == 0) {
        // Without "to address" the load address is built from the LINK
        // address, and +14..16 is not consulted at all.
        loadAddress = linkAddress;

        if ((type & kLoaderRelativeAddress) != 0) {
            // Only 16 bits of the relative address are kept before the
            // task's base is added.
            relocationBase = linkAddress - m_.readHalf(tb + kTbRelocationFactor);
            diskAddress = (diskAddress & 0xFFFF) + m_.readAddr24(tb + kTbLoaderDiskAddress);
        } else {
            // "Adds the task relocation factor to the module's link-edit
            // address and uses the result as the load address."
            loadAddress = linkAddress + m_.readHalf(tb + kTbRelocationFactor);
        }
    }

    // The "system" types update the task block BEFORE the read; the relative
    // arm jumps straight past this, so a "system" bit on a relative request
    // is not honoured by the machine.
    if ((type & kLoaderSystem) != 0 && (type & kLoaderRelativeAddress) == 0) {
        m_.writeHalf(tb + kTbRelocationFactor, static_cast<uint16_t>(loadAddress - relocationBase));
        m_.writeAddr24(tb + kTbLoaderDiskAddress, diskAddress);
        trace_.csp("SVC 52: system request - task block {:04X} relocation factor := {:04X}, loader disk address := {:06X}",
                   tb, (loadAddress - relocationBase) & 0xFFFF, diskAddress);
    }

    const int bytes = sectors * storage::DiskBackend::kSectorBytes;
    std::vector<std::pair<int, int>> destination;
    if (sectors <= 0) {
        trace_.csp("SVC 52: the parameter list asks for {} sectors; nothing is read", sectors);
        return false;
    }
    if (!m_.guest24Extents(loadAddress, bytes, true, destination)) {
        trace_.csp("SVC 52: the {}-byte load range at {:06X} is not fully mapped", bytes, loadAddress);
        return false;
    }
    const int at = destination.front().first;

    trace_.csp("SVC 52: type {:02X}{}{}{}{} - {} sector(s) from 1-based {} to {:06X} (real {:06X}); link {:06X}, start "
               "control {:06X}",
               type, (type & kLoaderRelativeAddress) != 0 ? " relative" : "", (type & kLoaderToAddress) != 0 ? " to-address" : "",
               (type & kLoaderFetch) != 0 ? " fetch" : " load", (type & kLoaderSystem) != 0 ? " system" : "", sectors,
               diskAddress, loadAddress, at, linkAddress, startControl);

    std::vector<uint8_t> image;
    if (!readModule(diskAddress, sectors, image)) return false;

    // The relocation transient runs when, and only when, the load address
    // differs from the link address, tested on the LOW HALFWORD.
    int delta = (loadAddress - relocationBase) & 0xFFFF;
    if (delta != 0) {
        if (!relocateModule(image, delta, diskAddress, sectors, rldOffset)) return false;
        // The start control address moves with the module.
        startControl = (startControl + delta) & 0xFFFFFF;
    } else {
        trace_.csp("SVC 52: load address {:06X} equals link address {:06X}, so no relocation is required (3-146, and "
                   "the loader's post-processing)",
                   loadAddress, relocationBase);
    }

    // A translated loader destination is a logical byte range, not a promise
    // that its independently mapped page frames are adjacent in main storage.
    // Validate the whole range above, relocate the logical image, then scatter
    // it through the same per-page translation the MSP uses.
    for (const auto& extent : destination)
        invalidateSystemTransientForWrite(extent.first, extent.second, "SVC 52 loader write");
    if (!m_.writeGuest24Range(loadAddress, image.data(), bytes)) {
        trace_.csp("SVC 52: the validated load range at {:06X} became unavailable", loadAddress);
        return false;
    }

    if ((type & kLoaderFetch) != 0) {
        // The same three fields a transfer writes: rb+24 the instruction
        // address, rb+13 the instruction-fetch prefix, rb+7 the
        // direct-operand prefix.
        uint8_t prefix = static_cast<uint8_t>((startControl >> 16) & 0xFF);
        m_.writeHalf(rb + RequestBlock::kOffIar, static_cast<uint16_t>(startControl & 0xFFFF));
        m_.writeByte(rb + RequestBlock::kOffPiar, prefix);
        m_.writeByte(rb + RequestBlock::kOffPdir, prefix);
        trace_.csp("SVC 52: FETCH - control passes to the module's start control address {:06X} (iar {:04X}, piar and pdir "
                   "{:02X})",
                   startControl, startControl & 0xFFFF, prefix);
    }
    return true;
}

// The loader's read: an ordinary read of the module's sectors, issued the
// way SVC 51's get arm issues one.
bool As36ControlStorageProcessor::readModule(int diskAddress, int sectors, std::vector<uint8_t>& image)
{
    if (sectors <= 0) {
        trace_.csp("SVC 52: the parameter list asks for {} sectors; nothing is read", sectors);
        return false;
    }
    long long sector = static_cast<long long>(diskAddress) - 1;   // the wire address is 1-based
    if (sector < 0 || sector + sectors > disk_.sectorCount()) {
        trace_.csp("SVC 52: sectors {}..{} are outside the volume ({})", sector, sector + sectors - 1, disk_.sectorCount());
        return false;
    }
    int bytes = sectors * storage::DiskBackend::kSectorBytes;
    image.resize(static_cast<std::size_t>(bytes));
    for (int i = 0; i < sectors; i++)
        diskRead(sector + i, image.data() + static_cast<std::ptrdiff_t>(i) * storage::DiskBackend::kSectorBytes, "loader");
    return true;
}

// The relocation transient.  The directory is a run-length list of
// displacements on DISK: each byte advances the cursor; hex FD is an error;
// hex 80 advances 128 bytes and relocates nothing; a byte above 0x80
// cancels its own advance, and hex FF among those ends the directory;
// otherwise the HALFWORD ENDING at the cursor is relocated.  The directory
// starts at sector disk address + length, one lower when the parameter
// list's byte offset is non-zero, and is re-read at every 256-byte
// boundary.
bool As36ControlStorageProcessor::relocateModule(std::vector<uint8_t>& image, int delta, int diskAddress, int sectors,
                                                 int rldOffset)
{
    long long sector = static_cast<long long>(diskAddress) + sectors;
    if (rldOffset != 0) sector -= 1;
    sector -= 1;   // the wire address is 1-based

    int cursor = 0;
    int offset = rldOffset;
    uint8_t page[storage::DiskBackend::kSectorBytes] = {};
    long long pageSector = -1;
    int relocated = 0;

    // The directory is a stream with an in-band terminator, so a bound is
    // needed or a corrupt one runs the volume: one byte can cover at most
    // 255 bytes of module.
    int limit = sectors * storage::DiskBackend::kSectorBytes + 2;

    for (int step = 0; step < limit; step++) {
        if (sector < 0 || sector >= disk_.sectorCount()) {
            trace_.csp("SVC 52: the relocation directory runs off the volume at sector {}", sector);
            return false;
        }
        if (pageSector != sector) {
            diskRead(sector, page, "loader page");
            pageSector = sector;
        }
        uint8_t b = page[offset];

        cursor += b;
        if (b == kRldInvalid) {
            trace_.csp("SVC 52: relocation directory byte FD at sector {}+{} - the relocation loader raises an "
                       "error stop",
                       sector, offset);

            return false;
        }

        offset++;
        if (offset >= storage::DiskBackend::kSectorBytes) {
            offset = 0;
            sector++;
        }

        if (b > kRldSkip) {
            cursor -= b;
            if (b == kRldEnd) {
                trace_.csp("SVC 52: relocated {} address(es) by {:04X}", relocated, delta);
                return true;
            }
            continue;
        }
        if (b == kRldSkip) continue;

        if (cursor < 1 || cursor >= static_cast<int>(image.size())) {
            trace_.csp("SVC 52: the relocation cursor left the {}-byte module at +{:X}", image.size(), cursor);
            return false;
        }
        const int value = (image[static_cast<std::size_t>(cursor - 1)] << 8) | image[static_cast<std::size_t>(cursor)];
        const uint16_t relocatedValue = static_cast<uint16_t>(value + delta);
        image[static_cast<std::size_t>(cursor - 1)] = static_cast<uint8_t>(relocatedValue >> 8);
        image[static_cast<std::size_t>(cursor)] = static_cast<uint8_t>(relocatedValue);
        relocated++;
    }
    trace_.csp("SVC 52: the relocation directory has no FF terminator within {} bytes", limit);
    return false;
}

}  // namespace sim36::processors::controlstorage
