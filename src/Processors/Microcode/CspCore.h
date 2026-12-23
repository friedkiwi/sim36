// The CSP's fetch, decode and execute loop, the levels and the interrupt
// sampling between instructions.  Everything outside the processor goes
// through the ports (CspPorts.h).
//
// Rule ids: I-nn the instruction set, P-nn the processor state, as in the
// research notes; MspHardwareControl.h explains the grades.
#pragma once

#include <cstdint>
#include <string>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspCore {
public:
    // PEB bits the core itself raises (P-34).
    static constexpr uint8_t kPebStorageCheck = 0x80;     // a bad-parity control storage word read
    static constexpr uint8_t kPebDataFlowParity = 0x10;   // a bad-parity LSR byte read (P-37)
    static constexpr uint8_t kPebProcessorCheck = 0x08;   // control storage beyond the installed size (I-30)
    // A CSP main storage access through a protected or invalid ATR is a
    // machine check (I-06); which PEB bit it sets is PARKED (B-O4), so none.
    static constexpr uint8_t kPebStorageException = 0x00;

    CspCore(CspState& state, ControlStore& cs, const CspFamily& family, CspMspPort& msp, CspIoPort& io,
            CspProcessorPort& processor);

    // The CSP's power-on reset: levels, latches and enables to their reset
    // values, the main level's MAR at 0000.  Control storage and the LSRs
    // are left as they are.
    void reset();

    // Take a pending interrupt if one is due, then run one instruction.
    // False when the CSP is stopped (CspState::stop says why) and nothing ran.
    // An op-3 prefix and the instruction it modifies run as one step (no
    // interrupt, one clock tick between them) but count and trace as two.
    bool step();
    // Run up to `limit` instructions; returns how many ran.
    uint64_t run(uint64_t limit);

    // Raise a machine check from outside an instruction (a device, the
    // bridge).  Taken after the current instruction, as the hardware does.
    void machineCheck(uint8_t pebBits);

    CspRegisterFile& registers() { return regs_; }
    void setTraceSink(CspTraceSink* sink) { trace_ = sink; }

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
    void sampleInterrupts();
    void takeMachineCheck(uint16_t address);
    void endLevels();
    void afterInstruction(CspLevel levelBefore, uint16_t address);
    void stopAt(CspStop why, uint16_t address, const std::string& detail);

    // ---- execution ---------------------------------------------------------
    // False: the instruction (or the one a prefix modifies) is undefined;
    // `undefinedAt` is its address.  `record` is the running instruction's
    // trace record; a prefix emits its own and hands over the next.
    bool execute(const CspInstruction& in, uint16_t address, uint16_t& undefinedAt, CspTraceRecord& record);
    bool executePrefix(const CspInstruction& in, uint16_t address, uint16_t& undefinedAt, CspTraceRecord& record);
    // Fill in the record's reference code and hand it to the trace sink.
    void emit(CspTraceRecord& record);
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
    CspMspPort& msp_;
    CspIoPort& io_;
    CspProcessorPort& processor_;
    CspRegisterFile regs_;
    CspTraceSink* trace_ = nullptr;
    PrefixState prefix_;
};

}  // namespace sim36::processors::microcode
