// The state of the microcode control storage processor (CSP), apart from
// control storage itself (ControlStore) and the MSP (MspBridge): the local
// storage registers, the levels and their condition latches, the interrupt
// request latches and enables, the error and control bytes, the timer, the
// I/O clocks and the stop report.
//
// It is plain data so that the core, processor control, the channel and the
// checkpoint can share one copy.  Each group says which part of
// Processors/Microcode changes it; the others only read it.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <string>

namespace sim36::processors::microcode {

// The operation levels, in the order of their priority: the machine-check
// level, interrupt levels 1 to 5, the main level.  Level 5, the MSP's
// supervisor calls, waits for the devices' and the timer's levels.
enum class CspLevel : uint8_t { Main = 0, L1 = 1, L2 = 2, L3 = 3, L4 = 4, L5 = 5, MachineCheck = 6 };
constexpr int kCspLevels = 7;

// The six condition latches (the PCR).  High and Low are decoded from them,
// not stored.
struct CspConditions {
    bool flag = false;
    bool positive = false;
    bool negative = false;
    bool zero = false;
    bool carry = false;
    bool equal = false;
};

// Why the CSP stopped.  A stopped CSP runs no instruction until it is reset
// or, for Wait, restarted by the service processor.
enum class CspStop : uint8_t {
    None,
    ProcessorCheckHalt,    // BEA3 (processor load E,3): IBM code's usual error report
    UndefinedOperation,    // an encoding the instruction set leaves undefined
    NestedMachineCheck,    // a machine check on the machine-check level
    Wait,                  // processor load F,E, until the service processor restarts it
    PowerOff,              // processor load F,F
    Breakpoint,            // an operator's breakpoint: control storage (before the instruction) or the MSP's
    ProgramCheckLight,     // processor load E,0: the service processor leaves the CSP stopped
    ServiceRequest,        // processor load F,C, a hardware IPL command the service processor does not perform
};

struct CspState {
    // ---- registers (the core) --------------------------------------------
    // The local storage registers of the P3 families, LSR 00-3F.
    // CspRegisterFile maps a level's WR0-WR7, MAR and MAB onto them.  LSR 0B
    // carries the system reference code.
    std::array<uint16_t, 64> lsr{};
    CspLevel level = CspLevel::Main;
    // The level the machine-check level interrupted (for ILBB and F,2).
    CspLevel interruptedLevel = CspLevel::Main;
    // Each level keeps its own condition latches; a level entered for the
    // first time starts with the latches as they are.
    std::array<CspConditions, kCspLevels> conditions{};
    std::array<bool, kCspLevels> levelEntered{};
    // An op-3 prefix is pending for the next instruction: no interrupt is
    // taken between the two.
    bool prefixPending = false;
    // The level each interrupt level interrupted (index 1-5), so a level
    // that ends returns to it (P-10).  Levels on the chain only increase,
    // so one slot per level is the whole stack.
    std::array<CspLevel, kCspLevels> returnLevel{};
    // A machine check CspCore::machineCheck() raised with checks enabled:
    // the core enters the machine-check level after the instruction (P-33).
    bool machineCheckPending = false;
    // LSR bytes holding bad parity (a byte sensed in forced even parity
    // mode, P-37): bit 1 the high byte, bit 0 the low byte.  A later
    // operand read of a marked byte is a data flow parity check (PEB 10);
    // a write clears the mark.
    std::array<uint8_t, 64> lsrBadParity{};
    // Op 4 functions 3 / 7 (X = 0, C = 0): the 2-byte storage control
    // registers, by address (I-31; reset value 0000, INFERRED).
    std::map<uint16_t, uint16_t> storageControlRegisters;

    // ---- interrupt requests and enables (processor control, the channel,
    // the bridge set them; the core samples them between instructions) ----
    // One request latch per level 1-5 (index 1-5; index 0 unused).  Only the
    // level's own reset clears it.
    std::bitset<6> request;
    bool interruptsEnabled = false;
    // E,5 takes effect one instruction late for a request already pending.
    bool enablePending = false;
    bool checksEnabled = false;
    // Level 5: the CSP IL5 latch raises the request only while the IL5
    // interrupt is enabled; the external (MSP) IL5 request likewise.
    bool cspIl5Latch = false;
    bool il5InterruptEnabled = false;
    bool externalIl5Enabled = false;

