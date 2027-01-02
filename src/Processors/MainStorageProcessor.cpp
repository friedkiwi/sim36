#include "Processors/MainStorageProcessor.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include <fmt/format.h>

#include "Processors/MspServiceHost.h"

namespace sim36::processors {

using machine::MachineState;
using machine::MspRegisters;
using CheckStop = MachineState::CheckStop;

namespace {

bool equalsIgnoreCase(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

bool containsIgnoreCase(const std::string& haystack, const std::string& needle)
{
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t k = 0; k < needle.size() && match; ++k)
            if (std::tolower(static_cast<unsigned char>(haystack[i + k])) !=
                std::tolower(static_cast<unsigned char>(needle[k])))
                match = false;
        if (match) return true;
    }
    return false;
}

}  // namespace

// ---- breakpoints ---------------------------------------------------------

void MainStorageProcessor::setBreakpoint(uint16_t address, const std::string& description, bool report)
{
    breakpoints_[address] = description;
    if (report) reportingBreakpoints_.insert(address);
    else reportingBreakpoints_.erase(address);
    // A fresh set means break next time, even if we halted here.
    if (haveResumePastBreak_ && resumePastBreak_ == address) haveResumePastBreak_ = false;
}

bool MainStorageProcessor::clearBreakpoint(uint16_t address)
{
    if (haveResumePastBreak_ && resumePastBreak_ == address) haveResumePastBreak_ = false;
    reportingBreakpoints_.erase(address);
    return breakpoints_.erase(address) != 0;
}

void MainStorageProcessor::recordHistory(uint16_t iar, const Instruction& insn)
{
    if (history_.empty()) history_.resize(kHistoryCapacity);
    HistoryEntry& e = history_[historyNext_];
    e.count = instructions_;
    e.iar = iar;
    e.length = static_cast<uint8_t>(insn.length);
    e.raw = {};
    std::copy_n(insn.raw.begin(), insn.length, e.raw.begin());
    historyNext_ = (historyNext_ + 1) & (kHistoryCapacity - 1);
    if (historyCount_ < kHistoryCapacity) ++historyCount_;
}

std::vector<MainStorageProcessor::HistoryEntry> MainStorageProcessor::history(std::size_t n) const
{
    n = std::min(n, historyCount_);
    std::vector<HistoryEntry> out;
    out.reserve(n);
    const std::size_t first = (historyNext_ + kHistoryCapacity - n) & (kHistoryCapacity - 1);
    for (std::size_t i = 0; i < n; ++i) out.push_back(history_[(first + i) & (kHistoryCapacity - 1)]);
    return out;
}

void MainStorageProcessor::setMemberBreakpoint(uint16_t address, uint16_t offset, const std::string& member,
                                               const std::string& description)
{
    std::vector<MemberBreakpoint>& list = memberBreakpoints_[address];
    MemberBreakpoint bp;
    bp.address = address;
    bp.offset = offset;
    bp.member = member;
    bp.description = description;
    bool replaced = false;
    for (MemberBreakpoint& existing : list)
        if (equalsIgnoreCase(existing.member, member)) { existing = bp; replaced = true; break; }
    if (!replaced) list.push_back(bp);
    if (haveResumePastBreak_ && resumePastBreak_ == address) haveResumePastBreak_ = false;
}

bool MainStorageProcessor::clearMemberBreakpoint(uint16_t address, const std::string& member)
{
    auto it = memberBreakpoints_.find(address);
    if (it == memberBreakpoints_.end()) return false;
    std::size_t before = it->second.size();
    it->second.erase(std::remove_if(it->second.begin(), it->second.end(),
                                    [&](const MemberBreakpoint& x) { return equalsIgnoreCase(x.member, member); }),
                     it->second.end());
    bool removed = it->second.size() != before;
    if (it->second.empty()) memberBreakpoints_.erase(it);
    if (removed && haveResumePastBreak_ && resumePastBreak_ == address) haveResumePastBreak_ = false;
    return removed;
}

void MainStorageProcessor::clearAllBreakpoints()
{
    breakpoints_.clear();
    reportingBreakpoints_.clear();
    memberBreakpoints_.clear();
    haveResumePastBreak_ = false;
}

std::vector<MainStorageProcessor::MemberBreakpoint> MainStorageProcessor::memberBreakpoints() const
{
    std::vector<MemberBreakpoint> all;
    for (const auto& kv : memberBreakpoints_) all.insert(all.end(), kv.second.begin(), kv.second.end());
    return all;
}

void MainStorageProcessor::applyPatchesAt(uint16_t iar)
{
    if (patches_.empty()) return;
    auto it = patches_.find(iar);
    if (it == patches_.end()) return;
    for (const IarPatch& p : it->second) {
        switch (p.kind) {
            case 0: m_.writeByte(p.a, static_cast<uint8_t>(p.v)); break;
            case 1: m_.writeHalf(p.a, static_cast<uint16_t>(p.v)); break;
            case 2: m_.msp.wr[p.a & 0xF] = static_cast<uint16_t>(p.v); break;
            case 3: m_.msp.xr1 = static_cast<uint16_t>(p.v); break;
            case 4: m_.msp.xr2 = static_cast<uint16_t>(p.v); break;
            default: break;
        }
        trace_.msp(iar, "PATCH @{:04X}: kind {} target {:04X} := {:04X} (continues)", iar, p.kind, p.a, p.v);
    }
}

bool MainStorageProcessor::atActiveBreakpoint(uint16_t iar, std::string& description)
{
    description.clear();
    if (breakpoints_.empty() && memberBreakpoints_.empty()) return false;
    auto ordinary = breakpoints_.find(iar);

    auto qualified = memberBreakpoints_.find(iar);
    if (qualified != memberBreakpoints_.end() && memberNameResolver) {
        const std::string active = memberNameResolver();
        for (const MemberBreakpoint& x : qualified->second) {
            if (!equalsIgnoreCase(x.member, active) || x.member.empty()) continue;
            if (haveResumePastBreak_ && resumePastBreak_ == iar) { haveResumePastBreak_ = false; return false; }
            description = x.description.empty() ? fmt::format("{}+{:04X}", x.member, x.offset)
                                                : fmt::format("{}+{:04X}: {}", x.member, x.offset, x.description);
            return true;
        }
    }

    if (ordinary == breakpoints_.end()) return false;
    // Filter by module BEFORE the step-past bookkeeping, so a non-target
    // module hitting the same aliased IAR neither halts nor consumes the flag.
    if (!breakMemberFilter.empty() && memberResolver) {
        if (!containsIgnoreCase(memberResolver(), breakMemberFilter)) return false;
    }
    if (haveResumePastBreak_ && resumePastBreak_ == iar) { haveResumePastBreak_ = false; return false; }
    description = ordinary->second;
    return true;
}

// ---- state -----------------------------------------------------------------

void MainStorageProcessor::reset()
{
    m_.msp.reset();
    stopped_ = false;
    stopReason_.clear();
    stoppedAtBreakpoint_ = false;
    m_.noteCheckStop(CheckStop::None);
    atPreemptionPoint_ = true;
    instructions_ = 0;
    iarWritten_ = false;
    // A breakpoint the last run stopped at must stop the next one too.
    haveResumePastBreak_ = false;
    lastBreakpointDescription_.clear();
}

void MainStorageProcessor::restoreCheckpoint(bool stopped, const std::string& reason, long long instructions,
                                             bool atPreemptionPoint)
{
    stopped_ = stopped;
    stopReason_ = reason;
    stoppedAtBreakpoint_ = false;
    m_.noteCheckStop(CheckStop::None);
    instructions_ = instructions;
    atPreemptionPoint_ = atPreemptionPoint;
    iarWritten_ = false;
    haveResumePastBreak_ = false;
    lastBreakpointDescription_.clear();
}

void MainStorageProcessor::stop(const std::string& why, CheckStop check)
{
    stopped_ = true;
    m_.noteCheckStop(check);
    stopReason_ = why;
    stoppedAtBreakpoint_ = false;
    // A deferred trace exists to be read at the stop it was armed for.
    trace_.flushDeferred(why);
}

// An addressing exception: a reference outside guest storage.  A program
// check (SA21-9436 2-6), reported under the `src` category before the stop.
void MainStorageProcessor::stopAddressing()
{
    const std::string message = m_.faultMessage();
    m_.clearFault();
    m_.reportCheck("program check - addressing exception", 0x0000, fmt::format("at IAR {:04X}: {}", m_.msp.iar, message));
    stop(message, CheckStop::Program);
}

// A reference the control processor made outside main storage while it
// serviced an SVC or XFER.  The access returned zero or was dropped, so the
// service ran on values the machine never held; the step that recorded it
// is gone by the next instruction, which clears the record.  That is a
// machine check, not a guest program check: stop and name the call.
bool MainStorageProcessor::stopOnServiceFault(const std::string& call, bool serviced)
{
    if (!m_.faulted()) return false;
    const std::string message = m_.faultMessage();
    m_.clearFault();
    std::string refusal;
    if (!serviced) {
        const std::string why = csp_.lastRefusal();
        refusal = why.empty() ? std::string("; the call was also refused") : "; the call was also refused:\n  " + why;
    }
    m_.reportCheck("machine check: storage fault in the control storage processor", 0x1000,
                   fmt::format("{} ({}): {}{}", call, csp_.modelName(), message, refusal));
    stop(fmt::format("{}: the {} control storage processor faulted while servicing it: {}{}", call, csp_.modelName(),
                     message, refusal),
         CheckStop::Processor);
    return true;
}

