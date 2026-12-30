#include "Processors/MspHardware.h"

#include "Machine/MachineState.h"
#include "Processors/MainStorageProcessor.h"

namespace sim36::processors {

using machine::MachineState;
using machine::MspRegisters;

namespace {

// Reset values per card generation, from IBM's MSP diagnostics' exact
// compares after MPLF E,8 (HIGH): before Stage 3 SB0 2B and SB2 08 (T2071);
// Stage 3 SB0 60, SB2 & A2 = 00 and SB6 14 (T20E3).  The research's notes
// on SB0 (SY31-9035 10-554) give the Stage 3 bit names.
constexpr uint8_t sb0Reset(MspCardGeneration g) { return g == MspCardGeneration::Stage3 ? 0x60 : 0x2B; }
constexpr uint8_t sb2Reset(MspCardGeneration g) { return g == MspCardGeneration::Stage3 ? 0x00 : 0x08; }
constexpr uint8_t sb6Reset(MspCardGeneration g) { return g == MspCardGeneration::Stage3 ? 0x14 : 0x00; }
// Alternate mode, where a stopped MSP waits for the CSP (10-870).  Before
// Stage 3 the nucleus waits for SB0 & 3E all ones after a fast save: 3E is
// INFERRED from that wait.  Stage 3: the sequencers idle, as after a
// reset, INFERRED.
constexpr uint8_t sb0Alternate(MspCardGeneration g) { return g == MspCardGeneration::Stage3 ? 0x60 : 0x3E; }
// Running: never sensed by any IBM program we know of.  ASSUMED.
constexpr uint8_t sb0Running(MspCardGeneration g) { return g == MspCardGeneration::Stage3 ? 0x61 : 0x01; }

// The fast task save area (C-02a, INFERRED from two sources; the request
// block layout SSP uses agrees field for field).  Offsets from the start of
// the request block; a 2-byte field is addressed by its rightmost byte.
struct SaveField {
    int offset;
    uint16_t reg;
    int bytes;
};
constexpr SaveField kSaveArea[] = {
    {0x07, 0xA0, 1}, {0x09, 0xA1, 1}, {0x0B, 0xA2, 1}, {0x0D, 0xA3, 1},
    {0x0F, MspHardwareControl::kRegPsatr, 2}, {0x17, MspHardwareControl::kRegPsr, 1},
    {0x19, MspHardwareControl::kRegIar, 2}, {0x1B, MspHardwareControl::kRegXr1, 2},
    {0x1D, MspHardwareControl::kRegXr2, 2}, {0x1F, MspHardwareControl::kRegArr, 2},
    {0x21, 0x71, 2}, {0x23, 0x73, 2}, {0x25, 0x75, 2}, {0x27, 0x77, 2},
};
// Saved, not loaded: why the MSP stopped (INFERRED: the nucleus's main-level
// SVC completion reads Q and R there and no microcode writes them).
constexpr SaveField kSaveOnly[] = {
    {0x14, MspHardwareControl::kRegOpLsr, 1}, {0x15, MspHardwareControl::kRegQLsr, 1},
    {0x16, MspHardwareControl::kRegLcrr, 1},
};
constexpr int kSaveAreaEnd = 0x27;      // PREG:PSREG addresses rb + 27
constexpr int kPrivilegeOffset = 0x13;  // bit 01 -> PMR 01 on a load
constexpr int kFastLoadAtrs = 32;

}  // namespace

MspHardware::MspHardware(MainStorageProcessor& msp, MachineState& m, MspCardGeneration generation)
    : msp_(msp), m_(m), generation_(generation)
{
    status_.sb0 = sb0Reset(generation_);
    status_.sb2 = sb2Reset(generation_);
    status_.sb6 = sb6Reset(generation_);
    refreshMsp();
}

// ---- run control -------------------------------------------------------

void MspHardware::resetMsp()
{
    if (!msp_.stopped()) msp_.stop("MSP reset");
    m_.msp.loadPsr(0x01);                  // R-09a VERIFIED
    status_.sb4 = status_.sb5 = 0;         // 10-558/560 VERIFIED
    status_.sb0 = sb0Reset(generation_);
    status_.sb2 = sb2Reset(generation_);   // also drops the not-valid-instruction latch
    status_.sb6 = sb6Reset(generation_);
    if (generation_ == MspCardGeneration::Stage3) {
        // T20E3 expects the OP and Q copies to read FF after a reset (HIGH).
        latch_.op = latch_.q = 0xFF;
    }
    levelFive_ = false;
    forcedCheck_ = false;
    refreshMsp();
}

void MspHardware::startMsp()
{
    if (stopLatch_) return;
    // A start drops an old, unreset level 5 request (INFERRED from IBM's
    // address compare test).
    levelFive_ = false;
    if ((status_.sb1 & kSb1FastLoad) != 0) fastTaskLoad();
    status_.sb0 = sb0Running(generation_);
    instructionsAtStart_ = msp_.instructionsExecuted();
    msp_.start();
}

void MspHardware::setStopLatch(bool on)
{
    stopLatch_ = on;
    // The MSP finishes the instruction it is on: the run loop calls step()
    // whole instructions at a time, so stopping here is at a boundary.
    if (on && !msp_.stopped()) {
        msp_.stop("MSP stop latch");
        status_.sb0 = sb0Alternate(generation_);
    }
}

uint8_t MspHardware::runControl() const
{
    return static_cast<uint8_t>((stopLatch_ ? kRunControlStopLatch : 0) | (stepMode_ ? kRunControlStep : 0));
}

bool MspHardware::mspRunning() const { return !msp_.stopped(); }

const MspStatusBytes& MspHardware::statusBytes() const
{
    sensed_ = status_;
    if ((status_.sb4 | status_.sb5) != 0 || forcedCheck_) sensed_.sb2 |= kSb2MspCheck;
    return sensed_;
}

void MspHardware::refreshMsp()
{
    msp_.taskAtrBase_ = (status_.sb1 & kSb1TaskGroup1) != 0 ? MachineState::kAtrTaskGroup1 : MachineState::kAtrTaskGroup0;
    // The compare is armed by SB6 80, unless the CCR inhibits every kind of
    // access (INFERRED from IBM's address compare test).
    msp_.compareArmed_ = (status_.sb6 & kSb6CompareEnable) != 0 &&
                         (ccr_ & (kCcrInhibitOperand | kCcrInhibitFetch | kCcrInhibitCsp)) !=
                             (kCcrInhibitOperand | kCcrInhibitFetch | kCcrInhibitCsp);
}

// ---- the MS address compare ------------------------------------------------

uint32_t MspHardware::compareAddress() const
{
    return (static_cast<uint32_t>(acr_[2]) << 16) | (static_cast<uint32_t>(acr_[1]) << 8) | acr_[0];
}

// CCR 80: compare the 16-bit logical address, else the real address against
// ACR 3B:3A:39.  CCR 40/20/10 inhibit the compare for operand accesses,
// instruction fetches and CSP accesses.  INFERRED from IBM's address compare
// test (one stop per CCR value); counting operand reads as well as stores
// is ASSUMED.
bool MspHardware::compareHit(uint16_t logical, int real, uint8_t inhibitBit) const
{
    if ((ccr_ & inhibitBit) != 0) return false;
    const uint32_t acr = compareAddress();
    if ((ccr_ & kCcrLogical) != 0) return logical == static_cast<uint16_t>(acr);
    return static_cast<uint32_t>(real) == acr;
}

bool MspHardware::cspStorageAccess(uint16_t logical, int real)
{
    if (!msp_.compareArmed_ || !compareHit(logical, real, kCcrInhibitCsp)) return false;
    status_.sb2 |= kSb2AddressCompare;
    raiseLevelFive(MspStopCause::AddressCompare, 0);
    return true;
}

// ---- the stop ----------------------------------------------------------------

void MspHardware::raiseLevelFive(MspStopCause cause, double delay)
{
    levelFive_ = true;
    levelFiveDelay_ = delay;
    if (levelFiveListener_) levelFiveListener_(cause, delay);
}

void MspHardware::recordStop(MspStopCause cause, uint8_t op, uint8_t q, uint8_t r, uint16_t instructionIar,
                             bool latchOpcode, long long executedSinceStart)
{
    latch_.cause = cause;
    latch_.instructionIar = instructionIar;
    if (latchOpcode) {
        latch_.op = op;
        latch_.q = q;
        q_ = q;
    }
    bool check = false;
    switch (cause) {
        case MspStopCause::SupervisorCall:
        case MspStopCause::ExtendedControlStore:
            latch_.r = r;   // the length count recall register holds the R byte (HIGH)
            status_.sb2 |= kSb2Invalid;
            break;
        case MspStopCause::InvalidInstruction: status_.sb2 |= kSb2Invalid; break;
        case MspStopCause::StorageException:
            // SB5 01 is the MSP's storage exception check (VERIFIED); SB4 01
            // as well, as IBM's storage exception test expects (INFERRED).
            status_.sb4 |= kSb4StorageException;
            status_.sb5 |= kSb5StorageException;
            check = true;
            break;
        case MspStopCause::AddressCompare: status_.sb2 |= kSb2AddressCompare; break;
        case MspStopCause::RegisterParity:
            status_.sb5 |= kSb5RegisterParity;
            check = true;
            break;
        case MspStopCause::RegisterDataParity:
            status_.sb5 |= kSb5RegisterDataParity;
            check = true;
            break;
        case MspStopCause::SoftStop:
            // IBM's fast load test (T2054) expects SB2 40 after a soft stop
            // (section 18.4, INFERRED); the nucleus's level 5 handler tests
            // 80, 22 and 02 only, so it still takes it as a soft stop.
            status_.sb2 |= kSb2SoftStop;
            break;
        case MspStopCause::StepStop:
        case MspStopCause::Reset:
        case MspStopCause::None: break;   // no SB2 bit: the handler takes it as a soft stop (I-03)
    }
    // SY31-9035 10-865: on a stop other than a check, with SB1 08, a fast
    // task save (SB0 80 while it runs), then alternate mode.  Treating the
    // storage exception as a check is INFERRED (SB5 calls it one).
    if (!check && (status_.sb1 & kSb1FastSave) != 0) {
        status_.sb0 |= kSb0FastTask;
        fastTaskSave();
    }
    status_.sb0 = sb0Alternate(generation_);
    raiseLevelFive(cause, static_cast<double>(executedSinceStart) * microsPerInstruction_);
}

// ---- fast task save and load -------------------------------------------------

int MspHardware::saveAreaEnd() const
{
    // PREG (A4) and PATR (A5) have no translate bit: always real (10-670).
    return (static_cast<int>(m_.msp.pactReg) << 16) | psreg_;
}

void MspHardware::fastTaskSave()
{
    const int rb = saveAreaEnd() - kSaveAreaEnd;
    auto put = [&](const SaveField& f) {
        const int at = rb + f.offset;
        if (f.bytes == 1) {
            m_.writeByte(at, readRegister(f.reg));
        } else {
            const uint16_t v = readRegisterPair(f.reg);
            m_.writeByte(at - 1, static_cast<uint8_t>(v >> 8));
            m_.writeByte(at, static_cast<uint8_t>(v));
        }
    };
    for (const SaveField& f : kSaveArea) put(f);
    for (const SaveField& f : kSaveOnly) put(f);
    if (m_.faulted()) { m_.clearFault(); status_.sb4 |= kSb4NotValidAddress; }
}

void MspHardware::fastTaskLoad()
{
    const int rb = saveAreaEnd() - kSaveAreaEnd;
    for (const SaveField& f : kSaveArea) {
        const int at = rb + f.offset;
        if (f.bytes == 1) {
            writeRegister(f.reg, m_.readByte(at));
        } else {
            const uint16_t hi = m_.readByte(at - 1), lo = m_.readByte(at);
            writeRegisterPair(f.reg, static_cast<uint16_t>((hi << 8) | lo));
        }
    }
    const uint8_t privilege = m_.readByte(rb + kPrivilegeOffset) & MspRegisters::kPmrNotPrivileged;
    m_.msp.setPmr(static_cast<uint8_t>((m_.msp.pmr() & ~MspRegisters::kPmrNotPrivileged) | privilege));

    // 10-866 steps 6-7: the ATRs, backward from PATR:PSATR, into the group
    // register 7C names; PSATR keeps its value (C-02b, INFERRED).  A 7C that
    // names no task group falls back to SB1 40 (ASSUMED).
    const int end = (static_cast<int>(m_.msp.pactAtr) << 16) | psatr_;
    int last = dir_ & 0xFF;
    if ((last & 0xE0) != 0x80 && (last & 0xE0) != 0xC0) last = (status_.sb1 & kSb1TaskGroup1) != 0 ? 0x9F : 0xDF;
    for (int i = 0; i < kFastLoadAtrs; ++i) {
        const int at = end - 2 * i;
        const uint16_t hi = m_.readByte(at - 1), lo = m_.readByte(at);
        // System addresses 80-FF are ATR indexes 00-7F; a group that runs
        // below 80 wraps within them (ASSUMED; no IBM program does it).
        m_.atr[(last - i - 0x80) & 0x7F] = atrValue(static_cast<uint16_t>((hi << 8) | lo));
    }
    if (m_.faulted()) { m_.clearFault(); status_.sb4 |= kSb4NotValidAddress; }
}

// ---- the register space --------------------------------------------------------

// Once the storage configuration register (36) is set, a CSP write of an
// ATR naming a 2K frame beyond the storage installed, or of a PACT naming a
// real 64K block beyond it, is a storage exception: SB4 01 and an MSP check,
// and the register keeps its value.  The protecting
// values (FFFF, or every held bit on) and translation (PACT 80) are not
// addresses (section 18.4: INFERRED for ATRs and the IAR's PACT, ASSUMED for
// the other PACTs and for the value being kept).
bool MspHardware::atrBeyondStorage(uint16_t value) const
{
    if (other_[kRegStorageConfig] == 0) return false;
    if (m_.atrFormat() != machine::MachineState::AtrFormat::Nine || value == 0xFFFF) return false;
    const uint16_t held = m_.atrHeld(value);
    if (held != value) return true;                     // a frame wider than the ATR
    if (held == m_.atrHeld(0xFFFF)) return false;       // every held bit on: protects
    return !m_.inRange(static_cast<int>(held) << 11, 1);
}

bool MspHardware::pactBeyondStorage(uint8_t value) const
{
    if (other_[kRegStorageConfig] == 0 || (value & MspRegisters::kPactPmrBit) != 0) return false;
    return !m_.inRange(static_cast<int>(value & 0x7F) << 16, 1);
}

void MspHardware::storageException()
{
    status_.sb4 |= kSb4StorageException;
    checkRequest_ = true;
}

uint16_t MspHardware::atrValue(uint16_t value) const
{
    // A nine-bit ATR keeps bits 1FF only, so FFFF becomes the protecting
    // 1FF (SA21-9436 1-30, section 18.4).
    return m_.atrHeld(value);
}

uint16_t MspHardware::fold(uint16_t address) const
{
    address &= 0x1FF;
    if (address >= 0x100 && (status_.sb7 & kSb7ExtendedRegisters) == 0) address &= 0xFF;   // R-12 INFERRED
    return address;
}

bool MspHardware::isAtrAddress(uint16_t a) const
{
    return (a >= 0x80 && a <= 0xFF && !(a >= 0xA0 && a <= 0xA7)) || (a >= 0x100 && a <= 0x17F);
}

uint16_t& MspHardware::atrAt(uint16_t a)
{
    if (a >= 0x100) return extendedAtr_[a - 0x100];
    return m_.atr[a - 0x80];
}

// The sixteen 2-byte local storage registers 60-7F, high byte at the odd
// address (R-03).
uint8_t MspHardware::readLsr(uint16_t a)
{
    uint16_t v = 0;
    MspRegisters& r = m_.msp;
    switch (a | 1) {
        case kRegOp1: v = msp_.op1Logical_; break;
        case kRegOp2: v = msp_.op2Logical_; break;
        case kRegIar: v = r.iar; break;
        case kRegOpLsr: return a == kRegOpLsr ? latch_.op : latch_.q;
        case kRegXr1: v = r.xr1; break;
        case kRegXr2: v = r.xr2; break;
        case kRegArr: v = r.arr; break;
        case kRegLcrr: return a == kRegLcrr ? latch_.r : lcrrLow_;
        case 0x71: case 0x73: case 0x75: case 0x77: v = r.wr[4 + ((a - 0x70) >> 1)]; break;
        case kRegPsatr: v = psatr_; break;
        case kRegPsreg: v = psreg_; break;
        case kRegDir: v = dir_; break;
        case kRegPrpct: v = prpct_; break;
        default: break;
    }
    return static_cast<uint8_t>((a & 1) != 0 ? v >> 8 : v);
}

void MspHardware::markBadParity(uint16_t address)
{
    const uint16_t a = fold(address);
    if (a >= 0x60 && a <= 0x7F) badLsr_ |= 1u << (a - 0x60);
}

bool MspHardware::indexRegisterBadParity(int xr) const { return registerBadParity(xr == 1 ? kRegXr1 : kRegXr2); }

bool MspHardware::registerBadParity(uint16_t address) const
{
    if (address < 0x60 || address > 0x7F) return false;
    return (badLsr_ & (3u << ((address & ~1) - 0x60))) != 0;
}

void MspHardware::writeLsr(uint16_t a, uint8_t value)
{
    badLsr_ &= ~(1u << (a - 0x60));
    MspRegisters& r = m_.msp;
    auto merge = [&](uint16_t& reg) {
        reg = (a & 1) != 0 ? static_cast<uint16_t>((reg & 0x00FF) | (value << 8))
                           : static_cast<uint16_t>((reg & 0xFF00) | value);
    };
    switch (a | 1) {
        case kRegOp1: merge(msp_.op1Logical_); break;
        case kRegOp2: merge(msp_.op2Logical_); break;
        case kRegIar: merge(r.iar); break;
        case kRegOpLsr: (a == kRegOpLsr ? latch_.op : latch_.q) = value; break;
        case kRegXr1: merge(r.xr1); break;
        case kRegXr2: merge(r.xr2); break;
        case kRegArr: merge(r.arr); break;
        case kRegLcrr: (a == kRegLcrr ? latch_.r : lcrrLow_) = value; break;
        case 0x71: case 0x73: case 0x75: case 0x77: merge(r.wr[4 + ((a - 0x70) >> 1)]); break;
        case kRegPsatr: merge(psatr_); break;
        case kRegPsreg: merge(psreg_); break;
        case kRegDir: merge(dir_); break;
        case kRegPrpct: merge(prpct_); break;
        default: break;
    }
}

uint8_t MspHardware::readRegister(uint16_t address)
{
    const uint16_t a = fold(address);
    MspRegisters& r = m_.msp;
    if (isAtrAddress(a)) return static_cast<uint8_t>(atrAt(a));   // 1-byte ATR access: low byte, INFERRED
    if (a >= 0x60 && a <= 0x7F) return readLsr(a);
    switch (a) {
        case kRegCcr: return ccr_;
        case 0x39: case 0x3A: case 0x3B: return acr_[a - 0x39];
        // 37 senses ACR1 (3A) without its low three bits (the MSP tests
        // write 3A and read 37; its name and other bits are open; 18.4).
        case 0x37: return static_cast<uint8_t>(acr_[1] & 0xF8);
        case kRegBmr: return 0x00;
        // CMR 01 and PCSP 80 are one bit (R-08): sensed from PCSP.
        case kRegCmr: return static_cast<uint8_t>((r.cmr & 0xFE) | ((r.pactCsp & MspRegisters::kPactPmrBit) != 0 ? 1 : 0));
        case kRegPmr: return r.pmr();
        case kRegPsr: return static_cast<uint8_t>(r.psr() & 0x3F);   // 80 and 40 read 0 (R-09)
        case kRegSb0Sb1: return status_.sb0;
        case kRegSb2: return statusBytes().sb2;
        case kRegQ: return q_;
        case kRegSb4: return status_.sb4;
        case kRegSb5: return status_.sb5;
        case kRegSb6: return status_.sb6;
        case kRegSb7: return status_.sb7;
        case kRegSb8: return status_.sb8;
        case 0xA0: return r.pactDir;
        case 0xA1: return r.pactXr1;
        case 0xA2: return r.pactXr2;
        case 0xA3: return r.pactIar;
        case 0xA4: return r.pactReg;
        case 0xA5: return r.pactAtr;
        case 0xA7: return r.pactCsp;
        default: return other_[a];
    }
}

void MspHardware::writeRegister(uint16_t address, uint8_t value)
{
    const uint16_t a = fold(address);
    MspRegisters& r = m_.msp;
    if (isAtrAddress(a)) {
        uint16_t& atr = atrAt(a);
        atr = atrValue(static_cast<uint16_t>((atr & 0xFF00) | value));
        return;
    }
    if (a >= 0x60 && a <= 0x7F) { writeLsr(a, value); return; }
    switch (a) {
        case kRegCcr: ccr_ = value; refreshMsp(); return;
        case 0x39: case 0x3A: case 0x3B: acr_[a - 0x39] = value; return;
        case kRegBmr: return;
        case kRegCmr:
            // Three bits: the CSP's ATR bank (06) and translate (01); the
            // rest read 0 (SA21-9436 1-30; the MSP tests' FF reads 07).
            r.cmr = static_cast<uint8_t>(value & 0x07);
            r.setTranslatedAddressing((value & 0x01) != 0);
            return;
        case kRegPmr: r.setPmr(value); return;
        // A CSP PSR load takes 20/10/08 as given and makes 04/02/01 from
        // the loaded 04 and 01 only (R-09 VERIFIED, section 18.4).  The
        // native model's loadPsr is not this rule.
        case kRegPsr: r.loadCspPsr(value); return;
        case kRegSb0Sb1:
            status_.sb1 = value;
            if ((value & kSb1ResetInvalid) != 0) status_.sb2 &= static_cast<uint8_t>(~kSb2Invalid);
            if ((value & kSb1ForceCheck) != 0) {
                // A forced MSP check: SB2 40 and 02, and a machine check in
                // the CSP (the MSP tests' check test writes 41 and expects
                // SB2 4A after a reset; which SB1 bit forces it is ASSUMED).
                status_.sb2 |= kSb2ForcedCheck;
                status_.sb4 |= kSb4FirstPage;   // IBM test T2092 (section 18.4, INFERRED)
                forcedCheck_ = true;
                checkRequest_ = true;
            }
            if ((value & kSb1ResetLevel5) != 0) levelFive_ = false;
            refreshMsp();
            return;
        case kRegSb2: status_.sb2 = static_cast<uint8_t>(value & ~kSb2MspCheck); return;
        case kRegQ: q_ = value; return;
        case kRegSb4: status_.sb4 = value; return;
        case kRegSb5: status_.sb5 = value; return;
        case kRegSb6:
            // 20 (check reset) acts and is not kept; 02 reads 0 too (the
            // MSP tests' write FE reads back DC; section 18.4, INFERRED).
            status_.sb6 = static_cast<uint8_t>(value & ~(kSb6CheckReset | 0x02));
            if ((value & kSb6CompareReset) != 0) status_.sb2 &= static_cast<uint8_t>(~kSb2AddressCompare);
            if ((value & kSb6CheckReset) != 0) {
                status_.sb4 = status_.sb5 = 0;   // IBM test T2092, HIGH
                forcedCheck_ = false;
            }
            if ((value & kSb6ForceParity) != 0) {
                // SB6 01 forces a storage parity check: SB4 40 and an MSP
                // check (IBM test T2091; section 18.4, INFERRED).
                status_.sb4 |= kSb4TaskParity;
                checkRequest_ = true;
            }
            refreshMsp();
            return;
        case kRegSb7: status_.sb7 = value; return;
        case kRegSb8: status_.sb8 = value; return;
        case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5: case 0xA7:
            if (pactBeyondStorage(value)) { storageException(); return; }
            break;
        default: break;
    }
    switch (a) {
        case 0xA0: r.pactDir = value; return;
        case 0xA1: r.pactXr1 = value; return;
        case 0xA2: r.pactXr2 = value; return;
        case 0xA3: r.pactIar = value; return;
        case 0xA4: r.pactReg = value; return;
        case 0xA5: r.pactAtr = value; return;
        case 0xA7:
            r.pactCsp = value;
            r.setTranslatedAddressing((value & MspRegisters::kPactPmrBit) != 0);
            return;
        default: other_[a] = value; return;
    }
}

namespace {

// The high byte's address of a 2-byte access outside the single registers:
// registers pair as 2-byte registers with the high byte at the odd address,
// and either byte's address names the whole pair (section 18.4 for 60-7F,
// section 18.8 elsewhere, INFERRED).  At an odd address this is the
// research's pair (a, a-1); at an even one it is (a+1, a).
uint16_t pairHigh(uint16_t a) { return static_cast<uint16_t>(a | 1); }
// The PACT registers, the CMR and the PMR are single 8-bit registers that
// share bits (R-07, R-08).  To a 2-byte access each address is one register,
// as at an ATR address: the low byte is the register (18.4, INFERRED).
bool isSingleRegister(uint16_t a)
{
    return (a >= 0xA0 && a <= 0xA7) || a == MspHardwareControl::kRegCmr || a == MspHardwareControl::kRegPmr;
}

}  // namespace

uint16_t MspHardware::readRegisterPair(uint16_t address)
{
    const uint16_t named = fold(address);
    if (isAtrAddress(named)) return atrAt(named);
    if (isSingleRegister(named)) return readRegister(named);   // one register, high byte 00 (18.4)
    const uint16_t a = pairHigh(named);
    const uint8_t hi = readRegister(a);
    const uint8_t lo = readRegister(static_cast<uint16_t>((a - 1) & 0x1FF));
    return static_cast<uint16_t>((hi << 8) | lo);
}

void MspHardware::writeRegisterPair(uint16_t address, uint16_t value)
{
    const uint16_t named = fold(address);
    if (isAtrAddress(named)) {
        if (atrBeyondStorage(value)) { storageException(); return; }
        atrAt(named) = atrValue(value);
        return;
    }
    if (isSingleRegister(named)) { writeRegister(named, static_cast<uint8_t>(value)); return; }
    const uint16_t a = pairHigh(named);
    writeRegister(a, static_cast<uint8_t>(value >> 8));
    writeRegister(static_cast<uint16_t>((a - 1) & 0x1FF), static_cast<uint8_t>(value));
}

}  // namespace sim36::processors
