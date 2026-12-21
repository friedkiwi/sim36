// The SVC dispatch classes, the implemented set and the inline parameter
// counts.  The R-byte ranges are structural: 0x00-0x36 dispatch through one
// table, 0x40-0x4C through another, 0x50-0x53 on a third path, and the gaps
// are rejected outright - except 0x3F, which a pre-A/36 release issues.
#pragma once

#include <cstdint>

#include "Processors/ControlStorage/IControlStorageProcessor.h"

namespace sim36::processors::controlstorage {

class SvcTable {
public:
    // Refused before the switch: ten are undocumented on the System/36 and
    // two the manual documents but address hardware this model does not
    // carry (47, the magnetic character reader; 49, LAN/X.21).  An emulator
    // modelling decision, not "error 6 from the machine".
    static bool isRejected(uint8_t r);
    // SVC 3F.  The Advanced/36 has no call here: its SVC handler compares
    // R > 0x36 and sends 37-3F to the I/O error stop with code 6, which
    // abends the issuing task through the invalid-state machine check and
    // abnormal end.  SSP R2 (5727-SS1 R02)
    // issues it exactly once, `F4 40 3F` with no inline bytes at SPWRT+09C5,
    // and the spool writer runs straight on to an SVC 04 without testing a
    // condition, register or storage byte.  SSP R1 and R3 through R5.1 carry
    // the identical spool-writer code with those three bytes deleted, and
    // neither 5.1 nor 7.5 issues 3F anywhere.  So 3F is accepted and returns
    // to the next instruction, which is what the pre-A/36 machine R2 ran on
    // had to do for the spool writer to finish a print file.
    static constexpr uint8_t kSpoolWriterSvc = 0x3F;
    static bool isImplemented(uint8_t r);
    // The eight immediate calls; everything else in 0x00-0x36 is overlapped;
    // delayed is exactly the contiguous range 40-52.
    static DispatchClass classify(uint8_t r);
    // SVC 51 is delayed, but reads are regarded as immediate when the disk
    // cache is active and the data is found in it.
    static DispatchClass classifyRequest(uint8_t r, bool diskCacheHit);
    // Inline parameter counts.  SVC is 3 to 6 bytes; without this the
    // instruction stream desynchronises.
    static int inlineParameters(uint8_t r);
    static int instructionLength(uint8_t r) { return 3 + inlineParameters(r); }

    // ---- the System/36 system unit (5360, 5362, 5363, 5364; SSP R1-5.1) ----
    // The functions above describe the Advanced/36 and stay as they are.
    // These describe the CSP microcode's own SVC table, which is the same
    // in every release and model from R1 to 5.1 except where an SVC was
    // added: two words per R byte, a flag word and a handler.  The machine
    // dispatches by those flags, not by R-byte ranges.  The control
    // processor uses them when guest 08BD says it is a System/36 unit.

    // R bytes whose slot is the error-06 stub.  Everything isImplemented
    // refuses, and also 53: on the Advanced/36 it reaches the dispatcher,
    // on the microcode it is invalid in every release.
    static bool isImplementedOnSystemUnit(uint8_t r);
    // Flag 8000: issued by a task that is not privileged (request block
    // +19 bit 01 set, the saved PMR bit), the call fails with error 06
    // before any handler runs.  0D is privileged from R3 on; R1's table
    // leaves it open, which the control processor cannot tell apart, so
    // it follows R3-5.1.
    static bool isPrivilegedOnSystemUnit(uint8_t r);
    // Flag 2000 is immediate; the device and queued calls (40-52) are
    // delayed; the rest are overlapped.  Unlike the Advanced/36, 09 is
    // overlapped and 0F and 3F are immediate.
    static DispatchClass classifyOnSystemUnit(uint8_t r);
    // The action control element event type (ace+22) a device SVC's
    // element starts with: the flag word's low byte, as the high byte of
    // the type.  Zero for a device call whose table byte is zero.
    static uint16_t deviceEventTypeOnSystemUnit(uint8_t r);
    // The type a device SVC's element is given, on either machine.  The
    // Advanced/36 (its SVC handler) sets 42 -> 2000, 43 -> 1000
    // and 44 -> 0800, or WR6 for 44 alone when Q bit 5 (04) is on; its
    // other device calls keep zero.  A System/36 unit takes WR6 for every
    // device call when Q bit 5 is on, otherwise the table's type.
    static uint16_t deviceEventType(bool systemUnit, uint8_t r, uint8_t q, uint16_t wr6);
    // SVC 50's transient executor raises error 37 for a request from a
    // task that is not privileged, except for transient 0A.
    static constexpr uint8_t kUnprivilegedTransient = 0x0A;
    static constexpr int kErrorPrivileged = 0x06;
    static constexpr int kErrorTransientPrivileged = 0x37;
};

}  // namespace sim36::processors::controlstorage