std::string MainStorageProcessor::protectionStop() const
{
    return fmt::format(
        "{}; PMR {:02X}, PACT iar {:02X}; task terminated, no other task ready",
        protectionFault_.message(), m_.msp.pmr(), m_.msp.pactIar);
}

// Deliver a storage-protection violation to the control processor as the
// level 5 interrupt SA21-9436 1-30 specifies.  If a survivor was dispatched
// the MSP has already been repointed at it, so this step ends without
// retiring the faulting instruction.  If nothing is runnable, the machine
// stops.
bool MainStorageProcessor::recoverProtection(bool decoded)
{
    // The hardware suppresses the instruction: the IAR stays on it.
    if (hw_) return hardwareStop(MspStopCause::StorageException, instructionIar_, 0, decoded);
    const MspEventOutcome outcome = csp_.onStorageException(protectionFault_.address, protectionFault_.forWrite);
    if (outcome == MspEventOutcome::Resume) {
        atPreemptionPoint_ = true;   // a task switch is an architected preemption point
        return true;
    }
    if (outcome == MspEventOutcome::Level5Pending)
        return deferredWithoutSurfaces(fmt::format("storage exception at {:04X}", instructionIar_));
    stop(protectionStop(), CheckStop::Program);
    return false;
}

// The operations only a privileged program may use: LPMR (SA21-9436 3-34),
// and A, LA, L, ST and S when the Q-byte selects a PACT register (3-10,
// 3-32, 3-36, 3-47, 3-49).
bool MainStorageProcessor::isPrivileged(const Instruction& insn)
{
    switch (insn.operation) {
        case Operation::LPMR: return true;
        case Operation::A:
        case Operation::LA:
        case Operation::L:
        case Operation::ST:
        case Operation::S: return threeByteForm(insn.q);
        default: return false;
    }
}

// The execution is inhibited and a storage exception check occurs (3-34),
// the level 5 interrupt a protected page raises.
bool MainStorageProcessor::refuseUnprivileged(const Instruction& insn)
{
    const auto at = static_cast<uint16_t>(insn.address);
    // The hardware suppresses the instruction and latches a storage
    // exception (SB5 01, SY31-9035 10-560).
    if (hw_) return hardwareStop(MspStopCause::StorageException, at, 0, true);
    const MspEventOutcome outcome = csp_.onStorageException(at, false, StorageExceptionCause::UnprivilegedOperation);
    if (outcome == MspEventOutcome::Resume) {
        atPreemptionPoint_ = true;
        return true;
    }
    if (outcome == MspEventOutcome::Level5Pending)
        return deferredWithoutSurfaces(fmt::format("{} at {:04X} while not privileged", insn.mnemonic, at));
    stop(fmt::format("{} q={:02X} at {:04X} while not privileged; task terminated, no other task ready",
                     insn.mnemonic, insn.q, at),
         CheckStop::Program);
    return false;
}

// `what` names the refused encoding.  The A/36 dispatcher turns the escape
// into error 15 only when rb+0x30 bit 0 is set; otherwise it re-enters the
// interpreter at the next encoded instruction.
bool MainStorageProcessor::invalidOpcode(const Instruction& insn, int fetch, const std::string& what)
{
    const int iar = insn.address;
    const int logicalPage = iar >> MachineState::kPageShift;
    const uint16_t atr = m_.atr[taskAtrBase_ + logicalPage];
    trace_.msp(iar, "{}; PIAR {:02X}, logical page {:02X}, ATR {:04X}, physical fetch {:06X}", what, m_.msp.pactIar,
               logicalPage, atr, fetch);
    // The hardware leaves the IAR on the instruction (ASSUMED) and raises
    // level 5 with SB2 80 (I-03).
    if (hw_) return hardwareStop(MspStopCause::InvalidInstruction, static_cast<uint16_t>(iar), 0, true);
    const uint16_t resumeIar = static_cast<uint16_t>((iar + insn.length) & 0xFFFF);
    m_.msp.iar = resumeIar;
    const MspEventOutcome outcome = csp_.onInvalidInstruction(resumeIar);
    if (outcome == MspEventOutcome::Level5Pending) return deferredWithoutSurfaces(fmt::format("{} at {:04X}", what, iar));
    if (outcome == MspEventOutcome::Resume) {
        ++instructions_;
        atPreemptionPoint_ = true;
        trace_.msp(iar, "{}: burst exit; resume at {:04X}", what, resumeIar);
        return true;
    }
    m_.reportCheck("program check - unassigned opcode", 0x0000,
                   fmt::format("opcode {:02X} at {:04X}, PIAR {:02X}, ATR[{:02X}]={:04X}, physical {:06X}{}",
                               insn.opcode, iar, m_.msp.pactIar, logicalPage, atr, fetch,
                               insn.opcode == 0 && iar == 0 ? " (branch-to-0)" : ""));
    stop(fmt::format("{} at {:04X} (PIAR {:02X}, ATR[{:02X}]={:04X}, physical {:06X})", what, iar, m_.msp.pactIar,
                     logicalPage, atr, fetch),
         CheckStop::Program);
    return false;
}

bool MainStorageProcessor::finishAbort()
{
    const Abort a = abort_;
    abort_ = Abort::None;
    if (a == Abort::Protection) { m_.clearFault(); return recoverProtection(); }
    stopAddressing();
    return false;
}

// ---- decode ----------------------------------------------------------------

namespace {

// What the opcode alone says about an instruction.  The length of an SVC
// also depends on its R byte.
struct OpcodeShape {
    Operation operation = Operation::Invalid;
    uint8_t width1 = 0, width2 = 0, length = 0;
    bool svc = false;
    const char* mnemonic = nullptr;
};

const std::array<OpcodeShape, 256> kShapes = [] {
    std::array<OpcodeShape, 256> table{};
    for (std::size_t i = 0; i < table.size(); ++i) {
        const auto opcode = static_cast<uint8_t>(i);
        OpcodeShape& s = table[i];
        int w1, w2;
        InstructionSet::operandWidths(opcode, w1, w2);
        s.operation = InstructionSet::operation(opcode);
        s.width1 = static_cast<uint8_t>(w1);
        s.width2 = static_cast<uint8_t>(w2);
        s.length = static_cast<uint8_t>(InstructionSet::length(opcode));
        s.svc = InstructionSet::isSvc(opcode);
        s.mnemonic = InstructionSet::name(s.operation);
    }
    return table;
}();

}  // namespace

int MainStorageProcessor::encodedLength(const uint8_t* bytes)
{
    const OpcodeShape& shape = kShapes[bytes[0]];
    return shape.svc ? InstructionSet::length(bytes[0], bytes[2]) : shape.length;
}

void MainStorageProcessor::decodeBytes(const uint8_t* bytes, Instruction& insn)
{
    const OpcodeShape& shape = kShapes[bytes[0]];
    insn.opcode = bytes[0];
    insn.q = bytes[1];
    insn.length = encodedLength(bytes);
    insn.operation = shape.operation;
    insn.mnemonic = shape.mnemonic;
    std::memcpy(insn.raw.data(), bytes, InstructionSet::kMaxLength);

    const uint8_t* p = bytes + 2;
    const auto operand = [&p](int width) {
        const int value = width == 2 ? (p[0] << 8) | p[1] : p[0];
        p += width;
        return value;
    };
    if (shape.width1 > 0) insn.operand1 = operand(shape.width1);
    if (shape.width2 > 0) insn.operand2 = operand(shape.width2);
}

template <typename ByteAt>
Instruction MainStorageProcessor::decodeFrom(ByteAt&& byteAt)
{
    std::array<uint8_t, InstructionSet::kMaxLength> bytes{};
    bytes[0] = byteAt(0);
    bytes[1] = byteAt(1);
    if (InstructionSet::isSvc(bytes[0])) bytes[2] = byteAt(2);
    const int length = std::min(encodedLength(bytes.data()), InstructionSet::kMaxLength);
    for (int i = 2; i < length; ++i) bytes[static_cast<std::size_t>(i)] = byteAt(i);
    Instruction insn;
    decodeBytes(bytes.data(), insn);
    return insn;
}

Instruction MainStorageProcessor::decodeHistory(const HistoryEntry& e)
{
    Instruction insn = decodeFrom([&](int i) -> uint8_t {
        return i < InstructionSet::kMaxLength ? e.raw[static_cast<std::size_t>(i)] : uint8_t{0};
    });
    insn.address = e.iar;
    return insn;
}

Instruction MainStorageProcessor::decode(int address)
{
    Instruction insn = decodeFrom([&](int i) { return m_.readByte(address + i); });
    insn.address = address;
    return insn;
}

