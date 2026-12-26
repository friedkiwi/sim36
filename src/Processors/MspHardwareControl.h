// The main storage processor as a control processor that interprets real CSP
// microcode sees it: the MSP's CSP-visible register space (system addresses
// 000-1FF), its status bytes, its run controls and the latches the level 5
// handler reads.  The native Advanced/36 model never asks for any of this;
// the MSP behaves exactly as before until a control processor calls
// MainStorageProcessor::enableHardwareSurfaces().
//
// Rule ids (R-nn, C-nn, I-nn, M-nn, B-Onn) refer to the SIM/36 hardware CSP
// research notes, which describe the MSP bridge; the IBM sources are
// SY31-9035 (Processor and Channel Maintenance, Stage 3) and SA21-9436-5
// (Functions Reference).  Grades: VERIFIED (a manual page and IBM code
// agree), HIGH (a manual page, or an exact compare in an IBM test), INFERRED
// (required by IBM code, no page states it), ASSUMED (a modelling choice).
#pragma once

#include <cstdint>
#include <functional>

#include "Processors/MspServiceHost.h"

namespace sim36::processors {

// The MSP card generation.  The two sense differently after a reset and
// while stopped (SY31-9035 10-554; IBM MSP diagnostics T2071 and T20E3).
enum class MspCardGeneration {
    PreStage3,   // 5360 before Stage 3, 5362, 5363, 5364
    Stage3,      // 5360 Stage 3
};

// The status bytes.  Register 43 is the live Q register, not a status
// byte, so there is no SB3.  SB1 is write-only: the CSP cannot sense it.
struct MspStatusBytes {
    uint8_t sb0 = 0;   // 41 read: MSP control logic state (sense only)
    uint8_t sb1 = 0;   // 41 write: CSP -> MSP controls (cannot be sensed)
    uint8_t sb2 = 0;   // 42: check and control status (02 is derived from SB4/SB5)
    uint8_t sb4 = 0;   // 44: storage error flags
    uint8_t sb5 = 0;   // 45: MSP error flags
    uint8_t sb6 = 0;   // 46: CSP-set check and stop controls
    uint8_t sb7 = 0;   // 47: MSP controls
    uint8_t sb8 = 0;   // 48: check information (address INFERRED)
};

// What the MSP latched when it stopped itself.  The CSP reads these as
// registers 67 (OP), 66 (Q) and 6F (R, the length count recall register).
struct MspEventLatch {
    MspStopCause cause = MspStopCause::None;
    uint8_t op = 0;
    uint8_t q = 0;
    uint8_t r = 0;
    uint16_t instructionIar = 0;   // where the instruction that stopped began
};

class MspHardwareControl {
public:
    // ---- register addresses (research spec 03 section 3) -----------------
    static constexpr uint16_t kRegCcr = 0x38;   // configuration control: 80 logical compare, 40/20/10 inhibit operand/fetch/CSP
    static constexpr uint16_t kRegAcr0 = 0x39;  // address compare 39-3B, high byte at 3B
    static constexpr uint16_t kRegBmr = 0x3C;   // backup mode register, always 00 (SY31-9035 10-592)
    static constexpr uint16_t kRegCmr = 0x3E;
    static constexpr uint16_t kRegPmr = 0x3F;
    static constexpr uint16_t kRegPsr = 0x40;
    static constexpr uint16_t kRegSb0Sb1 = 0x41;
    static constexpr uint16_t kRegSb2 = 0x42;
    static constexpr uint16_t kRegQ = 0x43;
    static constexpr uint16_t kRegSb4 = 0x44;
    static constexpr uint16_t kRegSb5 = 0x45;
    static constexpr uint16_t kRegSb6 = 0x46;
    static constexpr uint16_t kRegSb7 = 0x47;
    static constexpr uint16_t kRegSb8 = 0x48;
    static constexpr uint16_t kRegOp1 = 0x61, kRegOp2 = 0x63, kRegIar = 0x65;   // pairs, high byte at the odd address
    static constexpr uint16_t kRegQLsr = 0x66, kRegOpLsr = 0x67;
    static constexpr uint16_t kRegXr1 = 0x69, kRegXr2 = 0x6B, kRegArr = 0x6D, kRegLcrr = 0x6F;
    static constexpr uint16_t kRegWr4 = 0x71;   // WR4-WR7 at 71:70 .. 77:76
    static constexpr uint16_t kRegPsatr = 0x79, kRegPsreg = 0x7B, kRegDir = 0x7D, kRegPrpct = 0x7F;
    static constexpr uint16_t kRegPact = 0xA0;  // A0-A7: PDIR PXR1 PXR2 PIAR PREG PATR (reserved) PCSP

