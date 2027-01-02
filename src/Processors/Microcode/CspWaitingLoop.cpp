#include "Processors/Microcode/CspWaitingLoop.h"

#include <algorithm>
#include <utility>

namespace sim36::processors::microcode {

namespace {

using Op = CspOperation;

bool equal(const CspConditions& a, const CspConditions& b)
{
    return a.flag == b.flag && a.positive == b.positive && a.negative == b.negative && a.zero == b.zero &&
           a.carry == b.carry && a.equal == b.equal;
}

// Processor senses that only read what State has: the storage error and
// control bytes, the level code, run control, the PEB, the PCR and the BAR.
bool steadyProcessorSense(uint8_t m)
{
    return m == 0x0 || m == 0x1 || m == 0x3 || m == 0x4 || m == 0xA || m == 0xB || m == 0xC;
}

// Processor loads that only change what State has: the condition latches,
// interrupts on and off, and the retry latch in run control.
bool steadyProcessorLoad(uint8_t m, uint8_t sub)
{
    switch (m) {
    case 0x1:
    case 0x8:
    case 0xB: return sub == 0xF;
    case 0xE: return sub == 0x5 || sub == 0x6;
    case 0xF: return sub == 0x6;
    default: return false;
    }
}

}  // namespace

void CspWaitingLoop::Loop::clear()
{
    steps.clear();
    words.clear();
    written.clear();
    senses.clear();
    instructions = 0;
    prefixed = false;
}

CspWaitingLoop::State CspWaitingLoop::capture() const
{
    State n;
    std::copy_n(s_.lsr.begin(), kMainRegisters, n.lsr.begin());
    n.effectiveAddress = s_.lsr[kEffectiveAddress];
    n.wordAtAddress = s_.lsr[kWordAtAddress];
    n.conditions = s_.conditions[static_cast<std::size_t>(CspLevel::Main)];
    unsigned bad = s_.lsrBadParity[kEffectiveAddress] | s_.lsrBadParity[kWordAtAddress];
    for (std::size_t i = 0; i < kMainRegisters; ++i) bad |= s_.lsrBadParity[i];
    n.badParity = bad != 0;
    n.interruptsEnabled = s_.interruptsEnabled;
    n.enablePending = s_.enablePending;
    n.checksEnabled = s_.checksEnabled;
    n.bankAddress = s_.bankAddress;
    n.baseDisplacementDisabled = s_.baseDisplacementDisabled;
    n.processorErrorByte = s_.processorErrorByte;
    n.storageErrorByte = s_.storageErrorByte;
    n.storageControlByte = s_.storageControlByte;
    n.runControl = s_.runControl;
    return n;
}

// The prefix's two registers count only in a loop with a prefix: no other
// reads or writes them, and an interrupt handler with one changes them.
bool CspWaitingLoop::same(const State& a, const State& b, bool prefixed)
{
    return a.lsr == b.lsr &&
           (!prefixed || (a.effectiveAddress == b.effectiveAddress && a.wordAtAddress == b.wordAtAddress)) &&
           equal(a.conditions, b.conditions) && a.badParity == b.badParity &&
           a.interruptsEnabled == b.interruptsEnabled && a.enablePending == b.enablePending &&
           a.checksEnabled == b.checksEnabled && a.bankAddress == b.bankAddress &&
           a.baseDisplacementDisabled == b.baseDisplacementDisabled &&
           a.processorErrorByte == b.processorErrorByte && a.storageErrorByte == b.storageErrorByte &&
           a.storageControlByte == b.storageControlByte && a.runControl == b.runControl;
}

bool CspWaitingLoop::sensesAnswer(const Loop& loop) const
{
    return std::all_of(loop.senses.begin(), loop.senses.end(), [this](const Sense& q) {
        uint8_t v = 0;
        return io_.steadySense(q.device, q.m, v) && v == q.value;
    });
}

// ---- the known loop ------------------------------------------------------------

bool CspWaitingLoop::atHome()
{
    if (!same(capture(), home_, loop_.prefixed) || !sensesAnswer(loop_)) return false;
    return !stored_ || wordsAreHome();
}

bool CspWaitingLoop::wordsAreHome()
{
    const auto differs = [this](const Word& w) { return cs_.word(w.address) != w.value || cs_.badParity(w.address); };
    // The word an interrupt handler sets for the loop differs again and
    // again: look there first.
    if (differs(loop_.words[suspect_])) return false;
    const auto at = std::find_if(loop_.words.begin(), loop_.words.end(), differs);
    if (at != loop_.words.end()) {
        suspect_ = static_cast<std::size_t>(at - loop_.words.begin());
        return false;
    }
    stored_ = false;
    return true;
}

uint64_t CspWaitingLoop::pass(uint64_t n)
{
    const uint64_t size = loop_.steps.size();
    uint64_t count = n / size * loop_.instructions;
    for (uint64_t rest = n % size; rest > 0; --rest) count += pass();
    return count;
}

void CspWaitingLoop::settled()
{
    since_ = 0;
    home_ = capture();
    for (const std::size_t i : loop_.written) loop_.words[i].value = cs_.word(loop_.words[i].address);
}

// ---- finding a loop ------------------------------------------------------------

void CspWaitingLoop::unmark(const Loop& loop, uint8_t marks)
{
    for (const Word& w : loop.words) cs_.setMarks(w.address, static_cast<uint8_t>(cs_.marks(w.address) & ~marks));
}

// Watch from the state before this step.
void CspWaitingLoop::startWatching(uint32_t window)
{
    start_ = capture();
    if (start_.badParity) {   // a check waits for the next use of the register
        stopWatching(kLongestPause);
        return;
    }
    window_ = window;
    unmark(watched_, kWatchRead | kWatchWritten);
    watched_.clear();
    watching_ = true;
    takesInterrupt_ = s_.interruptsEnabled && !s_.enablePending;
    interrupted_ = false;
    disturbed_ = false;
}

void CspWaitingLoop::stopWatching(uint32_t pause)
{
    unmark(watched_, kWatchRead | kWatchWritten);
    watched_.clear();
    watching_ = false;
    pause_ = pause;
}

// Nothing found: the next watch waits longer.
bool CspWaitingLoop::giveUp()
{
    stopWatching(nextPause_);
    nextPause_ = std::min(2 * nextPause_, kLongestPause);
    return false;
}

void CspWaitingLoop::interrupted()
{
    if (!watching_ || interrupted_) return;
    left_ = capture();
    interrupted_ = true;
}

bool CspWaitingLoop::watchedLoopCloses()
{
    if (disturbed_) return giveUp();
    if (interrupted_) {
        interrupted_ = false;
        if (!same(capture(), left_, true)) return giveUp();
    }
    if (watched_.steps.empty()) return false;
    if (s_.lsr[kMar] == start_.lsr[kMar] && same(capture(), start_, watched_.prefixed) && sensesAnswer(watched_) &&
        std::all_of(watched_.written.begin(), watched_.written.end(), [this](std::size_t i) {
            return cs_.word(watched_.words[i].address) == watched_.words[i].value;
        })) {
        // Back where the watch began, with everything as it was.
        if (known_) unmark(loop_, kRead | kWritten);
        unmark(watched_, kWatchRead | kWatchWritten);
        std::swap(loop_, watched_);
        for (const Word& w : loop_.words) cs_.setMarks(w.address, static_cast<uint8_t>(cs_.marks(w.address) | kRead));
        for (const std::size_t i : loop_.written) {
            const uint16_t a = loop_.words[i].address;
            cs_.setMarks(a, static_cast<uint8_t>(cs_.marks(a) | kWritten));
        }
        known_ = true;
        home_ = start_;
        next_ = since_ = 0;
        stored_ = false;
        suspect_ = 0;
        watched_.clear();
        watching_ = false;
        pause_ = nextPause_ = kShortestPause;
        return true;
    }
    if (watched_.steps.size() >= window_) {
        if (window_ >= kLongest) {
            stopWatching(kNoLoopPause);
            return false;
        }
        startWatching(std::min(2 * window_, kLongest));
    }
    return false;
}

bool CspWaitingLoop::reads(uint32_t address)
{
    // An access beyond installed storage, or to a word with bad parity, is a
    // machine check.
    if (!cs_.installed(address) || cs_.badParity(address)) return false;
    const auto a = static_cast<uint16_t>(address);
    const uint8_t marks = cs_.marks(a);
    if ((marks & kWatchRead) == 0) {
        cs_.setMarks(a, static_cast<uint8_t>(marks | kWatchRead));
        watched_.words.push_back({a, cs_.word(a)});
    }
    return true;
}

bool CspWaitingLoop::writes(uint32_t address)
{
    if (!reads(address)) return false;
    const auto a = static_cast<uint16_t>(address);
    const uint8_t marks = cs_.marks(a);
    if ((marks & kWatchWritten) != 0) return true;
    cs_.setMarks(a, static_cast<uint8_t>(marks | kWatchWritten));
    const auto at = std::find_if(watched_.words.begin(), watched_.words.end(),
                                 [a](const Word& w) { return w.address == a; });
    watched_.written.push_back(static_cast<std::size_t>(at - watched_.words.begin()));
    return true;
}

bool CspWaitingLoop::note(const CspInstruction& in, uint16_t address)
{
    Step step;
    step.takesInterrupt = takesInterrupt_;
    CspInstruction op = in;
    uint16_t at = address;
    bool ok = reads(address);
    if (in.operation == Op::Prefix) {
        // A main storage prefix reads main storage, which the MSP changes.
        // It is a prefix for what stands on either side of it.
        at = static_cast<uint16_t>(address + 1);
        ok = ok && in.x() && reads(static_cast<uint16_t>(address - 1)) && reads(at);
        if (!ok) return giveUp();
        op = CspInstructionSet::decode(cs_.word(at), cs_.word(static_cast<uint16_t>(at + 1)), family_.convention,
                                       in.word, true);
        const uint16_t base = in.r1() == 0 ? uint16_t{0} : s_.lsr[in.r1()];
        const auto ea = static_cast<uint16_t>(base + in.low8());
        const bool looksOnly = op.operation == Op::TestMask || op.operation == Op::CompareImmediate;
        ok = looksOnly ? reads(ea) : writes(ea);
        step.instructions = 2;
        watched_.prefixed = true;
    } else if (in.length == 2) {
        ok = ok && reads(static_cast<uint16_t>(address + 1));
    }
    switch (op.operation) {
    case Op::Branch:
    case Op::BranchAndLink:
    case Op::Jump:
    case Op::Return:
    case Op::BranchExtended:
    case Op::BranchAndLinkExtended:
    case Op::HexBranchNumeric:
    case Op::HexBranchZone:
    case Op::TestMask:
    case Op::SetBitsOff:
    case Op::SetBitsOn:
    case Op::LoadImmediate:
    case Op::CompareImmediate:
    case Op::SubtractImmediate:
    case Op::Arithmetic:
    case Op::ShiftRight:
    case Op::ShiftRightDouble:
    case Op::MoveZoneToZone:
    case Op::MoveZoneToNumeric: break;
    case Op::DirectLoad: ok = ok && reads((at & 0xF000u) | (op.word & 0x7Fu)); break;
    case Op::DirectStore: ok = ok && writes((at & 0xF000u) | (op.word & 0x7Fu)); break;
    case Op::LoadControl:
    case Op::StoreControl:
    case Op::LoadControlByte:
    case Op::StoreControlByte: {
        // The address register under a prefix is the prefix's own.
        if (in.operation == Op::Prefix) return giveUp();
        const bool byteForm = op.operation == Op::LoadControlByte || op.operation == Op::StoreControlByte;
        const uint32_t a = s_.lsr[op.r2()];
        const uint32_t word = byteForm ? ((s_.bankAddress ? 0x10000u : 0u) | a) >> 1 : a;
        const bool load = op.operation == Op::LoadControl || op.operation == Op::LoadControlByte;
        ok = ok && (load ? reads(word) : writes(word));
        break;
    }
    case Op::ProcessorSense: ok = ok && steadyProcessorSense(op.nibble1()); break;
    case Op::ProcessorLoad: ok = ok && steadyProcessorLoad(op.nibble1(), op.low4()); break;
    case Op::IoSense: {
        Sense q;
        q.device = static_cast<uint8_t>(s_.lsr[0] & 0xFF);
        q.m = op.nibble1();
        ok = ok && io_.steadySense(q.device, q.m, q.value);
        watched_.senses.push_back(q);
        break;
    }
    default: ok = false; break;
    }
    if (!ok) return giveUp();
    watched_.steps.push_back(step);
    watched_.instructions += step.instructions;
    return true;
}

// ---- stores from outside ---------------------------------------------------------

bool CspWaitingLoop::storing(uint16_t address, uint16_t value, bool badParity, bool own)
{
    const uint8_t marks = cs_.marks(address);
    // The same value again changes nothing, unless the loop itself leaves
    // other values there during a pass.
    const bool changes = badParity || cs_.word(address) != value;
    const bool known = (marks & kRead) != 0 && (changes || (marks & kWritten) != 0);
    if (known) stored_ = true;
    if (!own && (marks & kWatchRead) != 0 && (changes || (marks & kWatchWritten) != 0)) disturbed_ = true;
    return known;
}

void CspWaitingLoop::forget()
{
    if (known_) unmark(loop_, kRead | kWritten);
    loop_.clear();
    known_ = false;
    next_ = since_ = suspect_ = 0;
    stopWatching(kShortestPause);
    nextPause_ = kShortestPause;
}

}  // namespace sim36::processors::microcode