// Translation is by 2K page (SA21-9436 1-30), and a task's consecutive
// logical pages need not be consecutive in real storage.  An instruction
// that crosses a page boundary therefore takes its tail from the frame of
// the next logical page.  That page is translated only if the instruction
// reaches it, so one that ends at the boundary cannot fault on it.
bool MainStorageProcessor::fetchInstruction(uint16_t iar, int real, Instruction& insn)
{
    const int inPage = MachineState::kPageBytes - (iar & (MachineState::kPageBytes - 1));
    if (inPage >= InstructionSet::kMaxLength) {
        if (m_.inRange(real, InstructionSet::kMaxLength)) decodeBytes(m_.raw() + real, insn);
        else insn = decode(real);
    } else {
        bool readable = true;
        int tail = -1;
        insn = decodeFrom([&](int i) -> uint8_t {
            if (i < inPage) return m_.readByte(real + i);
            if (tail < 0 && readable)
                readable = m_.resolve(static_cast<uint16_t>(iar + inPage), m_.msp.pactIar, taskAtrBase_, false, tail,
                                      &protectionFault_);
            return readable ? m_.readByte(tail + i - inPage) : uint8_t{0};
        });
        if (!readable) return false;
    }
    insn.address = iar;
    return true;
}

// The PACT register is selected by the ADDRESSING MODE, not by which
// operand it is: each mode independently picks PDIR, PXR1 or PXR2, and the
// instruction fetch goes under PIAR.
uint16_t MainStorageProcessor::logical(OperandMode mode, int value, uint8_t& pact) const
{
    switch (mode) {
        case OperandMode::Direct: pact = m_.msp.pactDir; return static_cast<uint16_t>(value);
        case OperandMode::Xr1: pact = m_.msp.pactXr1; return static_cast<uint16_t>((m_.msp.xr1 + value) & 0xFFFF);
        case OperandMode::Xr2: pact = m_.msp.pactXr2; return static_cast<uint16_t>((m_.msp.xr2 + value) & 0xFFFF);
        default:
            // ARR-relative: the ARR has no PACT companion (SA21-9436 3-26).
            pact = m_.msp.pactDir;
            return static_cast<uint16_t>((m_.msp.arr + value) & 0xFFFF);
    }
}

bool MainStorageProcessor::effective(uint16_t address, uint8_t pact, int& real)
{
    if (m_.resolve(address, pact, taskAtrBase_, false, real, &protectionFault_)) return true;
    abort_ = Abort::Protection;
    return false;
}

// ---- execute ---------------------------------------------------------------

bool MainStorageProcessor::step()
{
    if (!hw_) return execute();
    return hardwareStep();
}

MspHardwareControl& MainStorageProcessor::enableHardwareSurfaces(MspCardGeneration generation)
{
    if (!hw_) hw_ = std::make_unique<MspHardware>(*this, m_, generation);
    return *hw_;
}

namespace {

const char* stopCauseName(MspStopCause cause)
{
    switch (cause) {
        case MspStopCause::SupervisorCall: return "supervisor call";
        case MspStopCause::ExtendedControlStore: return "F5 transfer";
        case MspStopCause::InvalidInstruction: return "instruction not performed";
        case MspStopCause::StorageException: return "storage exception";
        case MspStopCause::AddressCompare: return "MS address compare";
        case MspStopCause::SoftStop: return "soft stop";
        case MspStopCause::StepStop: return "step stop";
        case MspStopCause::Reset: return "MSP reset";
        case MspStopCause::RegisterParity: return "register parity check";
        case MspStopCause::RegisterDataParity: return "register data parity check";
        case MspStopCause::None: break;
    }
    return "stop";
}

}  // namespace

// One instruction with the hardware surfaces on.  The stops that come at
// the end of an instruction are taken here, in the order the research's
// MSP model takes them: an address compare hit, then the step mode, then
// the soft stop.
bool MainStorageProcessor::hardwareStep()
{
    if (stopped_) return false;
    compareHit_ = false;
    branchTaken_ = false;
    iarWritten_ = false;
    if (!execute() || stopped_) return false;
    // An address compare stop leaves the IAR past the instruction (INFERRED).
    if (compareHit_) return hardwareStop(MspStopCause::AddressCompare, m_.msp.iar, 0, true);
    if (hw_->stepMode()) return hardwareStop(MspStopCause::StepStop, m_.msp.iar, 0, true);
    // The soft stop (SB1 04) follows only an instruction that loaded the
    // IAR - a taken BC or JC, or L, LA, A or S with an IAR selector - and
    // not when the next instruction is an SVC, whose own stop is taken at
    // its fetch (C-06; INFERRED from IBM's soft stop test).  The native
    // preemption points (atPreemptionPoint) are wider and are not used here.
    if (hw_->softStopEnabled() && (iarWritten_ || branchTaken_) && !nextIsSupervisorCall())
        return hardwareStop(MspStopCause::SoftStop, m_.msp.iar, 0, true);
    return true;
}

bool MainStorageProcessor::nextIsSupervisorCall()
{
    int real = 0;
    if (!m_.resolve(m_.msp.iar, m_.msp.pactIar, taskAtrBase_, false, real)) return false;
    if (!m_.inRange(real, 1)) return false;
    return InstructionSet::isSvc(m_.readByte(real));
}

// Hardware mode: an operand indexed through XR1 or XR2 while a byte of
// that register has bad parity (section 18.4, INFERRED).  The instruction
// is suppressed and the IAR stays on it (ASSUMED).
bool MainStorageProcessor::indexesThroughBadRegister(const Instruction& insn) const
{
    OperandMode m1, m2;
    InstructionSet::modes(insn.opcode, m1, m2);
    const auto bad = [&](OperandMode m) {
        return (m == OperandMode::Xr1 && hw_->indexRegisterBadParity(1)) ||
               (m == OperandMode::Xr2 && hw_->indexRegisterBadParity(2));
    };
    return bad(m1) || bad(m2);
}

// Hardware mode: ST of a register one of whose bytes has bad parity
// (section 18.4, INFERRED for XR1; the other registers by analogy, ASSUMED).
bool MainStorageProcessor::storesBadRegister(const Instruction& insn) const
{
    if (insn.operation != Operation::ST) return false;
    uint16_t reg = 0;
    switch (insn.q) {
        case 0x01: case 0x03: case 0x41: case 0xA1: reg = MspHardwareControl::kRegXr1; break;
        case 0x02: case 0x42: case 0xA2: reg = MspHardwareControl::kRegXr2; break;
        case 0x08: case 0x43: reg = MspHardwareControl::kRegArr; break;
        case 0x44: case 0x45: case 0x46: case 0x47: reg = static_cast<uint16_t>(0x71 + 2 * (insn.q - 0x44)); break;
        default: return false;
    }
    return hw_->registerBadParity(reg);
}

bool MainStorageProcessor::hardwareStop(MspStopCause cause, uint16_t iarAfter, uint8_t r, bool latchOpcode)
{
    m_.msp.iar = iarAfter;
    atPreemptionPoint_ = true;
    hw_->recordStop(cause, instructionOp_, instructionQ_, r, instructionIar_, latchOpcode,
                    instructions_ - hw_->instructionsAtStart());
    stop(fmt::format("{} at {:04X}: the MSP stopped itself and requested level 5", stopCauseName(cause),
                     instructionIar_));
    switch (csp_.onHardwareStop(cause)) {
        case MspEventOutcome::Resume:
            stopped_ = false;
            stopReason_.clear();
            return true;
        case MspEventOutcome::Level5Pending: return false;
        case MspEventOutcome::MachineStop: break;
    }
    const std::string why = csp_.lastRefusal();
    stop(fmt::format("{} at {:04X}: the {} control storage processor stopped the machine{}", stopCauseName(cause),
                     instructionIar_, csp_.modelName(), why.empty() ? std::string() : ":\n  " + why));
    return false;
}

bool MainStorageProcessor::deferredWithoutSurfaces(const std::string& call)
{
    stop(fmt::format("{}: the {} control storage processor deferred it, but the MSP's hardware surfaces are off",
                     call, csp_.modelName()));
    return false;
}

