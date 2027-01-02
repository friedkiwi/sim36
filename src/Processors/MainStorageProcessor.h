// The main storage processor: the 16-bit processor that runs SSP and
// applications.  Decode is complete; execution covers all 28 instructions.
// Anything the machine would not do stops the processor and says so rather
// than guessing.
//
// The core is exception-free.  A reference outside guest storage or to a
// protected page is detected at the access, the remainder of the instruction
// is abandoned exactly where the hardware would have taken its exception,
// and the disposition (a stop, or delivery of the level 5 interrupt to the
// control processor) is decided once at the end of the step.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/InstructionSet.h"
#include "Processors/MspHardware.h"

namespace sim36::processors::microcode { class CspArchive; }

namespace sim36::processors {

class MspServiceHost;

class MainStorageProcessor {
public:
    // Its part of a microcode CSP checkpoint (Microcode/CspArchive.h).
    void checkpoint(microcode::CspArchive& a);
    MainStorageProcessor(machine::MachineState& m, MspServiceHost& csp, monitor::Tracer& trace)
        : m_(m), csp_(csp), trace_(trace) {}

    bool stopped() const { return stopped_; }
    const std::string& stopReason() const { return stopReason_; }
    long long instructionsExecuted() const { return instructions_; }
    // Softstop is honoured only after branch, jump and other instructions
    // that modify neither instructions nor data.  SSP mutates shared data
    // without locks and relies on this.
    bool atPreemptionPoint() const { return atPreemptionPoint_; }
    // The last instruction was a backward jump to itself.
    bool atSelfLoop() const { return instructionOp_ == InstructionSet::kJumpBackwardOpcode && m_.msp.iar == instructionIar_; }

    // Read-only monitor observation immediately before instruction fetch.
    std::function<void(uint16_t)> onBeforeInstruction;

    // ---- execution breakpoints ----------------------------------------
    // Halt when the guest IAR reaches an address, name it, let the operator
    // dump or poke, then continue.  Keyed by the 16-bit LOGICAL IAR.
    struct MemberBreakpoint {
        uint16_t address = 0;
        uint16_t offset = 0;
        std::string member;
        std::string description;
    };
    // `report`: the breakpoint calls onBreakpointReport and the MSP runs on
    // (`break <a> report`, docs/hardware-csp.md section 17.6).
    void setBreakpoint(uint16_t address, const std::string& description, bool report = false);
    bool clearBreakpoint(uint16_t address);
    bool reportingBreakpoint(uint16_t address) const { return reportingBreakpoints_.count(address) != 0; }
    std::function<void(uint16_t iar, const std::string& description)> onBreakpointReport;

    // ---- the history ring (`trace history`, `show cpu history|hot`) ---
    // The last kHistoryCapacity instructions fetched, while the tracer's
    // TraceHistory flag is on: count, IAR and the instruction's bytes.
    struct HistoryEntry {
        long long count = 0;
        uint16_t iar = 0;
        uint8_t length = 0;
        std::array<uint8_t, InstructionSet::kMaxLength> raw{};
    };
    static constexpr std::size_t kHistoryCapacity = 65536;
    std::size_t historyCount() const { return historyCount_; }
    // The last n entries, oldest first.
    std::vector<HistoryEntry> history(std::size_t n) const;
    // An entry's instruction, decoded from the bytes it recorded.
    static Instruction decodeHistory(const HistoryEntry& e);
    void setMemberBreakpoint(uint16_t address, uint16_t offset, const std::string& member,
                             const std::string& description);
    bool clearMemberBreakpoint(uint16_t address, const std::string& member);
    void clearAllBreakpoints();
    const std::map<uint16_t, std::string>& breakpoints() const { return breakpoints_; }
    std::vector<MemberBreakpoint> memberBreakpoints() const;
    const std::string& lastBreakpointDescription() const { return lastBreakpointDescription_; }

    // ---- patch-on-reach ------------------------------------------------
    // When the guest IAR reaches a registered address, apply a memory or
    // register patch and CONTINUE, so a hypothesised value can be forced
    // exactly at the instruction that reads it.
    struct IarPatch { int kind = 0; int a = 0; int v = 0; };   // kind: 0 mem8, 1 mem16, 2 WR, 3 XR1, 4 XR2
    void addPatch(uint16_t iar, const IarPatch& p) { patches_[iar].push_back(p); }
    void clearPatches() { patches_.clear(); }
    const std::map<uint16_t, std::vector<IarPatch>>& patchList() const { return patches_; }

    // Optional member-name filter for breakpoints and for the full
    // instruction trace: many SSP modules share load base 0x1000.
    std::string breakMemberFilter;
    std::string traceMemberFilter;
    // Resolve the active member for the current IAR and task (with a +offset
    // suffix), and the exact member name alone; empty when unknown.
    std::function<std::string()> memberResolver;
    std::function<std::string()> memberNameResolver;

