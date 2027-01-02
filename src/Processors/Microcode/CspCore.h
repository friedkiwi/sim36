// The CSP's fetch, decode and execute loop, the levels and the interrupt
// sampling between instructions.  Everything outside the processor goes
// through the ports (CspPorts.h).
//
// Rule ids: I-nn the instruction set, P-nn the processor state, as in the
// research notes; MspHardwareControl.h explains the grades.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspDebug.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/Microcode/CspWaitingLoop.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class CspCore : private ControlStore::Listener {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    // PEB bits the core itself raises (P-34).
    static constexpr uint8_t kPebStorageCheck = 0x80;     // a bad-parity control storage word read
    static constexpr uint8_t kPebDataFlowParity = 0x10;   // a bad-parity LSR byte read (P-37)
    static constexpr uint8_t kPebProcessorCheck = 0x08;   // control storage beyond the installed size (I-30)
    static constexpr uint8_t kPebMspCheck = 0x01;         // an MSP register address with bad parity (18.4)
    // A CSP main storage access through a protected or invalid ATR is a
    // machine check (I-06); which PEB bit it sets is PARKED (B-O4), so none.
    static constexpr uint8_t kPebStorageException = 0x00;

    CspCore(CspState& state, ControlStore& cs, const CspFamily& family, CspMspPort& msp, CspIoPort& io,
            CspProcessorPort& processor);
    ~CspCore() override;
    CspCore(const CspCore&) = delete;
    CspCore& operator=(const CspCore&) = delete;

    // The CSP's power-on reset: levels, latches and enables to their reset
    // values, the main level's MAR at 0000.  Control storage and the LSRs
    // are left as they are.
    void reset();

    // Take a pending interrupt if one is due, then run one instruction.
    // False when the CSP is stopped (CspState::stop says why) and nothing
    // ran.  A stop the instruction itself makes (a wait, a power-off
    // request) comes after it: that step returns true, the next false.
    // An op-3 prefix and the instruction it modifies run as one step (no
    // interrupt, one clock tick between them) but count and trace as two.
    bool step();
    // Run up to `limit` instructions; returns how many ran.
    uint64_t run(uint64_t limit);

    // ---- waiting loops (CspWaitingLoop.h, docs/hardware-csp.md section 22) --
    // Between startSkipping() and stopSkipping() the core sleeps through a
    // main level loop that only waits: each step moves the time and the count,
    // and the registers and the words the loop stores into are behind until
    // settle().  The run loop has the two around each run, so nothing outside
    // one meets a sleeping core.  What runs inside one and uses the CSP's main
    // level registers or control storage, or is about to change the answer of
    // a steady sense, calls settle() first; a store into control storage does
    // it by itself.
    //
    // Nothing is skipped while a trace, the history, a breakpoint, an event
    // condition or a watch wants to see the instructions; one set during a run
    // ends the skipping until the next.
    void startSkipping();
    void stopSkipping();
    // Off: every instruction runs (to compare the two).
    void setSkipWaiting(bool on) { skipWaiting_ = on; }
    bool skipWaiting() const { return skipWaiting_; }
    bool asleep() const { return asleep_; }
    // Awake, with everything as the skipped steps leave it.
    void settle()
    {
        if (asleep_) catchUp();
    }
    // The same before someone outside changes a register of the main level:
    // a pass being watched did not run as the next one would.
    void disturb()
    {
        settle();
        loop_.disturb();
    }
    // How many of the next steps, and no more than `instructions` allow, would
    // only move the time and the count; 0 when awake.
    uint64_t quietSteps(uint64_t instructions = ~uint64_t{0}) const;
    // That many steps in one.
    void passSteps(uint64_t steps);
    // Steps slept through since power-on (not guest state).
    uint64_t skippedSteps() const { return skippedSteps_; }

    // ---- the monitor's breakpoints and watchpoints (`break cs`, `watch cs`)
    // A breakpoint stops the CSP before the instruction at its control
    // storage address runs, at any level: after the clock tick and the
    // interrupt sampling that lead to it, before anything of the instruction.
    // A store into a watched word (ControlStore::addWatch) is reported to
    // onWatchStore and the CSP runs on, as the MSP's watch does.  resume()
    // lets the next step() go on from a breakpoint: it runs that instruction
    // without stopping at it again and without a second tick or sampling.  With none set, the cost
    // per instruction is one empty check.
    // Called for each store into a watched word: the word, its value before
    // and after, and the address of the instruction that stored it (the MAR
    // for a store from outside an instruction, such as `poke cs`).
    std::function<void(uint16_t address, uint16_t before, uint16_t after, uint16_t at)> onWatchStore;
    // While an instruction runs: true, and `at` is its control storage
    // address.  A main storage watch names the CSP instruction that stored.
    bool executingInstruction(uint16_t& at) const
    {
        at = executingAddress_;
        return executing_;
    }
    // `report`: the breakpoint prints a line through onReport and the CSP
    // runs on, as a watchpoint does (`break cs <a> report`).
    void setBreakpoint(uint16_t address, const std::string& name, bool report = false)
    {
        stopSkipping();
        breakpoints_[address] = name;
        if (report) reporting_.insert(address);
        else reporting_.erase(address);
    }
    bool clearBreakpoint(uint16_t address)
    {
        reporting_.erase(address);
        return breakpoints_.erase(address) != 0;
    }
    void clearBreakpoints()
    {
        breakpoints_.clear();
        reporting_.clear();
    }
    const std::map<uint16_t, std::string>& breakpoints() const { return breakpoints_; }
    bool reportingBreakpoint(uint16_t address) const { return reporting_.count(address) != 0; }
    const std::set<uint16_t>& reportingBreakpoints() const { return reporting_; }

    // ---- the event conditions, the history ring, the I/O log, symbols
    // (CspDebug, section 17.6).  Change them through debug(), then call
    // debugChanged(): the core consults them only while one is set.
    CspDebug& debug();
    const CspDebug* debugState() const { return debug_.get(); }
    void debugChanged();
    // A controller processor's core is built again at each power-on; its
    // debug state moves to the new one.
    std::unique_ptr<CspDebug> takeDebug();
    void adoptDebug(std::unique_ptr<CspDebug> debug);
    // Where reporting breakpoints and conditions print, and `trace io`'s
    // lines go.  Unset: reports are dropped.
    std::function<void(const std::string&)> onReport;
    std::function<void(const std::string&)> onIoTrace;
    // The processor's names in those lines: "cs" / "csp", "cs:c0" / "csp:c0".
    std::string spaceName = "cs";
    std::string processorName = "csp";
    // The one status a report shows: count, level, SRC, MAR, WR0-7.
    std::string reportStatus() const;
    // Stop as at a breakpoint for a cause outside the CSP (the MSP reached
    // one of its own): the CSP's next instruction has not begun.
    void stopForBreakpoint(const std::string& detail);
    // Whether the CSP is stopped at a breakpoint or a watchpoint, the stops
    // resume() passes.
    bool atDebugStop() const { return s_.stop == CspStop::Breakpoint; }
    // Let the next step() pass a breakpoint or watchpoint stop.  Nothing for
    // any other stop.
    void resume();

    // Raise a machine check from outside an instruction (a device, the
    // bridge).  Taken after the current instruction, as the hardware does.
    void machineCheck(uint8_t pebBits);

    CspRegisterFile& registers() { return regs_; }
    void setTraceSink(CspTraceSink* sink)
    {
        stopSkipping();
        trace_ = sink;
        updateTraced();
    }
    CspTraceSink* traceSink() const { return trace_; }