bool MainStorageProcessor::execute()
{
    if (stopped_) return false;
    const int iar = m_.msp.iar;
    instructionIar_ = static_cast<uint16_t>(iar);
    abort_ = Abort::None;
    m_.clearFault();

    if (hooked()) {
        // Patch-on-reach fires BEFORE the breakpoint check and BEFORE the fetch.
        applyPatchesAt(static_cast<uint16_t>(iar));

        // Halt BEFORE the fetch when the IAR reaches a breakpoint, so the
        // operator inspects storage exactly as it stands on entry.
        std::string bpDescription;
        if (atActiveBreakpoint(static_cast<uint16_t>(iar), bpDescription)) {
            if (reportingBreakpoints_.count(static_cast<uint16_t>(iar)) != 0) {
                // A reporting breakpoint tells and runs on (section 17.6).
                if (onBreakpointReport) onBreakpointReport(static_cast<uint16_t>(iar), bpDescription);
            } else {
                haveResumePastBreak_ = true;
                resumePastBreak_ = static_cast<uint16_t>(iar);
                lastBreakpointDescription_ = bpDescription;
                stop(fmt::format("breakpoint at {:04X}{}", iar, bpDescription.empty() ? "" : " (" + bpDescription + ")"));
                stoppedAtBreakpoint_ = true;
                return false;
            }
        }

        if (onBeforeInstruction) onBeforeInstruction(static_cast<uint16_t>(iar));
    }

    // Instruction fetch goes through PIAR, its own addressing path.  The IAR
    // itself stays LOGICAL; only the read is resolved.
    int fetch = 0;
    if (!m_.resolve(static_cast<uint16_t>(iar), m_.msp.pactIar, taskAtrBase_, false, fetch, &protectionFault_))
        return recoverProtection(false);
    Instruction insn;
    if (!fetchInstruction(static_cast<uint16_t>(iar), fetch, insn)) {
        m_.clearFault();
        return recoverProtection(false);
    }
    if (m_.faulted()) { stopAddressing(); return false; }
    instructionOp_ = insn.opcode;
    instructionQ_ = insn.q;
    // `trace history` (section 17.6): one relaxed flag test while it is off.
    if (trace_.on(monitor::TraceHistory)) recordHistory(static_cast<uint16_t>(iar), insn);
    if (compareArmed_) {
        // Each byte is compared at its own real address: an instruction that
        // crosses a page edge has its tail in the next page's frame.
        for (int i = 0; i < insn.length; ++i) {
            const uint16_t logicalByte = static_cast<uint16_t>(iar + i);
            int real = fetch + i;
            if ((logicalByte >> MachineState::kPageShift) != (iar >> MachineState::kPageShift))
                m_.resolve(logicalByte, m_.msp.pactIar, taskAtrBase_, false, real, nullptr);
            compareAccess(logicalByte, real, MspHardwareControl::kCcrInhibitFetch);
        }
    }

    if (!insn.valid()) {
        // The A/36 interpreter has already decoded the high-nibble
        // addressing modes before the low-nibble operation dispatch reaches
        // the unassigned slot.  Its next-instruction register therefore names
        // the next encoded instruction, just as it does after a valid
        // operation.  BASIC uses unassigned encodings in generated fragments
        // as burst exits to the A/36 host;
        // advancing by the encoded length is what carries 0475 -> 047B and
        // then 047B -> 0480 in BLPAE's execution slot.
        const std::string what = fmt::format("unassigned opcode {:02X}", insn.opcode);
        return invalidOpcode(insn, fetch, what);
    }

    // Rendering the instruction is the costliest part of a step, so it is
    // done only when the line will be written.
    if (trace_.on(monitor::TraceMsp)) trace_.msp(iar, "{}", insn.toString());
    if (trace_.isnOn() && memberMatchesTraceFilter()) {
        // Emitted BEFORE execution so every instruction is logged; the
        // registers are the state ENTERING the instruction.
        const MspRegisters& rg = m_.msp;
        trace_.isn("{:04X} {:<22} ARR={:04X} XR1={:02X}:{:04X} XR2={:02X}:{:04X} DIR={:02X} IAR={:02X} PSR={:02X} WR6={:04X}",
                   iar, insn.toString(), rg.arr, rg.pactXr1, rg.xr1, rg.pactXr2, rg.xr2, rg.pactDir, rg.pactIar,
                   rg.psr(), rg.wr[6]);
    }
    // Before the operands: the instruction is suppressed, so nothing it names
    // may be touched or raise a check of its own.  An unprivileged LPMR whose
    // Q-byte is also invalid is refused here; the manual gives both rules but
    // not which check comes first (SA21-9436 3-34), so that order is
    // unconfirmed.
    if (!m_.msp.privileged() && isPrivileged(insn)) return refuseUnprivileged(insn);

    const int next = (iar + insn.length) & 0xFFFF;
    nextIar_ = static_cast<uint16_t>(next);
    if (hw_ && indexesThroughBadRegister(insn)) return hardwareStop(MspStopCause::RegisterParity, static_cast<uint16_t>(iar), 0, true);
    if (hw_ && storesBadRegister(insn)) return hardwareStop(MspStopCause::RegisterDataParity, static_cast<uint16_t>(iar), 0, true);
    atPreemptionPoint_ = false;
    iarWritten_ = false;

    OperandMode m1, m2;
    InstructionSet::modes(insn.opcode, m1, m2);
    if (insn.operand1) op1Logical_ = logical(m1, *insn.operand1, op1Pact_);
    if (insn.operand2) op2Logical_ = logical(m2, *insn.operand2, op2Pact_);
    const Operation op = insn.operation;
    // Control-flow instructions (BC, JC, SVC, XFER, LPMR) and LA do not use a
    // resolved storage address: a branch target, inline parameters, an
    // immediate PMR value or a computed address.  Resolving them through
    // the ATRs is wrong and FAULTS when ARR + the displacement lands in a
    // protected page.
    if ((insn.opcode & 0xF0) != 0xF0 && op != Operation::BC && op != Operation::LA) {
        if (insn.operand1 && !effective(op1Logical_, op1Pact_, op1Real_)) return finishAbort();
        if (insn.operand2 && !effective(op2Logical_, op2Pact_, op2Real_)) return finishAbort();
    }

    switch (op) {
        case Operation::SVC: return executeSvc(insn, next);
        case Operation::MVC: moveCharacters(insn.q); break;
        case Operation::MVI: writeOperand(true, 0, insn.q); break;
        case Operation::CLC: compareCharacters(insn.q); break;
        case Operation::CLI: compareImmediate(insn.q); break;
        case Operation::ALC: addLogical(insn.q, false); break;
        case Operation::SLC: addLogical(insn.q, true); break;
        case Operation::SLI: subtractLogicalImmediate(insn.q); break;
        case Operation::TBN: testBits(insn.q, true); atPreemptionPoint_ = true; break;
        case Operation::TBF: testBits(insn.q, false); atPreemptionPoint_ = true; break;
        case Operation::SBN: { uint8_t v = readOperand(true, 0); writeOperand(true, 0, static_cast<uint8_t>(v | insn.q)); break; }
        case Operation::SBF: { uint8_t v = readOperand(true, 0); writeOperand(true, 0, static_cast<uint8_t>(v & ~insn.q)); break; }
        case Operation::MVX: moveHex(insn.q); break;
        case Operation::ZAZ: zeroAndAddZoned(insn.q); break;
        case Operation::AZ: addZoned(insn.q, false); break;
        case Operation::SZ: addZoned(insn.q, true); break;
        case Operation::SRC: shiftRightCharacter(insn.q); break;
        case Operation::ED: edit(insn.q); break;
        case Operation::ITC: insertAndTestCharacters(insn.q); break;
        case Operation::XFER: return transfer(insn);
        case Operation::LPMR: return loadProgramModeRegister(insn, next, fetch);
        case Operation::L: loadRegister(insn.q); break;
        case Operation::ST: storeRegister(insn.q); break;
        case Operation::A: addToRegister(insn.q, false); break;
        case Operation::S: addToRegister(insn.q, true); break;
        case Operation::LA: {
            // LA follows SA21-9436 3-31 literally: the direct form catenates PDIR
            // to the two immediate bytes, the indexed forms catenate PXR1/PXR2 to
            // the 16-bit sum, and neither resolves through the ATRs.
            OperandMode lam = insn.operand2 ? m2 : m1;
            int lav = insn.operand2 ? *insn.operand2 : *insn.operand1;
            uint8_t lapact;
            uint16_t lalog = logical(lam, lav, lapact);
            loadAddress(insn.q, (lapact << 16) | lalog);
            atPreemptionPoint_ = true;
            break;
        }
        case Operation::BC:
            // BC stays logical: its operand is a branch target and PIAR
            // translates it on the next fetch.
            return branchOnCondition(insn, next, insn.operand2 ? op2Logical_ : op1Logical_);
        case Operation::JC: return jumpOnCondition(insn, next);
        case Operation::Invalid:
        default:
            trace_.msp(iar, "{}: execution not implemented", insn.mnemonic);
            stop(fmt::format("{} not implemented at {:04X}", insn.mnemonic, iar));
            return false;
    }

    if (abort_ != Abort::None) return finishAbort();
    if (m_.faulted()) { stopAddressing(); return false; }

    // An instruction whose Q-byte selected the IAR has already branched:
    // `LA q=10 <addr>` is the machine's unconditional branch.
    if (!iarWritten_) {
        m_.msp.iar = static_cast<uint16_t>(next);
    } else if (trace_.flowOn()) {
        const std::string mem = memberResolver ? memberResolver() : std::string();
        trace_.flow("{:04X} -> {:04X}  {:<4}{}", iar, m_.msp.iar, insn.mnemonic, mem.empty() ? "" : "  " + mem);
    }
    ++instructions_;
    return true;
}

bool MainStorageProcessor::memberMatchesTraceFilter()
{
    if (traceMemberFilter.empty() || !memberResolver) return true;
    return containsIgnoreCase(memberResolver(), traceMemberFilter);
}