    void reset();
    void start()
    {
        stopped_ = false;
        stopReason_.clear();
        stoppedAtBreakpoint_ = false;
        m_.noteCheckStop(machine::MachineState::CheckStop::None);
    }
    // Stopped by one of the operator's breakpoints (break, breakm), not by
    // the guest or the CSP.
    bool stoppedAtBreakpoint() const { return stoppedAtBreakpoint_; }
    void restoreCheckpoint(bool stopped, const std::string& reason, long long instructions, bool atPreemptionPoint);
    void hardstop() { stop("hardstop"); }
    void softstop() { if (atPreemptionPoint_) stop("softstop"); }
    // Stop with a stated reason: the control processor owns every
    // transition out of Running, including "nothing left to dispatch".
    void halt(const std::string& why) { stop(why); }
    // The same for a machine check of its own.
    void haltAtCheck(const std::string& why) { stop(why, machine::MachineState::CheckStop::Processor); }

    // Decode at a guest (real) address without executing or advancing.
    Instruction decode(int address);

    // Execute one instruction.  False when the processor stopped.
    bool step();

    // ---- hardware surfaces ---------------------------------------------
    // Off unless a control processor that drives the MSP as the hardware
    // does enables them; the native model never does, and with them off the
    // MSP behaves exactly as it always has.  With them on, the MSP stops
    // itself on every instruction it does not perform (F4, FC and F5
    // included) and on a storage exception, latches the cause and raises a
    // level 5 request; it honours the soft stop, the step mode and the MS
    // address compare; and SB1 40 selects task ATR group 1.  Enabling twice
    // returns the same control.
    MspHardwareControl& enableHardwareSurfaces(MspCardGeneration generation);
    MspHardwareControl* hardware() { return hw_.get(); }
    bool hardwareSurfaces() const { return hw_ != nullptr; }
    // The task ATR group the MSP translates through: group 0 (C0-DF) unless
    // the hardware surfaces are on and SB1 40 selects group 1 (80-9F).
    int taskAtrBase() const { return taskAtrBase_; }

private:
    friend class MspHardware;

    bool execute();
    bool hardwareStep();
    // The MSP stops itself (hardware surfaces on): set the IAR, latch, and
    // hand the stop to the control processor.  False unless it resumes.
    bool indexesThroughBadRegister(const Instruction& insn) const;
    bool storesBadRegister(const Instruction& insn) const;
    bool hardwareStop(MspStopCause cause, uint16_t iarAfter, uint8_t r, bool latchOpcode);
    // A control processor deferred an event the MSP cannot defer.
    bool deferredWithoutSurfaces(const std::string& call);
    bool nextIsSupervisorCall();
    void compareAccess(uint16_t logical, int real, uint8_t inhibitBit)
    {
        if (hw_->compareHit(logical, real, inhibitBit)) compareHit_ = true;
    }
    enum class Abort { None, Addressing, Protection };

    // Whether anything has to run before an instruction: a patch, a
    // breakpoint or an observer.
    bool hooked() const
    {
        return !patches_.empty() || !breakpoints_.empty() || !memberBreakpoints_.empty() ||
               static_cast<bool>(onBeforeInstruction);
    }
    bool atActiveBreakpoint(uint16_t iar, std::string& description);
    void applyPatchesAt(uint16_t iar);
    bool memberMatchesTraceFilter();
    void stop(const std::string& why, machine::MachineState::CheckStop check = machine::MachineState::CheckStop::None);
    void stopAddressing();
    bool stopOnServiceFault(const std::string& call, bool serviced);
    bool recoverProtection(bool decoded = true);
    static bool isPrivileged(const Instruction& insn);
    bool refuseUnprivileged(const Instruction& insn);
    bool invalidOpcode(const Instruction& insn, int fetch, const std::string& what);
    std::string protectionStop() const;
    bool finishAbort();

    // Length and decode of an instruction whose bytes are in one piece, with
    // InstructionSet::kMaxLength of them there to read.
    static int encodedLength(const uint8_t* bytes);
    static void decodeBytes(const uint8_t* bytes, Instruction& insn);
    // Decode from whatever supplies the instruction's bytes, by index.  Only
    // the instruction's own bytes are asked for.
    template <typename ByteAt> static Instruction decodeFrom(ByteAt&& byteAt);
    // Fetch and decode at the logical address `iar`, whose first byte is at
    // real address `real`.  False when a later byte is on a page the task
    // may not read; protectionFault_ then names it.
    bool fetchInstruction(uint16_t iar, int real, Instruction& insn);
    uint16_t logical(OperandMode mode, int value, uint8_t& pact) const;
    bool effective(uint16_t address, uint8_t pact, int& real);