    // ---- error and control bytes (processor control) ----------------------
    uint8_t processorErrorByte = 0;    // PEB, processor sense A
    uint8_t storageErrorByte = 0;      // processor sense 0
    uint8_t storageControlByte = 0;    // processor load / sense 2 / 1
    uint8_t runControl = 0;            // processor sense 4
    bool bankAddress = false;          // BAR: the 17th bit of a CS byte address
    // F,B: the next op 3 is a JIO, not a base + displacement prefix.
    bool baseDisplacementDisabled = false;
    // F,9 / F,2, the machine-check latch.  Processor control sets the
    // request; the core acts on it when the instruction completes and clears
    // it.  Set: enter the machine-check level, even with checks disabled
    // (P-35).  Reset: return to the interrupted level (P-33).
    bool machineCheckSetRequest = false;
    bool machineCheckResetRequest = false;

    // ---- the channel (WR0 low = 00) -----------------------------------------
    uint8_t channelRegister = 0;
    uint8_t channelErrorByte = 0;      // CEB: 40 invalid device address, 04 bad parity out
    bool evenParity = false;

    // ---- the 8-ms timer and the I/O clocks (processor control) -------------
    bool timerEnabled = false;
    uint8_t timerLevelCode = 0;        // 0 L2, 1 L3, 2 L1, 3 L4
    uint16_t ioClocks = 0;             // one tick per 16 us
    // The timer's interrupt: raised once per period while enabled, held until
    // its reset (IOL 3 / D,C), a request at the level the code names (P-30).
    // Kept apart from request[] so a device's reset at the same level does
    // not drop it, nor the timer's reset a device's request.
    bool timerLatch = false;
    // Guest time as processor control has counted it (advance()), in tenths
    // of a nanosecond; the timer's next interrupt and the I/O clocks' last
    // reset on the same scale.
    uint64_t clockTime = 0;
    uint64_t timerDueAt = 0;
    uint64_t ioClockBase = 0;

    // The level 1-4 the timer's level code names (P-29).
    int timerLevel() const
    {
        constexpr int kLevels[4] = {2, 3, 1, 4};
        return kLevels[timerLevelCode & 3];
    }
    // The levels whose request is up, bit k for level k (1-5): its latch, or
    // the timer's interrupt at its level (P-19, P-26).  The core samples this.
    unsigned levelRequests() const
    {
        const auto latches = static_cast<unsigned>(request.to_ulong());
        return timerLatch ? latches | (1U << timerLevel()) : latches;
    }
    bool levelRequest(int k) const { return k >= 1 && k <= 5 && ((levelRequests() >> k) & 1U) != 0; }

    // ---- time (the run loop) -----------------------------------------------
    // Guest time in CSP instruction units: every CSP instruction is one unit.
    // Guest time derives from it at kCspTenthNanosPerInstruction.
    uint64_t instructions = 0;

    // ---- stop report (the core) ----------------------------------------------
    CspStop stop = CspStop::None;
    uint16_t stopAddress = 0;          // the stopping instruction's own address
    std::string stopDetail;
};

// One CSP instruction, in tenths of a guest nanosecond: 0.7499 us.  The
// timer, the I/O clocks and device latencies derive from instruction counts
// at this rate.  The I/O clocks' self-test bounds the ratio of instruction
// time to I/O clock tick to [4109/87680, 4110/87680) (P-32): at 0.75 us its
// loop reads one tick too many.
constexpr uint64_t kCspTenthNanosPerInstruction = 7499;

// How many steps of one instruction's time end before `due`.
constexpr uint64_t cspStepsBefore(uint64_t due, uint64_t now)
{
    return due <= now ? 0 : (due - now - 1) / kCspTenthNanosPerInstruction;
}

// The extra guest time of a CSP main storage load or store (LM, STM, LMH,
// STMH): one more CSP cycle (section 18.4).
constexpr uint64_t kCspMainStorageExtraTenthNanos = kCspTenthNanosPerInstruction;

}  // namespace sim36::processors::microcode