bool MainStorageProcessor::executeSvc(const Instruction& insn, int next)
{
    const uint8_t r = insn.rawLength() > 2 ? insn.raw[2] : 0;
    if (hw_) {
        // F4 Q R: the MSP stops with the IAR past the R byte; the CSP reads
        // the inline bytes and steps over them (I-03).  INFERRED.
        ++instructions_;
        return hardwareStop(MspStopCause::SupervisorCall, static_cast<uint16_t>((insn.address + 3) & 0xFFFF), r, true);
    }
    controlstorage::SvcRequest req;
    req.r = r;
    req.q = insn.q;
    req.inline1 = insn.rawLength() > 3 ? insn.raw[3] : 0;
    req.inline2 = insn.rawLength() > 4 ? insn.raw[4] : 0;
    req.inline3 = insn.rawLength() > 5 ? insn.raw[5] : 0;
    req.dispatch = csp_.classify(r);
    req.sourceIar = static_cast<uint16_t>(insn.address);
    if (memberResolver && (trace_.flags.load(std::memory_order_relaxed) != monitor::TraceNone || csp_.recordsSourceMember(r)))
        req.sourceMember = memberResolver();
    // Control returns immediately after the last byte of the instruction.
    m_.msp.iar = static_cast<uint16_t>(next);
    const MspEventOutcome outcome = csp_.onSupervisorCall(req);
    const bool serviced = outcome == MspEventOutcome::Resume;
    ++instructions_;
    atPreemptionPoint_ = true;      // SVC is an architectural preemption point

    if (stopOnServiceFault(fmt::format("SVC {:02X} at {:04X}", r, insn.address), serviced)) return false;
    if (outcome == MspEventOutcome::Level5Pending)
        return deferredWithoutSurfaces(fmt::format("SVC {:02X} at {:04X}", r, insn.address));

    // A call the control processor could not service must STOP the machine;
    // continuing runs phase 1 on state the supervisor never produced.  The
    // step that actually refused is named, not merely the R-byte.
    if (!serviced) {
        const std::string why = csp_.lastRefusal();
        const std::string tail = why.empty() ? std::string("; no reason given")
                                             : ":\n  " + why;
        m_.reportCheck("SVC not serviced", 0x1000,
                       fmt::format("SVC {:02X} at {:04X} ({}){}", r, insn.address, csp_.modelName(), tail));
        stop(fmt::format("SVC {:02X} at {:04X} refused by the {} control storage processor{}",
                         r, insn.address, csp_.modelName(), tail),
             CheckStop::Processor);
        return false;
    }
    return true;
}

// ---- operations ------------------------------------------------------------
// The Q-byte is a length, decremented as the instruction runs, so a Q of zero
// moves one byte.  Operands of every multi-byte instruction (ALC, AZ, CLC,
// ED, MVC, SLC, SZ, ZAZ) are addressed by their RIGHTMOST byte: a field of
// length L at address A occupies A-L+1 through A, and processing runs right
// to left.

uint8_t* MainStorageProcessor::field(bool first, int length)
{
    const uint16_t right = first ? op1Logical_ : op2Logical_;
    if ((right & (MachineState::kPageBytes - 1)) < length - 1) return nullptr;
    if (abort_ != Abort::None || compareArmed_ || m_.writesObserved()) return nullptr;
    // execute() has translated the rightmost byte; the rest is in its page.
    const int real = first ? op1Real_ : op2Real_;
    return m_.inRange(real - (length - 1), length) ? m_.raw() + real : nullptr;
}

bool MainStorageProcessor::fields(int length1, int length2, uint8_t*& to, const uint8_t*& from)
{
    to = field(true, length1);
    from = to != nullptr ? field(false, length2) : nullptr;
    return from != nullptr;
}

bool MainStorageProcessor::operandByte(bool first, int displacement, bool forWrite, int& real)
{
    if (abort_ != Abort::None) return false;
    const uint16_t right = first ? op1Logical_ : op2Logical_;
    const uint16_t log = static_cast<uint16_t>(right + displacement);
    if ((log >> MachineState::kPageShift) == (right >> MachineState::kPageShift)) {
        real = (first ? op1Real_ : op2Real_) + displacement;   // execute() has translated this page
    } else if (!m_.resolve(log, first ? op1Pact_ : op2Pact_, taskAtrBase_, forWrite, real, &protectionFault_)) {
        abort_ = Abort::Protection;
        return false;
    }
    if (!m_.inRange(real, 1)) {
        m_.readByte(real);   // records the addressing fault
        abort_ = Abort::Addressing;
        return false;
    }
    if (compareArmed_) compareAccess(log, real, MspHardwareControl::kCcrInhibitOperand);
    return true;
}

uint8_t MainStorageProcessor::readOperand(bool first, int displacement)
{
    int real;
    if (!operandByte(first, displacement, false, real)) return 0;
    return m_.readByte(real);
}

void MainStorageProcessor::writeOperand(bool first, int displacement, uint8_t value)
{
    int real;
    if (!operandByte(first, displacement, true, real)) return;
    m_.writeByte(real, value);
}

void MainStorageProcessor::moveCharacters(uint8_t q)
{
    const int n = count(q);
    uint8_t* to;
    const uint8_t* from;
    if (!fields(n, n, to, from)) {
        for (int i = 0; i < n; ++i) writeOperand(true, -i, readOperand(false, -i));
        return;
    }
    // The bytes move one at a time from the right.  That only shows when
    // operand 1 is less than a field to the left of operand 2: a byte moved
    // there is then a source byte later, which programs use to fill a field.
    if (to < from && from - to < n) {
        for (int i = 0; i < n; ++i) to[-i] = from[-i];
    } else {
        std::memmove(to - (n - 1), from - (n - 1), static_cast<std::size_t>(n));
    }
}

// Move Hexadecimal Character.  Both operands are 1-byte fields, so the
// Q-byte names which half moves where: 00 zone to zone, 01 numeric to zone,
// 02 zone to numeric, 03 numeric to numeric.  SA21-9436 3-40.
void MainStorageProcessor::moveHex(uint8_t q)
{
    const uint8_t d = readOperand(true, 0), sv = readOperand(false, 0);
    const int half = (q & 0x01) != 0 ? (sv & 0x0F) : (sv >> 4) & 0x0F;
    const uint8_t res = (q & 0x02) != 0 ? static_cast<uint8_t>((d & 0xF0) | half)
                                        : static_cast<uint8_t>((d & 0x0F) | (half << 4));
    writeOperand(true, 0, res);
}

void MainStorageProcessor::compareCharacters(uint8_t q)
{
    const int n = count(q);
    uint8_t* a1;
    const uint8_t* a2;
    if (fields(n, n, a1, a2)) {
        setCompare(std::memcmp(a1 - (n - 1), a2 - (n - 1), static_cast<std::size_t>(n)));
        return;
    }
    int cmp = 0;
    for (int i = n - 1; i >= 0 && cmp == 0; --i) {   // leftmost byte first
        const int a = readOperand(true, -i), b = readOperand(false, -i);
        cmp = a < b ? -1 : a > b ? 1 : 0;
    }
    if (abort_ != Abort::None) return;
    setCompare(cmp);
}

void MainStorageProcessor::compareImmediate(uint8_t q)
{
    const int a = readOperand(true, 0);
    if (abort_ != Abort::None) return;
    setCompare(a < q ? -1 : a > q ? 1 : 0);
}

void MainStorageProcessor::setCompare(int cmp)
{
    uint8_t p = static_cast<uint8_t>(m_.msp.psr() & ~(kPsrHigh | kPsrLow | kPsrEqual));
    if (cmp > 0) p |= kPsrHigh;
    else if (cmp < 0) p |= kPsrLow;
    else p |= kPsrEqual;
    m_.msp.loadPsr(p);
}

// ALC and SLC.  The status byte is decided by the carry out of the
// high-order byte (SA21-9436 3-5, 3-52); once the subtract is done as an add
// of the complement a carry out means no borrow, so operand 1 was the
// larger.  Binary overflow follows the carry on ALC and is not affected by
// SLC.
void MainStorageProcessor::addLogical(uint8_t q, bool subtract)
{
    const int n = count(q);
    uint8_t* to;
    const uint8_t* from;
    const bool whole = fields(n, n, to, from);
    int carry = subtract ? 1 : 0;
    bool nonZero = false;
    for (int i = 0; i < n; ++i) {                     // low order is the rightmost byte
        const int d = whole ? to[-i] : readOperand(true, -i);
        int sv = whole ? from[-i] : readOperand(false, -i);
        if (subtract) sv = (~sv) & 0xFF;
        const int sum = d + sv + carry;
        carry = sum > 0xFF ? 1 : 0;
        const uint8_t res = static_cast<uint8_t>(sum);
        if (res != 0) nonZero = true;
        if (whole) to[-i] = res;
        else writeOperand(true, -i, res);
    }
    if (abort_ != Abort::None) return;
    const uint8_t keep = subtract ? static_cast<uint8_t>(kPsrHigh | kPsrLow | kPsrEqual)
                                  : static_cast<uint8_t>(kPsrHigh | kPsrLow | kPsrEqual | kPsrBinaryOverflow);
    uint8_t p = static_cast<uint8_t>(m_.msp.psr() & ~keep);
    p |= !nonZero ? kPsrEqual : (carry != 0 ? kPsrHigh : kPsrLow);
    if (carry != 0 && !subtract) p |= kPsrBinaryOverflow;
    m_.msp.loadPsr(p);
}