    bool executeSvc(const Instruction& insn, int next);
    int count(uint8_t q) const { return q + 1; }
    // A field of `length` bytes as one piece of storage, when it is inside
    // one page and main storage, and no watch or address compare has to see
    // the single bytes.  The answer is its rightmost byte, or nullptr: then
    // the instruction goes byte by byte, which also finds any fault.
    uint8_t* field(bool first, int length);
    // The same for both operands; false unless both are in one piece.
    bool fields(int length1, int length2, uint8_t*& to, const uint8_t*& from);
    bool operandByte(bool first, int displacement, bool forWrite, int& real);
    uint8_t readOperand(bool first, int displacement);
    void writeOperand(bool first, int displacement, uint8_t value);
    void moveCharacters(uint8_t q);
    void moveHex(uint8_t q);
    void compareCharacters(uint8_t q);
    void compareImmediate(uint8_t q);
    void setCompare(int cmp);
    void addLogical(uint8_t q, bool subtract);
    void subtractLogicalImmediate(uint8_t q);
    void testBits(uint8_t mask, bool testOn);
    // A zoned field as an exact decimal magnitude, least significant digit
    // first.  L1 is at most 31 bytes (SA21-9436 3-64), a digit nibble may be
    // A-F, and a sum carries one more digit, so 34 positions hold any value
    // the operation can produce without the overflow a fixed-width integer
    // would have.
    static constexpr int kZonedDigits = 34;
    struct ZonedValue {
        std::array<uint8_t, kZonedDigits> digits{};
        bool negative = false;
        bool zero = true;
    };
    ZonedValue readZoned(bool first, int len);
    bool writeZoned(int len, const ZonedValue& value);
    // sign: -1, 0 or +1.
    void setDecimalResult(int sign, bool overflow);
    static void decimalLengths(uint8_t q, int& l1, int& l2);
    void zeroAndAddZoned(uint8_t q);
    void addZoned(uint8_t q, bool subtract);
    void shiftRightCharacter(uint8_t q);
    void edit(uint8_t q);
    void insertAndTestCharacters(uint8_t q);
    bool transfer(const Instruction& insn);
    static bool threeByteForm(uint8_t q) { return q >= 0xA0 && q <= 0xA3; }
    uint16_t readField();
    void writeField(uint16_t v);
    void setSelected(uint8_t q, uint16_t v);
    uint16_t getSelected(uint8_t q, uint8_t& pact, bool& hasPact) const;
    void loadRegister(uint8_t q);
    void storeRegister(uint8_t q);
    void loadAddress(uint8_t q, int addr);
    void addToRegister(uint8_t q, bool subtract);
    bool loadProgramModeRegister(const Instruction& insn, int next, int fetch);
    bool branchOnCondition(const Instruction& insn, int next, int target);
    bool jumpOnCondition(const Instruction& insn, int next);
    bool conditionTrue(uint8_t q);

    static constexpr uint8_t kPsrBinaryOverflow = 0x20;
    static constexpr uint8_t kPsrTestFalse = 0x10;
    static constexpr uint8_t kPsrDecimalOverflow = 0x08;
    static constexpr uint8_t kPsrHigh = 0x04;
    static constexpr uint8_t kPsrLow = 0x02;
    static constexpr uint8_t kPsrEqual = 0x01;
    static constexpr uint8_t kZonePlus = 0xF0;
    static constexpr uint8_t kZoneMinus = 0xD0;   // the minus zone the processor writes
    static constexpr bool minusZone(uint8_t v) { return (v & 0xF0) == 0xB0 || (v & 0xF0) == kZoneMinus; }

    machine::MachineState& m_;
    MspServiceHost& csp_;
    monitor::Tracer& trace_;
    bool stopped_ = false;
    std::string stopReason_;
    long long instructions_ = 0;
    bool atPreemptionPoint_ = true;
    bool iarWritten_ = false;
    uint16_t nextIar_ = 0;   // the address past the running instruction
    // Multi-byte operands are logical ranges: keep the logical rightmost
    // address and PACT for both operands so every byte is translated
    // independently.
    uint16_t op1Logical_ = 0, op2Logical_ = 0;
    uint8_t op1Pact_ = 0, op2Pact_ = 0;
    // Where those rightmost bytes are in main storage, for an instruction
    // whose operands are fields.
    int op1Real_ = 0, op2Real_ = 0;
    Abort abort_ = Abort::None;
    machine::StorageProtection protectionFault_;
    std::map<uint16_t, std::string> breakpoints_;
    std::set<uint16_t> reportingBreakpoints_;
    void recordHistory(uint16_t iar, const Instruction& insn);
    std::vector<HistoryEntry> history_;
    std::size_t historyNext_ = 0;
    std::size_t historyCount_ = 0;
    std::map<uint16_t, std::vector<MemberBreakpoint>> memberBreakpoints_;
    bool haveResumePastBreak_ = false;
    bool stoppedAtBreakpoint_ = false;
    uint16_t resumePastBreak_ = 0;
    std::string lastBreakpointDescription_;
    std::map<uint16_t, std::vector<IarPatch>> patches_;
    // Hardware surfaces; null when off.  The flags below are kept here so
    // the native path tests one pointer or one bool, never the status bytes.
    std::unique_ptr<MspHardware> hw_;
    int taskAtrBase_ = machine::MachineState::kAtrTaskGroup0;
    bool compareArmed_ = false;
    bool compareHit_ = false;
    bool branchTaken_ = false;
    uint16_t instructionIar_ = 0;
    uint8_t instructionOp_ = 0, instructionQ_ = 0;
};

}  // namespace sim36::processors