private:
    // The base + displacement prefix while the instruction it modifies runs.
    struct PrefixState {
        bool active = false;
        bool controlStorage = false;   // S: 1 control storage, 0 main storage
        uint16_t ea = 0;
        bool dirty = false;            // register 3 (LSR 2B) was written: store it back (I-46)
    };

    // ---- levels -----------------------------------------------------------
    void enterLevel(CspLevel to);
    bool interrupted(CspLevel level) const;
    void sampleInterrupts();
    void takeMachineCheck(uint16_t address);
    void endLevels();
    void afterInstruction(CspLevel levelBefore, uint16_t address);
    void stopAt(CspStop why, uint16_t address, const std::string& detail);
    // The fetch, decode and execute of step(), once the clock has ticked and
    // interrupts are sampled.  `passBreakpoint`: resuming at the address of
    // the breakpoint that stopped the CSP.
    bool executeNext(bool passBreakpoint);
    // The instruction at `address` of the running level.
    CspInstruction fetch(uint16_t address)
    {
        const uint16_t word = cs_.word(address);
        // An op 3 is a JIO after F,B (I-22): the word before it is BFAB, or
        // processor control has latched F,B; the op 3 consumes the latch.
        uint16_t previous = 0;
        if ((word >> 12) == 0x3) {
            previous = s_.baseDisplacementDisabled ? CspInstructionSet::kDisableBaseDisplacement
                                                   : cs_.word(static_cast<uint16_t>(address - 1));
            s_.baseDisplacementDisabled = false;
        }
        return decoder_.decode(word, cs_.word(static_cast<uint16_t>(address + 1)), family_.convention, previous,
                               false);
    }
    bool resumeStep();
    // step() from the clock tick on.
    bool stepTicked();
    bool stepAsleep();
    void catchUp();
    // ControlStore::Listener
    void storing(uint16_t address, uint16_t value, bool badParity) override;
    void replacing() override;

    // ---- execution ---------------------------------------------------------
    // False: the instruction (or the one a prefix modifies) is undefined.
    // `runningAt` is the running instruction's address; a prefix moves it on
    // to the instruction it modifies.
    bool execute(const CspInstruction& in, uint16_t address, uint16_t& runningAt);
    bool executePrefix(const CspInstruction& in, uint16_t address, uint16_t& runningAt);
    // One trace record per instruction, the one that stops the CSP too, and
    // only while something takes them (traced_).  beginRecord() notes what
    // the instruction may change; emitRecord() adds the reference code and
    // hands the record on.
    void beginRecord(CspLevel level, uint16_t address, const CspInstruction& in)
    {
        if (!traced_) return;
        record_ = CspTraceRecord{s_.instructions, level, address, in.word,
                                 static_cast<uint16_t>(in.length == 2 ? in.secondWord : 0), 0};
    }
    void emitRecord()
    {
        if (traced_) handOnRecord();
    }
    void handOnRecord();
    void updateTraced() { traced_ = trace_ != nullptr || debugActive_; }
    void debugAfterInstruction(const CspTraceRecord& record);
    // An I/O operation of the running instruction, for `trace io` and
    // `break csp io`; called only while ioObserved_.
    void ioSeen(const char* operation, uint8_t device, uint8_t m, uint16_t value);
    void executeOp4(const CspInstruction& in);
    void executeArithmetic(const CspInstruction& in);
    void executeOpB(const CspInstruction& in, uint16_t address);

    // ---- registers ---------------------------------------------------------
    // The LSR of register number n of the running level.  `aliased`: in a
    // position where, under a prefix, 2 means LSR 2A and 3 LSR 2B (I-45).
    uint8_t lsrOf(uint8_t n, bool aliased) const;
    // Operand reads check the bytes' parity marks (P-37); writes clear them.
    uint16_t get(uint8_t lsr);
    void put(uint8_t lsr, uint16_t value);
    uint8_t getByte(uint8_t lsr, bool high);
    void putByte(uint8_t lsr, bool high, uint8_t value);
    // A sense's answer into register byte `high` of `lsr`.
    void loadSensed(uint8_t lsr, bool high, const CspSensed& sensed);

    // ---- the condition latches of the running level (01 §8) ----------------
    CspConditions& pcr() { return s_.conditions[static_cast<int>(s_.level)]; }
    bool condition(uint8_t c);
    void setPositiveNegativeZero(bool positive, bool negative, bool zero);
    void ccArithmetic(int32_t result, bool carry, uint32_t mask);
    void ccLogical(uint32_t a, uint32_t b, uint32_t result, uint32_t mask);
    void ccCompare(uint32_t a, uint32_t b);
    void ccTestMask(uint8_t value, uint8_t mask);

    // ---- storage -----------------------------------------------------------
    // The word holding control storage byte address `a`, the BAR as bit 16 (I-28).
    bool evenMainStorageWord(uint8_t lsr) const;
    void storedBadParity(uint16_t address);
    // The aligned main storage halfword holding a byte address (18.4).
    static uint16_t alignedHalfword(uint16_t a) { return static_cast<uint16_t>(a & 0xFFFE); }
    uint32_t byteWord(uint16_t a) const;
    // A control storage word the running instruction reads or writes:
    // false (and a machine check) beyond the installed size (I-30).
    bool controlStorageOk(uint32_t word);
    // Main storage through the bridge: false (and a machine check) when the
    // bridge refuses the access (I-06).
    bool readMain(uint16_t address, uint8_t& value);
    bool writeMain(uint16_t address, uint8_t value);

    CspState& s_;
    ControlStore& cs_;
    const CspFamily& family_;
    const CspDecodeTable& decoder_;
    CspMspPort& msp_;
    CspIoPort& io_;
    CspProcessorPort& processor_;
    CspRegisterFile regs_;
    CspTraceSink* trace_ = nullptr;
    // A trace sink or the debug state takes the records.
    bool traced_ = false;
    CspTraceRecord record_;
    PrefixState prefix_;

    // ---- waiting loops ------------------------------------------------------
    CspWaitingLoop loop_;
    bool skipWaiting_ = true;
    bool skipping_ = false;       // between startSkipping() and stopSkipping(), and nobody watches
    bool asleep_ = false;
    bool catchingUp_ = false;     // the skipped steps are being run
    bool noted_ = false;          // the running instruction is part of a watched loop
    uint64_t skippedSteps_ = 0;

    // ---- the monitor's debug state ---------------------------------------
    std::map<uint16_t, std::string> breakpoints_;
    std::set<uint16_t> reporting_;
    std::unique_ptr<CspDebug> debug_;
    bool debugActive_ = false;
    bool ioObserved_ = false;
    std::vector<const CspCondition*> hits_;
    std::string pendingDebugStop_;
    // The instruction being executed, for a watched store's report.
    bool executing_ = false;
    uint16_t executingAddress_ = 0;
    bool resumeRequested_ = false;
    // The stop is at a control storage breakpoint: the instruction at
    // stopAddress has had its tick and sampling and not yet run.
    bool stoppedBeforeInstruction_ = false;
};

}  // namespace sim36::processors::microcode