    // ---- status byte bits --------------------------------------------------
    static constexpr uint8_t kSb0FastTask = 0x80;        // fast task operation in progress (SY31-9035 10-554) VERIFIED
    static constexpr uint8_t kSb1ResetInvalid = 0x20;    // reset the not-valid-instruction latch HIGH
    static constexpr uint8_t kSb1ResetLevel5 = 0x10;     // reset the MSP level 5 request HIGH
    static constexpr uint8_t kSb1FastSave = 0x08;        // enable fast task save HIGH
    static constexpr uint8_t kSb1SoftStop = 0x04;        // enable soft stop HIGH
    static constexpr uint8_t kSb1FastLoad = 0x02;        // enable fast task load HIGH
    static constexpr uint8_t kSb1TaskGroup1 = 0x40;      // MSP translates through ATRs 80-9F INFERRED
    static constexpr uint8_t kSb1ForceCheck = 0x01;      // force an MSP check (section 18.4) INFERRED/ASSUMED
    static constexpr uint8_t kSb2ForcedCheck = 0x40;     // shown after a forced MSP check (section 18.4) INFERRED
    static constexpr uint8_t kSb2SoftStop = 0x40;        // and after a soft stop (section 18.4) INFERRED
    static constexpr uint8_t kSb2Invalid = 0x80;         // instruction not performed (SVC included) VERIFIED
    static constexpr uint8_t kSb2AddressCompare = 0x20;  // MS address compare stop VERIFIED
    static constexpr uint8_t kSb2FirstCycle = 0x08;      // VERIFIED (name)
    static constexpr uint8_t kSb2MspCheck = 0x02;        // SB4 or SB5 not zero VERIFIED
    static constexpr uint8_t kSb4TaskParity = 0x40;
    static constexpr uint8_t kSb4FirstPage = 0x20;       // first 2K page accessed VERIFIED (name); set by the SB1 01 forced check (section 18.4) INFERRED      // task-0 parity VERIFIED (name)
    static constexpr uint8_t kSb4SingleBit = 0x08;      // single-bit error VERIFIED; also a bad-parity store (section 18.4) INFERRED
    static constexpr uint8_t kSb4MultipleBit = 0x04;    // multiple-bit error VERIFIED; also set with 08 on a corrected read (section 18.4) INFERRED
    static constexpr uint8_t kSb4CspWriteParity = 0x80;  // a CSP register write through a bad-parity address (section 18.4) INFERRED
    static constexpr uint8_t kSb4NotValidAddress = 0x10; // VERIFIED
    static constexpr uint8_t kSb4BeyondStorage = 0x02;   // a CSP access beyond installed storage (section 18.4) INFERRED
    static constexpr uint8_t kSb4StorageException = 0x01;
    static constexpr uint8_t kSb5StorageException = 0x01;
    static constexpr uint8_t kSb5RegisterParity = 0x82;    // an index register byte with bad parity (section 18.4) INFERRED value
    static constexpr uint8_t kSb5RegisterDataParity = 0x42;  // a stored register byte with bad parity (section 18.4) INFERRED value  // MSP storage exception check VERIFIED
    static constexpr uint8_t kSb6CompareEnable = 0x80;   // enable MS address compare stop HIGH
    static constexpr uint8_t kSb6CompareReset = 0x40;    // reset address compare stop HIGH
    static constexpr uint8_t kSb6CheckReset = 0x20;      // check reset HIGH
    static constexpr uint8_t kSb6ForceParity = 0x01;     // forces SB4 40 and an MSP check (section 18.4) INFERRED
    static constexpr uint8_t kSb6EccMode = 0x10;         // ECC mode: stores write the check bits from the byte parities (section 18.4) INFERRED
    static constexpr uint8_t kSb6StorageChecks = 0x0C;   // storage error reporting (section 18.4) INFERRED
    static constexpr uint8_t kSb7ExtendedRegisters = 0x04;  // ATRs 100-17F addressable HIGH
    static constexpr uint8_t kCcrLogical = 0x80, kCcrInhibitOperand = 0x40, kCcrInhibitFetch = 0x20,
                             kCcrInhibitCsp = 0x10;
    static constexpr uint8_t kRunControlStopLatch = 0x80, kRunControlStep = 0x08;

    virtual ~MspHardwareControl() = default;

    virtual MspCardGeneration generation() const = 0;