// Subtract Logical Immediate: the status byte compares operand 1 as it was
// BEFORE the subtract against the Q-byte (SA21-9436 3-54).
void MainStorageProcessor::subtractLogicalImmediate(uint8_t q)
{
    const uint8_t before = readOperand(true, 0);
    writeOperand(true, 0, static_cast<uint8_t>(before + ((~q) & 0xFF) + 1));
    if (abort_ != Abort::None) return;
    setCompare(before < q ? -1 : before > q ? 1 : 0);
}

// TBN/TBF may turn test-false ON but cannot turn it off: SSP chains several
// tests before one BC/JC, computing an accumulated AND (SA21-9436 3-60/3-62).
void MainStorageProcessor::testBits(uint8_t mask, bool testOn)
{
    const uint8_t v = readOperand(true, 0);
    if (abort_ != Abort::None) return;
    const bool result = testOn ? (v & mask) == mask : (v & mask) == 0;
    if (!result) m_.msp.loadPsr(static_cast<uint8_t>(m_.msp.psr() | kPsrTestFalse));
}

// ---- zoned decimal ---------------------------------------------------------
// Zone in the high half, digit in the low half, sign in the zone of the
// rightmost byte: B and D are negative, anything else positive (SA21-9436
// 1-14).  The written-back
// sign zone is F for plus and D for minus (SA21-9436 3-13, 3-56, 3-65), and
// ZAZ, AZ and SZ also disturb the ARR.

// The digit nibbles are taken at face value, so an A-F nibble weighs 10-15
// in its position; the carry normalises the magnitude to decimal digits and
// can add one digit to the field's.
MainStorageProcessor::ZonedValue MainStorageProcessor::readZoned(bool first, int len)
{
    // The Q-byte limits L1 to 31 and L2 to 16 (SA21-9436 3-64).
    len = std::min(len, kZonedDigits - 3);
    std::array<uint8_t, kZonedDigits> bytes;
    const uint8_t* right = field(first, len);
    if (right == nullptr) {
        for (int i = len - 1; i >= 0; --i) bytes[static_cast<std::size_t>(len - 1 - i)] = readOperand(first, -i);
        right = bytes.data() + len - 1;
    }
    ZonedValue v;
    int carry = 0;
    for (int i = 0; i < len; ++i) {
        int t = (right[-i] & 0x0F) + carry;
        carry = t > 9 ? 1 : 0;
        if (carry != 0) t -= 10;
        v.digits[static_cast<std::size_t>(i)] = static_cast<uint8_t>(t);
        if (t != 0) v.zero = false;
    }
    v.digits[static_cast<std::size_t>(len)] = static_cast<uint8_t>(carry);
    if (carry != 0) v.zero = false;
    v.negative = minusZone(*right) && !v.zero;
    return v;
}

// Writes the low `len` digits with the sign in the rightmost zone and
// answers whether any significant digit did not fit: decimal overflow.
bool MainStorageProcessor::writeZoned(int len, const ZonedValue& value)
{
    uint8_t* to = field(true, len);
    for (int i = 0; i < len; ++i) {
        const uint8_t zone = i == 0 && value.negative ? kZoneMinus : kZonePlus;
        const auto byte = static_cast<uint8_t>(zone | value.digits[static_cast<std::size_t>(i)]);
        if (to != nullptr) to[-i] = byte;
        else writeOperand(true, -i, byte);
    }
    return value.digits[static_cast<std::size_t>(len)] != 0;   // a sum has at most one digit more
}

// AZ and SZ only ever turn decimal overflow on, and ZAZ does not affect it:
// it stays on until BC or JC tests it, L loads the PSR, or a system reset
// (SA21-9436 3-14, 3-57, 3-65).
void MainStorageProcessor::setDecimalResult(int sign, bool overflow)
{
    uint8_t p = static_cast<uint8_t>(m_.msp.psr() & ~(kPsrHigh | kPsrLow | kPsrEqual));
    if (sign > 0) p |= kPsrHigh;
    else if (sign < 0) p |= kPsrLow;
    else p |= kPsrEqual;
    if (overflow) p |= kPsrDecimalOverflow;
    m_.msp.loadPsr(p);
}

// The decimal Q-byte: high four bits are L1-L2, low four bits are L2-1
// (SA21-9436 3-64).
void MainStorageProcessor::decimalLengths(uint8_t q, int& l1, int& l2)
{
    l2 = (q & 0x0F) + 1;
    l1 = ((q >> 4) & 0x0F) + l2;
}

void MainStorageProcessor::zeroAndAddZoned(uint8_t q)
{
    int dlen, slen;
    decimalLengths(q, dlen, slen);
    // The A/36 interpreter implements ZAZ as a zoned digit move: each source low
    // nibble is ORed with F0 and stored, without converting the field to an
    // integer.  This distinction is observable for A..F nibbles and BASIC
    // deliberately uses such fields while building its execution fragments.
    // Leading destination positions are zero-filled and the sign of the
    // rightmost source byte goes to the rightmost destination byte as D or F.
    uint8_t* to;
    const uint8_t* from;
    const bool whole = fields(dlen, slen, to, from);
    bool nonZero = false;
    const bool negative = minusZone(whole ? *from : readOperand(false, 0));
    for (int i = 0; i < dlen; ++i) {
        uint8_t digit = 0;
        if (i < slen) {
            digit = static_cast<uint8_t>((whole ? from[-i] : readOperand(false, -i)) & 0x0F);
            nonZero = nonZero || digit != 0;
        }
        const uint8_t zone = i == 0 && negative ? kZoneMinus : kZonePlus;
        const auto byte = static_cast<uint8_t>(zone | digit);
        if (whole) to[-i] = byte;
        else writeOperand(true, -i, byte);
    }
    // A zero is plus whatever its sign was (3-64).
    if (negative && !nonZero) writeOperand(true, 0, kZonePlus);
    if (abort_ != Abort::None) return;
    m_.msp.arr = op1Logical_;
    setDecimalResult(!nonZero ? 0 : (negative ? -1 : 1), false);
}

// AZ and SZ, digit by digit.  Like signs add magnitudes; unlike signs
// subtract the smaller magnitude from the larger and take the larger's sign.
// A zero result is positive.  Digits beyond L1 are lost and set decimal
// overflow (SA21-9436 3-13, 3-56).  The sign zone and the status byte follow
// the result as stored, so 999 + 1 in three digits is zero, Equal, with
// overflow.  INFERRED: the manual says only "zero results"; IBM's own
// processor diagnostics expect Equal there.
void MainStorageProcessor::addZoned(uint8_t q, bool subtract)
{
    int dlen, slen;
    decimalLengths(q, dlen, slen);
    const ZonedValue a = readZoned(true, dlen);
    ZonedValue b = readZoned(false, slen);
    if (subtract && !b.zero) b.negative = !b.negative;

    // L1 is never less than L2, so operand 1's digits and the one a carry
    // adds are all there is.
    const auto digits = static_cast<std::size_t>(dlen) + 1;
    ZonedValue r;
    if (hw_) {
        // The hardware mode runs AZ and SZ through an excess-6 digit adder on
        // the digit nibbles as they stand.  Like signs: operand 1's digit +
        // (operand 2's digit + 6, four bits) + carry.  Unlike signs: operand 1
        // + the inverted operand 2 digit (its nines' complement + 6) with a
        // first carry of 1; without a carry out of the top digit the result
        // is complemented back the same way and takes the other sign.  A
        // carry out of four bits is the decimal carry, otherwise 6 comes off.
        // For decimal digits this is ordinary decimal arithmetic; for A-F
        // nibbles it is what IBM's zoned add and subtract tests expect
        // (section 18.4, INFERRED).  The native model weighs A-F nibbles at
        // face value.
        const int l1 = std::min(dlen, kZonedDigits - 3);
        const int l2 = std::min(slen, kZonedDigits - 3);
        const bool unlike = a.negative != b.negative;
        const auto digit = [](int t, int& carry) {
            carry = t > 0x0F ? 1 : 0;
            return static_cast<uint8_t>(carry ? (t & 0x0F) : ((t - 6) & 0x0F));
        };
        int carry = unlike ? 1 : 0;
        for (int i = 0; i < l1; ++i) {
            const int x = readOperand(true, -i) & 0x0F;
            const int y = i < l2 ? (readOperand(false, -i) & 0x0F) : 0;
            const int t = x + (unlike ? (~y & 0x0F) : ((y + 6) & 0x0F)) + carry;
            r.digits[static_cast<std::size_t>(i)] = digit(t, carry);
        }
        r.negative = a.negative;
        if (!unlike) {
            if (l1 < static_cast<int>(r.digits.size())) r.digits[static_cast<std::size_t>(l1)] = static_cast<uint8_t>(carry);
        } else if (carry == 0) {
            int c = 1;
            for (int i = 0; i < l1; ++i) {
                const int d = r.digits[static_cast<std::size_t>(i)];
                r.digits[static_cast<std::size_t>(i)] = digit((~d & 0x0F) + c, c);
            }
            r.negative = !a.negative;
        }
    } else if (a.negative == b.negative) {
        int carry = 0;
        for (std::size_t i = 0; i < digits; ++i) {
            int t = a.digits[i] + b.digits[i] + carry;
            carry = t > 9 ? 1 : 0;
            if (carry != 0) t -= 10;
            r.digits[i] = static_cast<uint8_t>(t);
        }
        r.negative = a.negative;
    } else {
        int cmp = 0;
        for (std::size_t i = digits; i-- > 0 && cmp == 0;)
            cmp = a.digits[i] < b.digits[i] ? -1 : a.digits[i] > b.digits[i] ? 1 : 0;
        const ZonedValue& large = cmp >= 0 ? a : b;
        const ZonedValue& small = cmp >= 0 ? b : a;
        int borrow = 0;
        for (std::size_t i = 0; i < digits; ++i) {
            int t = large.digits[i] - small.digits[i] - borrow;
            borrow = t < 0 ? 1 : 0;
            if (t < 0) t += 10;
            r.digits[i] = static_cast<uint8_t>(t);
        }
        r.negative = large.negative;
    }
    const bool storedZero = std::all_of(r.digits.begin(), r.digits.begin() + dlen, [](uint8_t d) { return d == 0; });
    if (storedZero) r.negative = false;

    const bool ovf = writeZoned(dlen, r);
    if (abort_ != Abort::None) return;
    m_.msp.arr = op1Logical_;
    setDecimalResult(storedZero ? 0 : (r.negative ? -1 : 1), ovf);
}

