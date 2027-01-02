#include "Processors/Microcode/CspCore.h"

#include "Processors/Microcode/CspTrace.h"

#include <algorithm>
#include <cstdio>

#include <fmt/format.h>

namespace sim36::processors::microcode {

namespace {

using Op = CspOperation;

constexpr uint8_t kLsrEffectiveAddress = 0x2A;   // "WR42" (I-45, P-04)
constexpr uint8_t kLsrWordAtAddress = 0x2B;      // "WR43"

int levelIndex(CspLevel l) { return static_cast<int>(l); }
bool isInterruptLevel(CspLevel l) { return l >= CspLevel::L1 && l <= CspLevel::L5; }

std::string hex4(uint16_t v)
{
    char buf[8];
    std::snprintf(buf, sizeof buf, "%04X", v);
    return buf;
}

}  // namespace

CspCore::CspCore(CspState& state, ControlStore& cs, const CspFamily& family, CspMspPort& msp, CspIoPort& io,
                 CspProcessorPort& processor)
    : s_(state), cs_(cs), family_(family), msp_(msp), io_(io), processor_(processor), regs_(state, family),
      loop_(state, cs, family, io)
{
    // Only a watched store reaches the hook.  The CSP runs on: the store is
    // reported, as the MSP's watch reports a write.
    cs_.setWatchHook([this](uint16_t address, uint16_t before, uint16_t after) {
        if (onWatchStore) onWatchStore(address, before, after, executing_ ? executingAddress_ : regs_.marValue());
    });
    cs_.setListener(this);
}

CspCore::~CspCore() { cs_.setListener(nullptr); }

// ---- reset (02 §11) ----------------------------------------------------------

void CspCore::reset()
{
    settle();
    loop_.forget();
    s_.level = CspLevel::Main;
    s_.interruptedLevel = CspLevel::Main;
    s_.returnLevel.fill(CspLevel::Main);
    // PCR: Equal only (I-76).  The other levels' latches are taken over
    // from the level they first interrupt (P-09a).
    s_.conditions.fill(CspConditions{});
    s_.conditions[levelIndex(CspLevel::Main)].equal = true;
    s_.levelEntered.fill(false);
    s_.levelEntered[levelIndex(CspLevel::Main)] = true;
    s_.prefixPending = false;
    s_.request.reset();
    s_.interruptsEnabled = false;   // the ROS enables them
    s_.enablePending = false;
    s_.checksEnabled = true;        // INFERRED
    s_.cspIl5Latch = false;
    s_.il5InterruptEnabled = false;
    // The external (MSP) IL5 request starts enabled: no rule of 02 §11
    // gives it, but the research model starts it on and the ROS cross-check
    // must match (ASSUMED; spec 03 I-02).
    s_.externalIl5Enabled = true;
    s_.machineCheckPending = false;
    s_.machineCheckSetRequest = false;
    s_.machineCheckResetRequest = false;
    s_.lsrBadParity.fill(0);
    s_.bankAddress = false;
    s_.baseDisplacementDisabled = false;
    s_.timerEnabled = false;
    s_.timerLevelCode = 0;
    s_.storageControlRegisters.clear();
    s_.stop = CspStop::None;
    s_.stopAddress = 0;
    s_.stopDetail.clear();
    prefix_ = PrefixState{};
    resumeRequested_ = false;
    stoppedBeforeInstruction_ = false;
    // The only hard-wired address (P-39).
    regs_.setLsr(regs_.mar(CspLevel::Main), 0x0000);
}

// ---- the run loop --------------------------------------------------------------

bool CspCore::step()
{
    if (asleep_) return stepAsleep();
    if (s_.stop != CspStop::None) return resumeStep();
    if (skipping_ && s_.level == CspLevel::Main && loop_.ready()) {
        asleep_ = true;
        return stepAsleep();
    }
    // Guest time first, so a timer request it raises is seen at this
    // sample: tick, sample, enter a level, execute.
    processor_.advance(1);
    return stepTicked();
}

bool CspCore::stepTicked()
{
    // A machine check raised from outside since the last instruction.
    if (s_.machineCheckPending || s_.machineCheckSetRequest) {
        takeMachineCheck(regs_.marValue());
        if (s_.stop != CspStop::None) return false;
    }
    sampleInterrupts();
    return executeNext(false);
}

// ---- waiting loops -------------------------------------------------------------

// A step of the loop.  The tick can wake the core by itself: a card that falls
// due uses the CSP's registers or storage, before this step's instruction.
bool CspCore::stepAsleep()
{
    if (s_.stop != CspStop::None) {   // from outside, since the last step
        catchUp();
        return resumeStep();
    }
    processor_.advance(1);
    if (asleep_) {
        const bool interrupt = loop_.takesInterrupt() && s_.levelRequests() != 0;
        if (!interrupt && !s_.machineCheckPending && !s_.machineCheckSetRequest && s_.stop == CspStop::None) {
            s_.instructions += loop_.pass();
            ++skippedSteps_;
            return true;
        }
        catchUp();
    }
    return stepTicked();
}

// Run the steps since the registers were last right.  Their time has passed
// and they are counted, and nothing outside sees them: each instruction was
// noted as one that only reads and writes the level's own registers and
// control storage.  Of the interrupt sampling between them only the late
// enable leaves a mark.
void CspCore::catchUp()
{
    asleep_ = false;
    catchingUp_ = true;
    const uint64_t count = s_.instructions;
    for (std::size_t n = loop_.stepsSinceHome(); n > 0; --n) {
        if (s_.interruptsEnabled) s_.enablePending = false;
        uint16_t address = regs_.marValue();
        const CspInstruction in = fetch(address);
        regs_.setMarValue(static_cast<uint16_t>(address + in.length));
        CspTraceRecord record;
        execute(in, address, address, record);
    }
    s_.instructions = count;
    catchingUp_ = false;
    loop_.settled();
}

void CspCore::startSkipping()
{
    skipping_ = skipWaiting_ && trace_ == nullptr && !debugActive_ && breakpoints_.empty() && cs_.watches().empty();
}

void CspCore::stopSkipping()
{
    settle();
    if (skipping_ && s_.level == CspLevel::Main) loop_.interrupted();
    skipping_ = false;
}

uint64_t CspCore::quietSteps(uint64_t instructions) const
{
    if (!asleep_ || s_.stop != CspStop::None || s_.machineCheckPending || s_.machineCheckSetRequest ||
        s_.levelRequests() != 0)
        return 0;
    return std::min(loop_.stepsWithin(instructions), processor_.quietSteps());
}

void CspCore::passSteps(uint64_t steps)
{
    if (!asleep_) {   // nobody asks for it, and only the steps themselves are right
        while (steps-- > 0) step();
        return;
    }
    processor_.passSteps(steps);
    s_.instructions += loop_.pass(steps);
    skippedSteps_ += steps;
}

void CspCore::storing(uint16_t address, uint16_t value, bool badParity)
{
    if (catchingUp_) return;
    if (loop_.storing(address, value, badParity, noted_)) settle();
}

void CspCore::replacing()
{
    settle();
    loop_.forget();
}

// A stopped CSP runs nothing, unless the monitor resumes it from a
// breakpoint or a watchpoint.
bool CspCore::resumeStep()
{
    if (!resumeRequested_ || !atDebugStop()) return false;
    resumeRequested_ = false;
    const bool beforeInstruction = stoppedBeforeInstruction_;
    const uint16_t at = s_.stopAddress;
    stoppedBeforeInstruction_ = false;
    s_.stop = CspStop::None;
    s_.stopAddress = 0;
    s_.stopDetail.clear();
    // From a control storage breakpoint the tick and the sampling for the
    // instruction there have been taken: run it now, past the breakpoint.
    if (beforeInstruction) return executeNext(regs_.marValue() == at);
    return step();
}

void CspCore::resume()
{
    if (atDebugStop()) resumeRequested_ = true;
}

void CspCore::stopForBreakpoint(const std::string& detail)
{
    settle();
    stopAt(CspStop::Breakpoint, regs_.marValue(), detail);
    stoppedBeforeInstruction_ = false;
    resumeRequested_ = false;
}

bool CspCore::executeNext(bool passBreakpoint)
{
    const CspLevel level = s_.level;
    const uint16_t address = regs_.marValue();
    if (!breakpoints_.empty() && !passBreakpoint) {
        const auto bp = breakpoints_.find(address);
        if (bp != breakpoints_.end() && reporting_.count(address) != 0) {
            // A reporting breakpoint prints and runs on (section 17.6).
            if (onReport)
                onReport(fmt::format("break {} {:04X}{}: {}", spaceName, address,
                                     bp->second.empty() ? "" : " (" + bp->second + ")", reportStatus()));
        } else if (bp != breakpoints_.end()) {
            stopAt(CspStop::Breakpoint, address,
                   fmt::format("breakpoint at cs {:04X}{}", address, bp->second.empty() ? "" : " (" + bp->second + ")"));
            stoppedBeforeInstruction_ = true;
                    return false;
        }
    }
    const CspInstruction in = fetch(address);
    const uint16_t word = in.word;
    // One trace record per instruction, the one that stops the CSP too.
    CspTraceRecord record;
    record.instruction = s_.instructions;
    record.level = level;
    record.address = address;
    record.word = word;
    record.secondWord = in.length == 2 ? in.secondWord : 0;

    noted_ = loop_.watching() && skipping_ && level == CspLevel::Main && loop_.note(in, address);

    // BEA3, IBM's usual error report, and undefined encodings stop the CSP
    // with the address (I-05, 01 §9); the instruction does not run.
    if (in.operation == Op::ProcessorCheckHalt) {
        stopAt(CspStop::ProcessorCheckHalt, address, "processor check halt (BEA3) at " + hex4(address));
        emit(record);
        return false;
    }
    if (!in.defined) {
        stopAt(CspStop::UndefinedOperation, address,
               "undefined instruction " + hex4(word) + " at " + hex4(address));
        emit(record);
        return false;
    }

    // The MAR moves past the instruction before it executes (I-01).
    regs_.setMarValue(static_cast<uint16_t>(address + in.length));
    const CspStop stopBefore = s_.stop;
    uint16_t undefinedAt = address;
    executing_ = true;
    executingAddress_ = address;
    const bool executed = execute(in, address, undefinedAt, record);
    executing_ = false;
    noted_ = false;
    if (!executed) {
        regs_.setMarValue(address);
        stopAt(CspStop::UndefinedOperation, undefinedAt,
               "undefined instruction " + hex4(cs_.word(undefinedAt)) + " after a prefix at " + hex4(address));
        emit(record);
        return false;
    }
    ++s_.instructions;
    // Processor control stops the CSP for a wait or a power-off request.
    if (stopBefore == CspStop::None && s_.stop != CspStop::None) s_.stopAddress = record.address;
    afterInstruction(level, record.address);
    emit(record);
    return true;
}

CspInstruction CspCore::fetch(uint16_t address)
{
    const uint16_t word = cs_.word(address);
    // An op 3 is a JIO after F,B (I-22): the word before it is BFAB, or
    // processor control has latched F,B; the op 3 consumes the latch.
    uint16_t previous = cs_.word(static_cast<uint16_t>(address - 1));
    if ((word >> 12) == 0x3) {
        if (s_.baseDisplacementDisabled) previous = CspInstructionSet::kDisableBaseDisplacement;
        s_.baseDisplacementDisabled = false;
    }
    return CspInstructionSet::decode(word, cs_.word(static_cast<uint16_t>(address + 1)), family_.convention, previous);
}

void CspCore::emit(CspTraceRecord& record)
{
    // The reference code as it stands after the instruction and any level
    // entry it caused.
    record.src = regs_.src();
    if (trace_ != nullptr) trace_->instruction(record);
    if (debugActive_) debugAfterInstruction(record);
}

// ---- the monitor's debug state (CspDebug) ------------------------------------

CspDebug& CspCore::debug()
{
    if (!debug_) debug_ = std::make_unique<CspDebug>();
    return *debug_;
}

void CspCore::debugChanged()
{
    stopSkipping();
    debugActive_ = debug_ && debug_->active();
    ioObserved_ = debugActive_ && (debug_->ioTrace() || debug_->hasIoConditions());
    if (debug_) debug_->seed(regs_.src(), s_.level);
}

std::unique_ptr<CspDebug> CspCore::takeDebug()
{
    debugActive_ = false;
    ioObserved_ = false;
    return std::move(debug_);
}

void CspCore::adoptDebug(std::unique_ptr<CspDebug> debug)
{
    debug_ = std::move(debug);
    debugChanged();
}

std::string CspCore::reportStatus() const
{
    std::string wr;
    for (int n = 0; n < 8; ++n) wr += fmt::format(" {:04X}", regs_.wr(n));
    return fmt::format("{} instructions, level {}, SRC {:04X}, MAR {:04X}, WR{}", s_.instructions,
                       CspTraceFile::levelChar(s_.level), regs_.src(), regs_.marValue(), wr);
}

void CspCore::debugAfterInstruction(const CspTraceRecord& record)
{
    if (debug_->historyOn()) debug_->record(record);
    if (!debug_->conditions().empty()) {
        hits_.clear();
        debug_->afterInstruction(record, hits_);
        for (const CspCondition* c : hits_) {
            const std::string what = fmt::format("break {} {}", processorName, c->text());
            if (c->report) {
                if (onReport) onReport(fmt::format("{}: {}", what, reportStatus()));
            } else if (pendingDebugStop_.empty()) {
                pendingDebugStop_ = what;
            }
        }
    }
    if (pendingDebugStop_.empty()) return;
    // After the instruction, as a watchpoint once stopped: the next one has
    // not begun.  A stop the instruction itself caused (a BEA3, a wait) wins.
    if (s_.stop == CspStop::None) {
        stopAt(CspStop::Breakpoint, regs_.marValue(), pendingDebugStop_ + " after cs " + hex4(record.address));
        stoppedBeforeInstruction_ = false;
        resumeRequested_ = false;
    }
    pendingDebugStop_.clear();
}

void CspCore::ioSeen(const char* operation, uint8_t device, uint8_t m, uint16_t value)
{
    const CspIoEvent e{operation, device, m, value};
    if (debug_->ioTrace() && onIoTrace)
        onIoTrace(fmt::format("{} {:010} {} {:04X} {:<5} {:02X} {:X} {:02X}", processorName, s_.instructions,
                              CspTraceFile::levelChar(s_.level), executingAddress_, operation, device, m, value));
    hits_.clear();
    debug_->io(e, hits_);
    for (const CspCondition* c : hits_) {
        const std::string what = fmt::format("break {} {}: {} {:02X} m {:X} value {:02X} at cs {:04X}", processorName,
                                             c->text(), operation, device, m, value, executingAddress_);
        if (c->report) {
            if (onReport) onReport(fmt::format("{}, {}", what, reportStatus()));
        } else if (pendingDebugStop_.empty()) {
            pendingDebugStop_ = fmt::format("break {} {}: {} {:02X} m {:X} value {:02X}", processorName, c->text(),
                                            operation, device, m, value);
        }
    }
}

uint64_t CspCore::run(uint64_t limit)
{
    uint64_t ran = 0;
    while (ran < limit) {
        if (!step()) break;
        ++ran;
    }
    return ran;
}

void CspCore::machineCheck(uint8_t pebBits)
{
    settle();   // a loop may sense the PEB
    // With checks disabled the error is recorded but no machine-check level
    // is entered (P-35).
    s_.processorErrorByte |= pebBits;
    if (s_.checksEnabled) s_.machineCheckPending = true;
}

void CspCore::stopAt(CspStop why, uint16_t address, const std::string& detail)
{
    s_.stop = why;
    s_.stopAddress = address;
    s_.stopDetail = detail;
}

// ---- levels (02 §3, §5.1, §6.4) -------------------------------------------------

void CspCore::enterLevel(CspLevel to)
{
    if (to == s_.level) return;
    if (skipping_ && s_.level == CspLevel::Main) loop_.interrupted();
    // Each level has its own condition latches (P-09a): switching level
    // switches latches.  A level entered for the first time starts with the
    // latches of the level it interrupts (ASSUMED in the research model).
    s_.levelEntered[levelIndex(s_.level)] = true;
    if (!s_.levelEntered[levelIndex(to)]) {
        s_.conditions[levelIndex(to)] = s_.conditions[levelIndex(s_.level)];
        s_.levelEntered[levelIndex(to)] = true;
    }
    // Nothing else is saved: the entered level resumes at its own MAR (P-09).
    s_.level = to;
}

// Whether `level` is on the way back from the running level.  Only a
// checkpoint of 0.6.0, which had the levels in the reverse order, has a level
// of higher priority there: entering it again would lose its way back.
bool CspCore::interrupted(CspLevel level) const
{
    for (CspLevel l = s_.level; isInterruptLevel(l);) {
        l = s_.returnLevel[levelIndex(l)];
        if (l == level) return true;
    }
    return false;
}

void CspCore::sampleInterrupts()
{
    // Between instructions only (a prefix and its instruction are one
    // step, P-20), with interrupts enabled and off the machine-check level.
    if (!s_.interruptsEnabled || s_.level == CspLevel::MachineCheck) return;
    // Enable interrupts lets a request already pending in one instruction
    // late (P-21).
    if (s_.enablePending) {
        s_.enablePending = false;
        return;
    }
    const unsigned requests = s_.levelRequests();
    if (requests == 0) return;
    // Level 1 has the highest priority and level 5, the MSP's, the lowest
    // (P-08).  A level is interrupted only by one of higher priority.
    for (int k = 1; k <= 5; ++k) {
        const auto level = static_cast<CspLevel>(k);
        if (isInterruptLevel(s_.level) && level >= s_.level) return;
        if (((requests >> k) & 1U) != 0 && !interrupted(level)) {
            s_.returnLevel[k] = s_.level;
            enterLevel(level);
            return;
        }
    }
}

void CspCore::takeMachineCheck(uint16_t address)
{
    s_.machineCheckPending = false;
    s_.machineCheckSetRequest = false;
    // What the hardware does on a machine check on the machine-check level
    // is not known (P-36): stop, as the research model does.
    if (s_.level == CspLevel::MachineCheck) {
        stopAt(CspStop::NestedMachineCheck, address, "machine check on the machine-check level at " + hex4(address));
        return;
    }
    s_.interruptedLevel = s_.level;
    enterLevel(CspLevel::MachineCheck);
}

void CspCore::endLevels()
{
    // A level ends right after the instruction that reset its own request
    // and the CPU returns to the level it interrupted; a level on the way
    // back whose request is gone ends too (P-10).  A request of higher
    // priority still pending is taken at the next sampling.
    while (isInterruptLevel(s_.level) && !s_.levelRequest(levelIndex(s_.level)))
        enterLevel(s_.returnLevel[levelIndex(s_.level)]);
}

void CspCore::afterInstruction(CspLevel levelBefore, uint16_t address)
{
    // Processor control may have switched level itself; give the new level
    // its latches as enterLevel would have.
    if (s_.level != levelBefore && !s_.levelEntered[levelIndex(s_.level)]) {
        s_.conditions[levelIndex(s_.level)] = s_.conditions[levelIndex(levelBefore)];
        s_.levelEntered[levelIndex(s_.level)] = true;
    }
    if (s_.stop != CspStop::None) return;
    // A machine check is entered after the failing instruction completes;
    // the interrupted level's MAR points past it (P-33).
    // F,9 enters even with checks disabled (P-35).
    if (s_.machineCheckPending || s_.machineCheckSetRequest) {
        s_.machineCheckResetRequest = false;
        takeMachineCheck(address);
        return;
    }
    // F,2 returns to the interrupted level, from the machine-check level only.
    if (s_.machineCheckResetRequest) {
        s_.machineCheckResetRequest = false;
        if (s_.level == CspLevel::MachineCheck) enterLevel(s_.interruptedLevel);
    }
    endLevels();
}

// ---- registers ----------------------------------------------------------------

uint8_t CspCore::lsrOf(uint8_t n, bool aliased) const
{
    n &= 7;
    if (aliased && prefix_.active && (n == 2 || n == 3)) return n == 2 ? kLsrEffectiveAddress : kLsrWordAtAddress;
    return regs_.workRegister(s_.level, n);
}

uint16_t CspCore::get(uint8_t lsr)
{
    lsr &= 0x3F;
    if (s_.lsrBadParity[lsr] != 0) machineCheck(kPebDataFlowParity);
    return s_.lsr[lsr];
}

void CspCore::put(uint8_t lsr, uint16_t value)
{
    lsr &= 0x3F;
    s_.lsr[lsr] = value;
    s_.lsrBadParity[lsr] = 0;
    if (prefix_.active && lsr == kLsrWordAtAddress) prefix_.dirty = true;
}

void CspCore::storedBadParity(uint16_t address)
{
    // Main storage checks the byte the CSP stored: an MSP check (PEB 01)
    // that the MSP records (section 18.4, INFERRED).
    machineCheck(kPebMspCheck);
    msp_.mainStorageDataParityCheck(address);
}

bool CspCore::evenMainStorageWord(uint8_t lsr) const
{
    // Under a main storage prefix register 3 is the aligned halfword holding
    // EA, and its byte selector names the byte at EA first: with EA even
    // "low" is the halfword's high byte (section 18.4: INFERRED for low,
    // ASSUMED for high).
    return prefix_.active && !prefix_.controlStorage && (lsr & 0x3F) == kLsrWordAtAddress && (prefix_.ea & 1) == 0;
}

uint8_t CspCore::getByte(uint8_t lsr, bool high)
{
    if (evenMainStorageWord(lsr)) high = !high;
    lsr &= 0x3F;
    if (s_.lsrBadParity[lsr] & (high ? 2 : 1)) machineCheck(kPebDataFlowParity);
    const uint16_t v = s_.lsr[lsr];
    return high ? static_cast<uint8_t>(v >> 8) : static_cast<uint8_t>(v & 0xFF);
}

void CspCore::putByte(uint8_t lsr, bool high, uint8_t value)
{
    // The other byte keeps its value and its parity.
    if (evenMainStorageWord(lsr)) high = !high;
    lsr &= 0x3F;
    const uint16_t v = s_.lsr[lsr];
    const uint8_t keep = s_.lsrBadParity[lsr] & (high ? 1 : 2);
    put(lsr, high ? static_cast<uint16_t>((v & 0x00FF) | (value << 8)) : static_cast<uint16_t>((v & 0xFF00) | value));
    s_.lsrBadParity[lsr] = keep;
}

void CspCore::loadSensed(uint8_t lsr, bool high, const CspSensed& sensed)
{
    // A word answer fills the register whatever the byte select; "none"
    // leaves it; a bad-parity answer marks what was loaded (P-37).
    if (sensed.none) return;
    if (sensed.word) {
        put(lsr, sensed.value);
        if (sensed.badParity) s_.lsrBadParity[lsr & 0x3F] = 3;
    } else {
        putByte(lsr, high, static_cast<uint8_t>(sensed.value));
        if (sensed.badParity) s_.lsrBadParity[lsr & 0x3F] |= high ? 2 : 1;
    }
}

// ---- condition code (01 §8) ---------------------------------------------------------

bool CspCore::condition(uint8_t c)
{
    // High and Low are decoded, not stored (I-71).
    const CspConditions& p = pcr();
    const bool high = p.carry && !p.equal;
    const bool low = !p.carry && !p.equal;
    switch (c & 0xF) {
    case 0x0: return p.carry;
    case 0x1: return high;
    case 0x2: return low;
    case 0x3: return p.equal;
    case 0x4: return p.positive;
    case 0x5: return p.negative;
    case 0x6: return p.zero;
    case 0x7: return p.flag;
    case 0x9: return !high;
    case 0xA: return !low;
    case 0xB: return !p.equal;
    case 0xC: return !p.positive;
    case 0xD: return !p.negative;
    case 0xE: return !p.zero;
    default: return false;   // 8 and F never reach here (decoded as other operations)
    }
}

void CspCore::setPositiveNegativeZero(bool positive, bool negative, bool zero)
{
    CspConditions& p = pcr();
    p.positive = positive;
    p.negative = negative;
    p.zero = zero;
}

void CspCore::ccArithmetic(int32_t result, bool carry, uint32_t mask)
{
    // Carry is the carry out of the operation's width, or "no borrow" for
    // subtract and compare; Equal is ANDed with a zero result (I-72, I-73).
    const uint32_t r = static_cast<uint32_t>(result) & mask;
    setPositiveNegativeZero(carry && r != 0, !carry && r != 0, r == 0);
    pcr().carry = carry;
    if (r != 0) pcr().equal = false;
}

void CspCore::ccLogical(uint32_t a, uint32_t b, uint32_t result, uint32_t mask)
{
    // Bits 1-3 only: Positive when every one bit of operand 2 is in operand
    // 1 and the result is not zero (I-74).
    const uint32_t r = result & mask;
    const bool ones = ((a | ~b) & mask) == mask;
    setPositiveNegativeZero(ones && r != 0, !ones && r != 0, r == 0);
}

void CspCore::ccCompare(uint32_t a, uint32_t b) { setPositiveNegativeZero(a > b, a < b, a == b); }   // I-64

void CspCore::ccTestMask(uint8_t value, uint8_t mask)
{
    const uint8_t t = value & mask;   // I-62
    setPositiveNegativeZero(mask != 0 && t == mask, t != 0 && t != mask, t == 0);
}

// ---- storage ------------------------------------------------------------------------

uint32_t CspCore::byteWord(uint16_t a) const
{
    return ((s_.bankAddress ? 0x10000u : 0u) | a) >> 1;
}

bool CspCore::controlStorageOk(uint32_t word)
{
    if (cs_.installed(word)) return true;
    machineCheck(kPebProcessorCheck);
    return false;
}

bool CspCore::readMain(uint16_t address, uint8_t& value)
{
    if (msp_.readMain(address, value)) {
        if (msp_.takeMainStorageCheck()) machineCheck(kPebMspCheck);
        return true;
    }
    machineCheck(kPebStorageException);
    return false;
}

bool CspCore::writeMain(uint16_t address, uint8_t value)
{
    if (msp_.writeMain(address, value)) return true;
    machineCheck(kPebStorageException);
    return false;
}

// ---- execution -------------------------------------------------------------------

bool CspCore::execute(const CspInstruction& in, uint16_t address, uint16_t& undefinedAt, CspTraceRecord& record)
{
    const uint16_t w = in.word;
    const uint16_t next = static_cast<uint16_t>(address + 1);
    const bool x = in.x();
    switch (in.operation) {
    // ---- control transfer (01 §4) ----------------------------------------------
    case Op::Branch:   // I-11: the 4K block of MAR + 1
        regs_.setMarValue(static_cast<uint16_t>((next & 0xF000) | (w & 0x0FFF)));
        break;
    case Op::BranchAndLink:   // I-12
        regs_.setMabValue(next);
        regs_.setMarValue(static_cast<uint16_t>((next & 0xF000) | (w & 0x0FFF)));
        break;
    case Op::Jump:   // I-13, I-15: the page of MAR + 1
        if (condition(in.nibble1())) regs_.setMarValue(static_cast<uint16_t>((next & 0xFF00) | in.low8()));
        break;
    case Op::Return: regs_.setMarValue(regs_.mabValue()); break;   // I-16
    case Op::BranchExtended: regs_.setMarValue(in.secondWord); break;   // I-17
    case Op::BranchAndLinkExtended:
        regs_.setMabValue(static_cast<uint16_t>(address + 2));
        regs_.setMarValue(in.secondWord);
        break;
    case Op::IoJump: {   // I-22..I-24: the device in WR0 low answers
        const uint8_t device = getByte(lsrOf(0, false), false);
        const bool met = io_.ioCondition(device, in.nibble1());
        if (ioObserved_) ioSeen("JIO", device, in.nibble1(), met ? 1 : 0);
        if (met) regs_.setMarValue(static_cast<uint16_t>((next & 0xFF00) | in.low8()));
        break;
    }
    case Op::HexBranchNumeric:
    case Op::HexBranchZone: {   // I-19..I-21
        const uint8_t v = getByte(lsrOf(in.r1(), false), x);
        const uint8_t nibble = in.operation == Op::HexBranchNumeric ? (v & 0xF) : (v >> 4);
        regs_.setMarValue(static_cast<uint16_t>((next & 0xFF00) | (in.function() << 4) | nibble));
        break;
    }
    case Op::Prefix: return executePrefix(in, address, undefinedAt, record);

    // ---- op 4 (01 §5.1) -------------------------------------------------------------
    case Op::LoadMain:
    case Op::StoreMain:
    case Op::LoadMainHalfword:
    case Op::StoreMainHalfword:
    case Op::LoadControl:
    case Op::LoadControlByte:
    case Op::StoreControl:
    case Op::StoreControlByte:
    case Op::ReadMspRegister:
    case Op::ReadMspRegisterPair:
    case Op::WriteMspRegister:
    case Op::WriteMspRegisterPair:
    case Op::ReadStorageControl:
    case Op::WriteStorageControl:
    case Op::IoStorage: executeOp4(in); break;

    // ---- immediates (01 §6.3); under a prefix R1 = 3 is the word at EA ----------------
    case Op::TestMask: ccTestMask(getByte(lsrOf(in.r1(), true), x), in.low8()); break;
    case Op::SetBitsOff: {   // SBF, SBN, LI leave the PCR alone (I-63)
        const uint8_t r = lsrOf(in.r1(), true);
        putByte(r, x, static_cast<uint8_t>(getByte(r, x) & ~in.low8()));
        break;
    }
    case Op::SetBitsOn: {
        const uint8_t r = lsrOf(in.r1(), true);
        putByte(r, x, static_cast<uint8_t>(getByte(r, x) | in.low8()));
        break;
    }
    case Op::LoadImmediate: putByte(lsrOf(in.r1(), true), x, in.low8()); break;
    case Op::CompareImmediate: ccCompare(getByte(lsrOf(in.r1(), true), x), in.low8()); break;
    case Op::SubtractImmediate: {   // I-65: within the byte, CC as CI on the original byte
        const uint8_t r = lsrOf(in.r1(), true);
        const uint8_t v = getByte(r, x);
        putByte(r, x, static_cast<uint8_t>(v - in.low8()));
        ccCompare(v, in.low8());
        break;
    }

    // ---- ops 6 and 7 (01 §6.1) ---------------------------------------------------------
    case Op::Arithmetic: executeArithmetic(in); break;
    case Op::MspRegisterImmediate: {   // I-57: 7 1 R X s nn, CC unchanged
        const uint8_t r = lsrOf((w & 0x0400) ? 1 : 0, false);
        const bool high = (w & 0x0200) != 0;
        if (w & 0x0100)
            msp_.writeMspRegister(in.low8(), getByte(r, high));
        else
            putByte(r, high, msp_.readMspRegister(in.low8()));
        break;
    }

    // ---- op E (01 §5.2, §5.3) -----------------------------------------------------------
    case Op::DirectLoad:
    case Op::DirectStore: {
        // Every 4K block has its own direct area: the instruction's own
        // block (I-35).
        const uint32_t a = (address & 0xF000u) | (w & 0x7Fu);
        const uint8_t r = lsrOf(in.r1(), true);
        if (in.operation == Op::DirectStore) {
            cs_.setWord(a, get(r));
        } else {
            if (cs_.badParity(a)) machineCheck(kPebStorageCheck);
            put(r, cs_.word(a));
        }
        break;
    }
    case Op::MoveRegister: {
        // R1 0-7 the running level's WRs, 8 / 9 its MAR / MAB, A-F LSR
        // 0A-0F (I-39); R2 an absolute LSR on the P3 families (I-40).  R1
        // stays the level's own register under a prefix; MVR from LSR 2A /
        // 2B is load address / load halfword (I-48).  Writing the running
        // MAR is a jump (P-02).  No PCR change (I-42).
        const uint8_t n = in.nibble1();
        uint8_t r1 = n;
        if (n < 8)
            r1 = regs_.workRegister(s_.level, n);
        else if (n == 8)
            r1 = regs_.mar(s_.level);
        else if (n == 9)
            r1 = regs_.mab(s_.level);
        const uint8_t r2 = static_cast<uint8_t>(w & 0x3F);
        if (w & 0x0040)
            s_.lsr[r1] = s_.lsr[r2];
        else
            s_.lsr[r2] = s_.lsr[r1];
        break;
    }

    // ---- op F, other forms (01 §6.2); no PCR change (I-60) ---------------------------
    case Op::ShiftRight: {
        const uint8_t r = lsrOf(in.r1(), false);
        putByte(r, x, static_cast<uint8_t>(getByte(r, x) >> 1));
        break;
    }
    case Op::ShiftRightDouble: {
        const uint8_t r = lsrOf(in.r1(), false);
        put(r, static_cast<uint16_t>(get(r) >> 1));
        break;
    }
    case Op::MoveZoneToZone:
    case Op::MoveZoneToNumeric: {   // I-59
        const uint8_t r = lsrOf(in.r1(), false);
        const uint8_t v = getByte(r, x);
        const uint8_t zone = getByte(lsrOf(in.r2(), false), (w & 0x0010) != 0) >> 4;
        const uint8_t low = in.operation == Op::MoveZoneToZone ? (v & 0xF) : (v >> 4);
        putByte(r, x, static_cast<uint8_t>((zone << 4) | low));
        break;
    }

    // ---- op B (01 §7) -------------------------------------------------------------------
    case Op::IoLoad:
    case Op::IoSense:
    case Op::SenseInterruptLevel:
    case Op::ProcessorSense:
    case Op::IoControlLoad:
    case Op::ProcessorLoad:
    case Op::IoControlSense:
    case Op::IoBranch: executeOpB(in, address); break;

    case Op::ProcessorCheckHalt:
    case Op::Undefined: undefinedAt = address; return false;
    }
    return true;
}

bool CspCore::executePrefix(const CspInstruction& in, uint16_t address, uint16_t& undefinedAt,
                            CspTraceRecord& record)
{
    // 3 S B dd and the instruction it modifies run as one unit (I-51).  The
    // modified instruction must itself be defined under a prefix (I-43).
    const auto at = static_cast<uint16_t>(address + 1);
    const uint16_t word = cs_.word(at);
    const CspInstruction modified = CspInstructionSet::decode(word, cs_.word(static_cast<uint16_t>(at + 1)),
                                                              family_.convention, in.word, true);
    if (!modified.defined) {
        // The prefix ran; the stop is the modified word's.
        emit(record);
        ++s_.instructions;
        record = CspTraceRecord{s_.instructions, s_.level, at, word, 0, 0};
        undefinedAt = at;
        return false;
    }
    // The MAR moves past both words first: a machine check while the pair
    // runs returns past the pair (P-33).
    regs_.setMarValue(static_cast<uint16_t>(at + modified.length));
    // EA = WR(B) + dd, unscaled; base 0 = no base (I-44).
    const uint8_t base = in.r1();
    const auto ea = static_cast<uint16_t>((base == 0 ? 0 : get(lsrOf(base, false))) + in.low8());
    const bool controlStorage = in.x();
    s_.lsr[kLsrEffectiveAddress] = ea;
    if (controlStorage) {
        if (!controlStorageOk(ea)) return true;
        if (cs_.badParity(ea)) machineCheck(kPebStorageCheck);
        s_.lsr[kLsrWordAtAddress] = cs_.word(ea);
    } else {
        // The main storage word at EA is the aligned halfword holding EA:
        // bytes EA with bit 0 off and on (section 18.4, INFERRED; it was
        // EA - 1, EA, I-49).
        uint8_t high = 0;
        uint8_t low = 0;
        if (!readMain(alignedHalfword(ea), high) || !readMain(static_cast<uint16_t>(ea | 1), low)) return true;
        s_.lsr[kLsrWordAtAddress] = static_cast<uint16_t>((high << 8) | low);
    }
    // The prefix and the instruction it modifies are two instructions to the
    // count and the trace, but one step: no interrupt or clock tick between.
    emit(record);
    ++s_.instructions;
    record = CspTraceRecord{s_.instructions, s_.level, at, word,
                            static_cast<uint16_t>(modified.length == 2 ? modified.secondWord : 0), 0};
    prefix_ = PrefixState{true, controlStorage, ea, false};
    s_.prefixPending = true;
    const bool ok = execute(modified, at, undefinedAt, record);
    const PrefixState done = prefix_;
    prefix_ = PrefixState{};
    s_.prefixPending = false;
    // What the instruction wrote into register 3 goes back to EA (I-46).
    if (done.dirty) {
        const uint16_t v = s_.lsr[kLsrWordAtAddress];
        if (done.controlStorage) {
            cs_.setWord(done.ea, v);
        } else if (writeMain(alignedHalfword(done.ea), static_cast<uint8_t>(v >> 8))) {
            writeMain(static_cast<uint16_t>(done.ea | 1), static_cast<uint8_t>(v & 0xFF));
        }
    }
    return ok;
}

void CspCore::executeOp4(const CspInstruction& in)
{
    // 4 X R1 ffff C R2: R1 the data register (the level's own, also under a
    // prefix), R2 the address register (2 / 3 are EA and the word at EA
    // under a prefix, I-47).  C = 0 leaves R2 unwritten; C = 1 steps it, +1
    // on even functions and -1 on odd ones (I-26, I-27).
    const bool x = in.x();
    const bool c = in.y();
    const uint8_t r1 = lsrOf(in.r1(), false);
    const uint8_t r2 = lsrOf(in.r2(), true);
    // A main storage load or store (byte or halfword) takes one CSP cycle
    // more than a control storage instruction: guest time moves on, the
    // instruction count does not (section 18.4: INFERRED lower bound,
    // ASSUMED value).
    if (in.operation == Op::LoadMain || in.operation == Op::StoreMain || in.operation == Op::LoadMainHalfword ||
        in.operation == Op::StoreMainHalfword) {
        s_.clockTime += kCspMainStorageExtraTenthNanos;
    }
    const bool mspRegister = in.operation == Op::ReadMspRegister || in.operation == Op::ReadMspRegisterPair ||
                             in.operation == Op::WriteMspRegister || in.operation == Op::WriteMspRegisterPair;
    if (mspRegister && s_.lsrBadParity[r2] != 0) {
        // An MSP register address from a register byte with bad parity is
        // checked by the MSP, not the CSP's data flow: an MSP check (PEB 01)
        // and no access (INFERRED, section 18.4).
        machineCheck(kPebMspCheck);
        msp_.mspAddressParityCheck(in.operation == Op::WriteMspRegister || in.operation == Op::WriteMspRegisterPair,
                                   (s_.lsrBadParity[r2] & 1) != 0);
        return;
    }
    // A storage address from a register byte with bad parity is also a
    // processor check and a time-out, PEB 1C with the data flow check
    // (single source, ASSUMED as in the research model).
    if (s_.lsrBadParity[r2] != 0 && in.operation != Op::ReadStorageControl &&
        in.operation != Op::WriteStorageControl)
        machineCheck(kPebProcessorCheck | 0x04);
    const uint16_t a2 = get(r2);
    const int step = c ? ((in.function() & 1) ? -1 : 1) : 0;
    const auto stepR2 = [&] {
        if (step != 0) put(r2, static_cast<uint16_t>(a2 + step));
    };

    switch (in.operation) {
    case Op::LoadControl:
    case Op::LoadControlByte: {
        // Word forms take a word address and ignore the BAR; byte forms a
        // byte address with the BAR as bit 16 (I-28).
        const bool byteForm = in.operation == Op::LoadControlByte;
        const uint32_t word = byteForm ? byteWord(a2) : a2;
        if (!controlStorageOk(word)) return;
        if (cs_.badParity(word)) machineCheck(kPebStorageCheck);
        if (byteForm) {
            const uint16_t v = cs_.word(word);
            putByte(r1, true, (a2 & 1) ? static_cast<uint8_t>(v & 0xFF) : static_cast<uint8_t>(v >> 8));
        } else {
            put(r1, cs_.word(word));
        }
        stepR2();
        return;
    }
    case Op::StoreControl:
    case Op::StoreControlByte: {
        const bool byteForm = in.operation == Op::StoreControlByte;
        const uint32_t word = byteForm ? byteWord(a2) : a2;
        if (!controlStorageOk(word)) return;
        // Storing a register byte with bad parity (P-37): storage control
        // byte bit 01 makes the store a storage check alone (PEB 80, no
        // data flow check) and the word keeps bad parity; storage control
        // register 0 bit 1000 adds a storage check to the data flow check
        // (I-31).  Otherwise it is the data flow check of any bad read.
        const bool bad = s_.lsrBadParity[r1] != 0;
        const auto sc0 = s_.storageControlRegisters.find(0);
        bool keepBad = false;
        if (bad && sc0 != s_.storageControlRegisters.end() && (sc0->second & 0x1000)) {
            machineCheck(kPebStorageCheck | kPebDataFlowParity);
        } else if (bad && (s_.storageControlByte & 0x01)) {
            machineCheck(kPebStorageCheck);
            keepBad = true;
        } else if (bad) {
            machineCheck(kPebDataFlowParity);
        }
        uint16_t v = s_.lsr[r1];
        if (byteForm) {
            const uint16_t old = cs_.word(word);
            const auto b = static_cast<uint8_t>(v >> 8);
            v = (a2 & 1) ? static_cast<uint16_t>((old & 0xFF00) | b) : static_cast<uint16_t>((old & 0x00FF) | (b << 8));
        }
        cs_.setWord(word, v, keepBad);   // a good store clears a bad-parity mark
        stepR2();
        return;
    }
    case Op::LoadMain: {
        uint8_t v = 0;
        if (!readMain(a2, v)) return;
        // R2 steps before the byte is written: with R1 = R2 the byte keeps
        // its half and the other half holds the stepped address, as for
        // RMPRB (section 18.4).
        stepR2();
        putByte(r1, x, v);
        return;
    }
    case Op::StoreMain: {
        const bool bad = (s_.lsrBadParity[r1 & 0x3F] & (x ? 2 : 1)) != 0;
        if (!writeMain(a2, getByte(r1, x))) return;
        if (bad) storedBadParity(a2);
        stepR2();
        return;
    }
    case Op::LoadMainHalfword:
    case Op::StoreMainHalfword: {
        // High byte at the lower address; R2 += 2 (01 §5.1).  The halfword is
        // the aligned one holding the address, with or without a prefix.  An
        // odd R2 stays odd; a prefix's EA steps from the halfword's address
        // (section 18.4).
        const uint16_t a = alignedHalfword(a2);
        const bool prefixed = prefix_.active && !prefix_.controlStorage && in.r2() == 2;
        const uint16_t next = static_cast<uint16_t>((prefixed ? a : a2) + 2);
        if (in.operation == Op::LoadMainHalfword) {
            uint8_t high = 0;
            uint8_t low = 0;
            if (!readMain(a, high) || !readMain(static_cast<uint16_t>(a + 1), low)) return;
            // With R1 = R2 the loaded halfword stays in the register: the
            // address step is lost (section 18.4, INFERRED).
            put(r2, next);
            put(r1, static_cast<uint16_t>((high << 8) | low));
            return;
        } else {
            const uint8_t bad = s_.lsrBadParity[r1 & 0x3F];
            const uint16_t v = get(r1);
            if (!writeMain(a, static_cast<uint8_t>(v >> 8)) ||
                !writeMain(static_cast<uint16_t>(a + 1), static_cast<uint8_t>(v & 0xFF)))
                return;
            if (bad & 2) storedBadParity(a);
            else if (bad & 1) storedBadParity(static_cast<uint16_t>(a + 1));
        }
        put(r2, next);
        return;
    }
    case Op::ReadMspRegister:
    case Op::ReadMspRegisterPair:
    case Op::WriteMspRegister:
    case Op::WriteMspRegisterPair: {
        // The MSP's register space, addressed by R2; then R2 -= 1, also for
        // the 2-byte forms (I-32).
        const auto reg = static_cast<uint16_t>(a2 & 0x1FF);
        uint16_t base = a2;
        switch (in.operation) {
        case Op::ReadMspRegister: putByte(r1, x, msp_.readMspRegister(reg)); break;
        case Op::ReadMspRegisterPair: put(r1, msp_.readMspRegisterPair(reg)); break;
        case Op::WriteMspRegister:
        case Op::WriteMspRegisterPair: {
            // A write with R1 = R2 writes the register as it is after the
            // decrement (INFERRED, section 18.4).
            const bool same = r1 == r2;
            if (same) put(r2, static_cast<uint16_t>(a2 - 1));
            const uint8_t bad = s_.lsrBadParity[r1 & 0x3F];
            if (in.operation == Op::WriteMspRegister) {
                msp_.writeMspRegister(reg, getByte(r1, x));
                if (bad & (x ? 2 : 1)) msp_.markMspRegisterBadParity(reg);
            } else {
                msp_.writeMspRegisterPair(reg, get(r1));
                // The pair's high byte is the odd register (R-03).
                if (bad & 2) msp_.markMspRegisterBadParity(static_cast<uint16_t>(reg | 1));
                if (bad & 1) msp_.markMspRegisterBadParity(static_cast<uint16_t>(reg & ~1));
            }
            if (!same) put(r2, static_cast<uint16_t>(a2 - 1));
            return;
        }
        default: break;
        }
        // A 1-byte read with R1 = R2 (no prefix) keeps the byte read and the
        // decrement applies to R2 as it is after the load.  A 2-byte read with R1 = R2 (no prefix) leaves the pair read in the
        // register: the decrement is lost, as LMH's step is (section 18.4).
        if (r1 == r2 && !prefix_.active && in.operation == Op::ReadMspRegisterPair) return;
        if (r1 == r2 && !prefix_.active) base = get(r2);
        put(r2, static_cast<uint16_t>(base - 1));
        return;
    }
    case Op::ReadStorageControl:
    case Op::WriteStorageControl: {
        // The 2-byte storage control register addressed by R2, then R2 -= 1
        // (I-31).  Never written registers read 0000.
        if (in.operation == Op::WriteStorageControl) {
            s_.storageControlRegisters[a2] = get(r1);
        } else {
            const auto it = s_.storageControlRegisters.find(a2);
            put(r1, it == s_.storageControlRegisters.end() ? 0 : it->second);
        }
        put(r2, static_cast<uint16_t>(a2 - 1));
        return;
    }
    case Op::IoStorage: {
        // 4 M 0 W C D V R2: one byte between storage at R2 and the device in
        // WR0 low (I-33).  W 1 into storage, C 1 control storage (a byte
        // address, as the byte forms), V steps R2, D 1 downwards.  The byte
        // the device is to fill starts as the storage byte, so a device
        // that transfers nothing (the channel itself) leaves storage as it
        // was.
        const uint16_t w = in.word;
        const bool toStorage = (w & 0x0040) != 0;
        const bool control = (w & 0x0020) != 0;
        const uint8_t device = getByte(lsrOf(0, false), false);
        uint8_t value = 0;
        if (control) {
            const uint32_t word = byteWord(a2);
            if (!controlStorageOk(word)) return;
            const uint16_t v = cs_.word(word);
            value = (a2 & 1) ? static_cast<uint8_t>(v & 0xFF) : static_cast<uint8_t>(v >> 8);
            const uint8_t before = value;
            io_.ioStorage(device, in.nibble1(), toStorage, value);
            if (ioObserved_) ioSeen(toStorage ? "RDCS" : "WTCS", device, in.nibble1(), value);
            if (toStorage && value != before) {
                cs_.setWord(word, (a2 & 1) ? static_cast<uint16_t>((v & 0xFF00) | value)
                                           : static_cast<uint16_t>((v & 0x00FF) | (value << 8)));
            }
        } else {
            if (!readMain(a2, value)) return;
            const uint8_t before = value;
            io_.ioStorage(device, in.nibble1(), toStorage, value);
            if (ioObserved_) ioSeen(toStorage ? "RDM" : "WTM", device, in.nibble1(), value);
            if (toStorage && value != before && !writeMain(a2, value)) return;
        }
        if (w & 0x0008) put(r2, static_cast<uint16_t>(a2 + ((w & 0x0010) ? -1 : 1)));
        return;
    }
    default: return;
    }
}

void CspCore::executeArithmetic(const CspInstruction& in)
{
    // Op 6: R1 byte X op R2 byte Y.  Op 7: R1 op R2 as words, or op R2's
    // byte Y for functions A and D.  Under a prefix R2 = 2 / 3 name EA and
    // the word at EA; R1 is the level's own register (I-50).
    const bool word = in.op == 0x7;
    const uint32_t mask = word ? 0xFFFF : 0xFF;
    const uint8_t f = in.function();
    const uint8_t r1 = lsrOf(in.r1(), false);
    const uint8_t r2 = lsrOf(in.r2(), true);
    const bool x = in.x();
    const int32_t a = word ? get(r1) : getByte(r1, x);
    const int32_t b = (!word || f == 0xA || f == 0xD) ? getByte(r2, in.y()) : get(r2);
    const int32_t n = in.low4() + 1;
    const int32_t carryIn = pcr().carry ? 1 : 0;
    const auto store = [&](int32_t v) {
        if (word)
            put(r1, static_cast<uint16_t>(v & 0xFFFF));
        else
            putByte(r1, x, static_cast<uint8_t>(v & 0xFF));
    };
    const auto add = [&](int32_t v) {
        store(v);
        ccArithmetic(v, v > static_cast<int32_t>(mask), mask);
    };
    const auto subtract = [&](int32_t v, bool keep) {
        if (keep) store(v);
        ccArithmetic(v, v >= 0, mask);
    };
    const auto logical = [&](int32_t v) {
        store(v);
        ccLogical(static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(v), mask);
    };
    switch (f) {
    case 0x0: add(a + n); break;                           // ADDN
    case 0x1: logical(a ^ b); break;                       // XR
    case 0x2:                                              // ZAR: logical class (I-74)
        store(b);
        ccLogical(static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(b), mask);
        break;
    case 0x3: logical(a | b); break;                       // OR
    case 0x4: subtract(a - b, false); break;               // CR: no store
    case 0x5: logical(a & ~b); break;                      // NCR
    case 0x6: logical(a & b); break;                       // NR
    case 0x7: logical(a | ~b); break;                      // OCR
    case 0x8: subtract(a - n, true); break;                // DEC
    case 0x9: add(a + b + carryIn); break;                 // ACYR
    case 0xA:                                              // SR.b (op 7 only, I-54)
    case 0xC: subtract(a - b, true); break;                // SR
    case 0xB:                                              // AR
    case 0xD: add(a + b); break;                           // AR.b (op 7 only)
    case 0xE: subtract(a - b - (1 - carryIn), true); break; // SCYR
    default: add(a + 1); break;                            // INC (I-56)
    }
}

void CspCore::executeOpB(const CspInstruction& in, uint16_t address)
{
    // B M f h rrr.  The device is WR0 low of the running level (00 is the
    // channel itself); the data byte is register rrr byte h (I-66).
    // Processor load and sense address the processor, not a device (I-68).
    const uint8_t device = getByte(lsrOf(0, false), false);
    const uint8_t m = in.nibble1();
    const bool high = in.y();
    const uint8_t r = lsrOf(in.r2(), false);
    // The byte as it stands, without the operand parity check (P-37).
    const auto rawByte = [this](uint8_t lsr, bool hi) {
        const uint16_t v = regs_.lsr(lsr);
        return static_cast<uint8_t>(hi ? v >> 8 : v & 0xFF);
    };
    switch (in.operation) {
    case Op::IoLoad: {
        const uint8_t v = getByte(r, high);
        io_.ioLoad(device, m, v);
        if (ioObserved_) ioSeen("IOL", device, m, v);
        break;
    }
    case Op::IoSense:
        loadSensed(r, high, io_.ioSenseDetail(device, m));
        if (ioObserved_) ioSeen("IOS", device, m, rawByte(r, high));
        break;
    case Op::SenseInterruptLevel:   // I-67
        putByte(r, high, io_.senseInterruptLevelStatus(device));
        if (ioObserved_) ioSeen("SILSB", device, m, rawByte(r, high));
        break;
    case Op::ProcessorSense: loadSensed(r, high, processor_.processorSenseDetail(m)); break;
    case Op::IoControlLoad: {
        const uint8_t v = getByte(r, high);
        io_.ioControlLoad(device, m, v);
        if (ioObserved_) ioSeen("IOCL", device, m, v);
        break;
    }
    case Op::ProcessorLoad:
        processor_.processorLoad(m, CspInstructionSet::processorLoadTakesRegister(m) ? getByte(r, high)
                                                                                      : in.low4());
        break;
    case Op::IoControlSense:
        loadSensed(r, high, io_.ioControlSenseDetail(device, m));
        if (ioObserved_) ioSeen("IOCS", device, m, rawByte(r, high));
        break;
    case Op::IoBranch: {
        // Two words; the 12-bit target in the second word replaces the low
        // bits of the address in the block of MAR + 1 (I-25).
        const auto next = static_cast<uint16_t>(address + 1);
        const bool met = io_.ioCondition(device, m);
        if (ioObserved_) ioSeen("IOBOC", device, m, met ? 1 : 0);
        if (met) regs_.setMarValue(static_cast<uint16_t>((next & 0xF000) | (in.secondWord & 0x0FFF)));
        break;
    }
    default: break;
    }
}

}  // namespace sim36::processors::microcode