    // ---- run control -------------------------------------------------------
    // MPLF E,8: the MSP stops; PSR 01; SB4, SB5 cleared; SB0, SB2 and SB6
    // take the generation's reset values.  Registers 60-7F, the PMR, the
    // PACT bytes and the ATRs keep their values (C-01).
    virtual void resetMsp() = 0;
    // The CSP's MPLF E,8 also requests level 5, as any MSP stop does; the
    // request stays until SB1 10 or a start (section 18.4, INFERRED).
    // Power-on resets do not.
    virtual void raiseResetLevelFive() = 0;
    // MPLF E,B: start at the IAR under PIAR; with SB1 02 the registers, then
    // the ATRs, are first loaded from main storage (C-02, C-02a, C-02b).  A
    // start drops an old level 5 request.  No effect while the stop latch is
    // on.
    virtual void startMsp() = 0;
    // MPLF F,5 / F,1: the stop latch (run control 80).
    virtual void setStopLatch(bool on) = 0;
    // MPLF E,1 (run control 08, the I/O service request): while on, the MSP
    // stops after every instruction (INFERRED).
    virtual void setStepMode(bool on) = 0;
    virtual uint8_t runControl() const = 0;
    virtual bool mspRunning() const = 0;

    // ---- the register space 000-1FF ----------------------------------------
    // 100-1FF fold onto 00-FF while SB7 04 is off (R-12); with it on,
    // 100-17F are I/O ATR groups 2-5.  Undocumented addresses store and
    // return what was written (R-10).
    virtual uint8_t readRegister(uint16_t address) = 0;
    virtual void writeRegister(uint16_t address, uint8_t value) = 0;
    // A 2-byte access: one whole ATR at an ATR address (R-04), else the pair
    // (address, address-1) with the high byte at `address` (R-03).
    virtual uint16_t readRegisterPair(uint16_t address) = 0;
    virtual void writeRegisterPair(uint16_t address, uint16_t value) = 0;

    virtual const MspStatusBytes& statusBytes() const = 0;
    virtual const MspEventLatch& latch() const = 0;

    // ---- the level 5 request -------------------------------------------------
    // Raised when the MSP stops itself.  It reaches the CSP after the
    // instructions executed since the start times the per-instruction time
    // given here; the research uses 4 us, an ASSUMED value.  The default, 0,
    // is no delay.  The CSP's interrupt sampling decides when to honour it.
    virtual bool levelFiveRequest() const = 0;
    // Register bytes 60-7F with bad parity (a CSP write from a register byte
    // with bad parity; any later write clears it).  An instruction that
    // indexes through XR1 or XR2 with a bad byte is an MSP check (section
    // 18.4, INFERRED).
    virtual void markBadParity(uint16_t address) = 0;
    virtual bool indexRegisterBadParity(int xr) const = 0;
    // Either byte of the register pair holding `address` (60-7F).
    virtual bool registerBadParity(uint16_t address) const = 0;
    // A CSP register-space access whose address byte had bad parity: SB5 01
    // on a read, SB4 80 on a write, 83 when the bad byte was the address's
    // low byte (section 18.4, INFERRED).
    virtual void cspAddressParityCheck(bool write, bool lowByte) = 0;
    // Main storage took a byte with bad parity at a real address: SB4 08,
    // and registers 35/34 hold the failing 2K frame (section 18.4, INFERRED).
    virtual void storageDataParityCheck(int real) = 0;
    // A read found an ECC error in the halfword at a real address: SB4 0C
    // when it was corrected, 04 when it could not be; 35/34 hold the frame.
    virtual void storageEccCheck(int real, bool corrected) = 0;
    virtual double levelFiveDelayMicros() const = 0;
    virtual void setLevelFiveMicrosPerInstruction(double micros) = 0;
    virtual void setLevelFiveListener(std::function<void(MspStopCause cause, double delayMicros)> listener) = 0;
    virtual void resetLevelFiveRequest() = 0;

    // ---- CSP main storage accesses -------------------------------------------
    // A CSP main storage access takes part in the MS address compare unless
    // the CCR inhibits it; a hit sets SB2 20 and raises the level 5 request
    // (INFERRED).  True on a hit.
    virtual bool cspStorageAccess(uint16_t logical, int real) = 0;

    // ---- fast task operations ----------------------------------------------
    // The save area ends at real PREG:PSREG (rb + 27).  Save: the registers
    // of C-02a and OP/Q/R at rb + 14..16.  Load: the registers, the
    // privilege bit from rb + 13, then 32 ATRs backward from PATR:PSATR into
    // the group register 7C names (C-02b).  The MSP runs these itself on a
    // stop with SB1 08 and on a start with SB1 02; they are public for tests
    // and for a CSP that sequences them explicitly.
    virtual void fastTaskSave() = 0;
    virtual void fastTaskLoad() = 0;

    // ---- checks to the CSP -----------------------------------------------------
    // Whether a register write since the last call raised an MSP check the
    // CSP takes as a machine check (PEB 01).  Reading clears it.
    virtual bool takeCheckRequest() = 0;
};

}  // namespace sim36::processors