// Shift Right Character: high four bits of Q are bits-to-shift minus 1, low
// four bits are bytes minus 1 (SA21-9436 3-45).  Equal when the remaining
// string is all zeros, Low when even and not zero, High when odd, binary
// overflow when any ones were shifted out.
void MainStorageProcessor::shiftRightCharacter(uint8_t q)
{
    const int bits = ((q >> 4) & 0x0F) + 1;
    const int len = (q & 0x0F) + 1;
    bool lost = false, nonZero = false;
    for (int shifted = 0; shifted < bits; ++shifted) {
        int carry = 0;
        for (int i = len - 1; i >= 0; --i) {
            const uint8_t v = readOperand(true, -i);
            writeOperand(true, -i, static_cast<uint8_t>((carry << 7) | (v >> 1)));
            carry = v & 0x01;
        }
        if (carry != 0) lost = true;
    }
    for (int i = 0; i < len; ++i) if (readOperand(true, -i) != 0) nonZero = true;
    if (abort_ != Abort::None) return;
    uint8_t p = static_cast<uint8_t>(m_.msp.psr() & ~(kPsrHigh | kPsrLow | kPsrEqual | kPsrBinaryOverflow));
    if (!nonZero) p |= kPsrEqual;
    else if ((readOperand(true, 0) & 0x01) != 0) p |= kPsrHigh;
    else p |= kPsrLow;
    if (lost) p |= kPsrBinaryOverflow;
    m_.msp.loadPsr(p);
}

// Edit: replace every hex 20 in operand 1 with a character from operand 2,
// right to left in both, setting the zone of each replaced byte to F.  The
// status byte reflects operand 2 as a zoned field (SA21-9436 3-23), but the
// machine only ever finds "zero" by keeping Equal on: it starts from the
// Equal bit as it was, a hex 20 in operand 1's rightmost byte turns it on, and
// moving a digit other than zero turns it off.  That is why the manual (3-24)
// promises the status only when Equal was on, the rightmost byte is a hex 20 or
// operand 2 is not zero.  Otherwise the sign of operand 2 decides, even when
// nothing or only zeros were moved (INFERRED: IBM's processor diagnostics).
void MainStorageProcessor::edit(uint8_t q)
{
    const int len = count(q);
    // Operand 2 is as long as the hex 20s in operand 1, so at most as long.
    uint8_t* to;
    const uint8_t* from;
    const bool whole = fields(len, len, to, from);
    bool equal = (m_.msp.psr() & kPsrEqual) != 0 || readOperand(true, 0) == 0x20;
    const bool negative = minusZone(readOperand(false, 0));   // before the move, which may overlap it
    int taken = 0;
    for (int i = 0; i < len; ++i) {
        if ((whole ? to[-i] : readOperand(true, -i)) != 0x20) continue;
        const uint8_t digit = (whole ? from[-taken] : readOperand(false, -taken)) & 0x0F;
        const auto byte = static_cast<uint8_t>(0xF0 | digit);
        if (whole) to[-i] = byte;
        else writeOperand(true, -i, byte);
        if (digit != 0) equal = false;
        ++taken;
    }
    if (abort_ != Abort::None) return;
    setDecimalResult(equal ? 0 : (negative ? -1 : 1), false);
}

// Insert and Test Characters: the character at operand 2 replaces every
// character to the left of the first significant digit (1 through 9) in
// operand 1, running LEFT to RIGHT from operand 1's LEFTMOST byte.  The ARR
// is left at the first significant digit, or one past the field.  The PSR
// is not affected (SA21-9436 3-26).
void MainStorageProcessor::insertAndTestCharacters(uint8_t q)
{
    const int len = count(q);
    const uint8_t fill = readOperand(false, 0);
    for (int i = 0; i < len; ++i) {
        const uint8_t v = readOperand(true, i);
        if (abort_ != Abort::None) return;
        if (v >= 0xF1 && v <= 0xF9) { m_.msp.arr = static_cast<uint16_t>(op1Logical_ + i); return; }
        writeOperand(true, i, fill);
    }
    if (abort_ != Abort::None) return;
    m_.msp.arr = static_cast<uint16_t>(op1Logical_ + len);
}

// Transfer control to the extended control store supervisor.  The physical
// MSP is halted while the CSP owns it, but from the native interpreter's
// point of view this is a synchronous language-assist call: save the state,
// dispatch the assist and resume only if the CSP completed it.  XFER does not
// affect the PSR (SA21-9436 3-63).
bool MainStorageProcessor::transfer(const Instruction& insn)
{
    const uint8_t r = insn.operand2 ? static_cast<uint8_t>(*insn.operand2) : 0;
    if (hw_) {
        // F5 is an instruction the MSP does not perform; the microcode's
        // level 5 handler takes it as a language assist (I-03).  IAR past
        // F5 Q R: ASSUMED, as for an SVC.
        ++instructions_;
        return hardwareStop(MspStopCause::ExtendedControlStore,
                            static_cast<uint16_t>((insn.address + insn.length) & 0xFFFF), r, true);
    }
    trace_.msp(insn.address, "XFER q={:02X} r={:02X} to emulated control storage", insn.q, r);
    m_.msp.iar = static_cast<uint16_t>((insn.address + insn.length) & 0xFFFF);
    ++instructions_;
    atPreemptionPoint_ = true;
    const MspEventOutcome outcome = csp_.onExtendedControlStore(insn.q, r, static_cast<uint16_t>(insn.address));
    const bool serviced = outcome == MspEventOutcome::Resume;
    if (stopOnServiceFault(fmt::format("XFER {:02X},{:02X} at {:04X}", insn.q, r, insn.address), serviced)) return false;
    if (serviced) return true;
    if (outcome == MspEventOutcome::Level5Pending)
        return deferredWithoutSurfaces(fmt::format("XFER {:02X},{:02X} at {:04X}", insn.q, r, insn.address));
    const std::string why = csp_.lastRefusal();
    const std::string tail = why.empty() ? std::string("; no reason given")
                                         : ":\n  " + why;
    m_.reportCheck("XFER not serviced", 0x1000,
                   fmt::format("XFER {:02X},{:02X} at {:04X} ({}){}", insn.q, r, insn.address,
                               csp_.modelName(), tail));
    stop(fmt::format("XFER {:02X},{:02X} at {:04X} refused by the {} control storage processor{}",
                     insn.q, r, insn.address, csp_.modelName(), tail),
         CheckStop::Processor);
    return false;
}

// Operand 1 is addressed by its rightmost byte, so a 2-byte field at A
// occupies A-1 and A.
uint16_t MainStorageProcessor::readField()
{
    const int hi = readOperand(true, -1), lo = readOperand(true, 0);
    return static_cast<uint16_t>((hi << 8) | lo);
}

void MainStorageProcessor::writeField(uint16_t v)
{
    writeOperand(true, -1, static_cast<uint8_t>(v >> 8));
    writeOperand(true, 0, static_cast<uint8_t>(v));
}

// The Q-byte on L, ST, A, S and LA is a register selector.  Q values A0-A3
// name a PACT register as well as a 2-byte register, which is why those
// forms address a 3-byte field.
void MainStorageProcessor::setSelected(uint8_t q, uint16_t v)
{
    MspRegisters& r = m_.msp;
    switch (q) {
        case 0x00: return;                                  // a no-op on L, A and S; LA handles 00 itself
        case 0x01: case 0x03: case 0x41: r.xr1 = v; return;
        case 0x02: case 0x42: r.xr2 = v; return;
        case 0x04: r.loadPsr(static_cast<uint8_t>(v)); return;
        case 0x08: case 0x43: r.arr = v; return;
        case 0x10: case 0x20: case 0x40: r.iar = v; iarWritten_ = true; return;
        case 0x44: case 0x45: case 0x46: case 0x47: r.wr[q - 0x40] = v; return;
        case 0xA0: r.pactDir = readOperand(true, -2); return;
        case 0xA1: r.pactXr1 = readOperand(true, -2); r.xr1 = v; return;
        case 0xA2: r.pactXr2 = readOperand(true, -2); r.xr2 = v; return;
        case 0xA3: r.pactIar = readOperand(true, -2); r.iar = v; iarWritten_ = true; return;
        default: r.xr1 = v; return;
    }
}

