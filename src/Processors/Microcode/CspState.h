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
#include <cstdint>
#include <string>

namespace sim36::processors::microcode {

// The operation levels.  A higher interrupt level preempts a lower one and
// the main level; the machine-check level preempts everything.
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
    Breakpoint,            // an operator's control storage breakpoint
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

    // ---- interrupt requests and enables (processor control, the channel,
    // the bridge set them; the core samples them between instructions) ----
    // One request latch per level 1-5 (index 1-5; index 0 unused).  Only the
    // level's own reset clears it.
    std::array<bool, 6> request{};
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

    // ---- the channel (WR0 low = 00) -----------------------------------------
    uint8_t channelRegister = 0;
    uint8_t channelErrorByte = 0;      // CEB: 40 invalid device address, 04 bad parity out
    bool evenParity = false;

    // ---- the 8-ms timer and the I/O clocks (processor control) -------------
    bool timerEnabled = false;
    uint8_t timerLevelCode = 0;        // 0 L2, 1 L3, 2 L1, 3 L4
    uint16_t ioClocks = 0;             // one tick per 16 us

    // ---- time (the run loop) -----------------------------------------------
    // Guest time in CSP instruction units: every CSP instruction is one unit.
    // Nanoseconds derive from it at kCspNanosPerInstruction.
    uint64_t instructions = 0;

    // ---- stop report (the core) ----------------------------------------------
    CspStop stop = CspStop::None;
    uint16_t stopAddress = 0;          // the stopping instruction's own address
    std::string stopDetail;
};

// One CSP instruction, in guest nanoseconds (0.7499 us, rounded).  The
// timer, the I/O clocks and device latencies derive from instruction counts
// at this rate.
constexpr uint64_t kCspNanosPerInstruction = 750;

}  // namespace sim36::processors::microcode