// The IAR as an operand of ST, A and S is the address of the next
// instruction: the IAR has already been incremented past the running one.
uint16_t MainStorageProcessor::getSelected(uint8_t q, uint8_t& pact, bool& hasPact) const
{
    const MspRegisters& r = m_.msp;
    pact = 0;
    hasPact = false;
    // In the hardware mode the IAR as an operand of ST, A and S is the next
    // instruction's address: the hardware's IAR has already stepped past the
    // instruction (docs/hardware-csp.md section 18.4, INFERRED).  The native
    // model keeps its own reading, the instruction's address.
    switch (q) {
        case 0x01: case 0x03: case 0x41: return r.xr1;
        case 0x02: case 0x42: return r.xr2;
        case 0x04: return r.psr();
        case 0x08: case 0x43: return r.arr;
        case 0x10: case 0x20: case 0x40: return nextIar_;
        case 0x44: case 0x45: case 0x46: case 0x47: return r.wr[q - 0x40];
        case 0xA0: pact = r.pactDir; hasPact = true; return 0;
        case 0xA1: pact = r.pactXr1; hasPact = true; return r.xr1;
        case 0xA2: pact = r.pactXr2; hasPact = true; return r.xr2;
        case 0xA3: pact = r.pactIar; hasPact = true; return nextIar_;
        default: return r.xr1;
    }
}

void MainStorageProcessor::loadRegister(uint8_t q)
{
    const uint16_t v = readField();
    if (abort_ != Abort::None) return;
    setSelected(q, v);
}

void MainStorageProcessor::storeRegister(uint8_t q)
{
    if (q == 0x00) return;   // a no-op: nothing is stored
    uint8_t pact;
    bool hasPact;
    const uint16_t v = getSelected(q, pact, hasPact);
    writeField(v);
    if (hasPact) writeOperand(true, -2, pact);
}

// Load Address places the address of the operand into the selected register
// without reading storage.  On the three-byte forms A0-A3 the destination
// is a PACT register beside a two-byte register, so the 24-bit address is
// split across the pair; Load's writer, which takes the prefix from storage
// at rightmost-2, must not be used here.  Q = 00 selects XR2 on LA, though it
// is a no-op on L, ST, A and S (SA21-9436 3-32).
void MainStorageProcessor::loadAddress(uint8_t q, int addr)
{
    MspRegisters& r = m_.msp;
    if (threeByteForm(q)) {
        const uint8_t prefix = static_cast<uint8_t>((addr >> 16) & 0xFF);
        const uint16_t low = static_cast<uint16_t>(addr);
        switch (q) {
            case 0xA0: r.pactDir = prefix; return;
            case 0xA1: r.pactXr1 = prefix; r.xr1 = low; return;
            case 0xA2: r.pactXr2 = prefix; r.xr2 = low; return;
            case 0xA3: r.pactIar = prefix; r.iar = low; iarWritten_ = true; return;
            default: break;
        }
    }
    setSelected(q == 0x00 ? uint8_t{0x02} : q, static_cast<uint16_t>(addr));
}

// Add to Register and Subtract from Register.  Operand 1 is a 2-byte field
// addressed by its rightmost byte and is not changed.  A: binary overflow
// on a carry from the high-order byte (SA21-9436 3-11); S: binary overflow
// not affected (3-50).  Neither adds a carry into the PACT of the selected
// register.
void MainStorageProcessor::addToRegister(uint8_t q, bool subtract)
{
    if (q == 0x00) return;   // a no-op: the PSR keeps its value too
    uint8_t pact;
    bool hasPact;
    const uint16_t reg = getSelected(q, pact, hasPact);
    const int operand = readField();
    if (abort_ != Abort::None) return;
    const int sum = reg + (subtract ? ((~operand) & 0xFFFF) + 1 : operand);
    const uint16_t result = static_cast<uint16_t>(sum);
    const bool carry = subtract ? operand <= reg : sum > 0xFFFF;

    if (q != 0x00) {
        if (hasPact) {
            // A and S operate on the selected TWO-byte register.  Unlike L
            // and ST, an A0-A3 selector does not make the storage operand a
            // three-byte PACT/address field.  Calling setSelected() here
            // rereads operand-2 as a prefix byte; at a page boundary that
            // invents an access to the preceding page (SPCLO A A1,01(XR2)
            // with XR2=4000 exposed this as a false read of 3FFF).
            MspRegisters& r = m_.msp;
            switch (q) {
                case 0xA0: break;  // PDIR has no paired 16-bit register
                case 0xA1: r.xr1 = result; break;
                case 0xA2: r.xr2 = result; break;
                case 0xA3: r.iar = result; iarWritten_ = true; break;
                default: break;
            }
        } else setSelected(q, result);
    }

    const uint8_t keep = subtract ? static_cast<uint8_t>(kPsrHigh | kPsrLow | kPsrEqual)
                                  : static_cast<uint8_t>(kPsrHigh | kPsrLow | kPsrEqual | kPsrBinaryOverflow);
    uint8_t p = static_cast<uint8_t>(m_.msp.psr() & ~keep);
    p |= result == 0 ? kPsrEqual : (carry ? kPsrHigh : kPsrLow);
    if (carry && !subtract) p |= kPsrBinaryOverflow;
    if (q != 0x04) m_.msp.loadPsr(p);                  // else the PSR is the target
}

// Load Program Mode Register.  Privileged, which step() checks.  Q of 80
// replaces PMR bits 0 and 7 only; Q of 00 replaces all eight bits and the
// PACT bits with them; any other Q is treated as an invalid op code
// (SA21-9436 3-34).
bool MainStorageProcessor::loadProgramModeRegister(const Instruction& insn, int next, int fetch)
{
    const uint8_t r = insn.operand2 ? static_cast<uint8_t>(*insn.operand2) : 0;
    MspRegisters& regs = m_.msp;

    if (insn.q == 0x80) {
        const int bits = MspRegisters::kPmrOwnBits;
        regs.setPmr(static_cast<uint8_t>((regs.pmr() & ~bits) | (r & bits)));
    } else if (insn.q == 0x00) {
        regs.setPmr(r);
        regs.setPactPdirBit((r & MspRegisters::kPmrPdir) != 0);
        regs.setPactXr1Bit((r & MspRegisters::kPmrPxr1) != 0);
        regs.setPactXr2Bit((r & MspRegisters::kPmrPxr2) != 0);
        regs.setPactIarBit((r & MspRegisters::kPmrPiar) != 0);
    } else {
        return invalidOpcode(insn, fetch, fmt::format("LPMR q={:02X}, treated as an invalid op code", insn.q));
    }

    trace_.msp(insn.address, "LPMR pmr={:02X} task-dispatch={} privileged={}", regs.pmr(),
               regs.taskDispatchingEnabled() ? "True" : "False", regs.privileged() ? "True" : "False");
    regs.iar = static_cast<uint16_t>(next);
    ++instructions_;
    atPreemptionPoint_ = true;
    return true;
}

// On any branch the ARR receives the address of the instruction after the
// branch, which is how return addresses are kept.
bool MainStorageProcessor::branchOnCondition(const Instruction& insn, int next, int target)
{
    atPreemptionPoint_ = true;
    if (conditionTrue(insn.q)) {
        m_.msp.arr = static_cast<uint16_t>(next);
        m_.msp.iar = static_cast<uint16_t>(target);
        branchTaken_ = true;
    } else {
        m_.msp.iar = static_cast<uint16_t>(next);
    }
    ++instructions_;
    return true;
}

// The displacement is unsigned and the DIRECTION is in the op code: F2 is a
// jump forwards, F1 backwards (SA21-9436 3-28).
bool MainStorageProcessor::jumpOnCondition(const Instruction& insn, int next)
{
    atPreemptionPoint_ = true;
    const int disp = insn.operand2 ? *insn.operand2 : 0;
    const bool backwards = insn.opcode == InstructionSet::kJumpBackwardOpcode;
    const int target = (backwards ? next - disp : next + disp) & 0xFFFF;
    const bool taken = conditionTrue(insn.q);
    m_.msp.iar = static_cast<uint16_t>(taken ? target : next);
    branchTaken_ = taken;
    ++instructions_;
    return true;
}

// The Q-byte on BC and JC: bits 2-7 select PSR bits to test; bit 0 is the
// sense - condition true branches if any tested indicator is on, condition
// false if all are off (SA21-9436 3-16, 3-28).  Testing decimal overflow or
// test false also turns that bit off.
bool MainStorageProcessor::conditionTrue(uint8_t q)
{
    const uint8_t psr = m_.msp.psr();
    const uint8_t mask = static_cast<uint8_t>(q & 0x3F);
    const bool any = (psr & mask) != 0;
    const bool onTrue = (q & 0x80) != 0;
    if ((mask & (kPsrTestFalse | kPsrDecimalOverflow)) != 0)
        m_.msp.loadPsr(static_cast<uint8_t>(psr & ~(mask & (kPsrTestFalse | kPsrDecimalOverflow))));
    return onTrue ? any : !any;
}

}  // namespace sim36::processors
