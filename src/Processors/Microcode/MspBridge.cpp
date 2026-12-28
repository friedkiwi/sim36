#include "Processors/Microcode/MspBridge.h"

#include <cmath>

#include "Machine/MachineState.h"
#include "Processors/MainStorageProcessor.h"
#include "Processors/MspHardwareControl.h"

namespace sim36::processors::microcode {

using HW = MspHardwareControl;

namespace {

// The ATR group a translated CSP access goes through, by the CMR's bank code
// (bits 06), as the index of the group's first ATR in MachineState::atr
// (system address minus 80).  Code 0 is task group 0 (C0) and code 1 I/O
// group 0 (E0), both INFERRED from IBM code that needs them; code 2 is
// task group 1 (80), INFERRED from IBM's storage card test, which sets CMR 04
// and the ATR at 80 for its CSP stores (section 18.4); code 3, I/O group 1
// (A0), is what is left (ASSUMED) (M-02).
constexpr int kCmrGroupBase[4] = {0xC0 - 0x80, 0xE0 - 0x80, 0x80 - 0x80, 0xA0 - 0x80};

}  // namespace

MspBridge::MspBridge(CspState& state, const CspFamily& family, MainStorageProcessor& msp, machine::MachineState& m)
    : s_(state), msp_(msp), m_(m), hw_(msp.enableHardwareSurfaces(family.mspGeneration))
{
    // The microcode CSP's machine has the architected nine-bit ATRs
    // (SA21-9436 1-30): the MSP tests write A5A5 and read back 01A5.  The
    // native model keeps the extended format (section 18.4).
    // A machine with more than 1 MB holds one bit more, 0200, which IBM's
    // storage sizing test looks for (section 18.4).
    m_.setAtrFormat(machine::MachineState::AtrFormat::Nine,
                    m_.installedMainStorageBytes() > 1024 * 1024 ? 0x3FF : 0x1FF);
    // The MSP raises its level 5 request when it stops itself (I-01).  It
    // reaches the CSP after the delay the surfaces give, in CSP instruction
    // units, and only through the gates sampleLevelFive() applies.
    hw_.setLevelFiveListener([this](MspStopCause, double delayMicros) {
        const double units = std::ceil(delayMicros * 10000.0 / static_cast<double>(kCspTenthNanosPerInstruction));
        levelFiveDue_ = s_.instructions + (units > 0 ? static_cast<uint64_t>(units) : 0);
        sync_ = true;
        sampleLevelFive();
    });
}

MspBridge::~MspBridge() { hw_.setLevelFiveListener(nullptr); }

// ---- the register space (R-01 .. R-13) ---------------------------------
// The hardware surfaces hold the whole map: the fold of 100-1FF (R-12), the
// pair order (R-03), whole ATRs (R-04), the shared PMR / PACT and CMR / PCSP
// bits (R-07, R-08) and the PSR load rule (R-09).  The bridge adds only the
// synchronisation point every access is (spec 00 section 5).

uint8_t MspBridge::readMspRegister(uint16_t address)
{
    sync_ = true;
    return hw_.readRegister(address);
}

void MspBridge::writeMspRegister(uint16_t address, uint8_t value)
{
    sync_ = true;
    hw_.writeRegister(address, value);
    takeMspCheck();
}

void MspBridge::takeMspCheck()
{
    // An MSP check the write raised is the CSP's machine check, PEB 01; with
    // checks disabled only the PEB is set (P-35).
    if (!hw_.takeCheckRequest()) return;
    s_.processorErrorByte |= kPebMspCheck;
    if (s_.checksEnabled) s_.machineCheckPending = true;
}

uint16_t MspBridge::readMspRegisterPair(uint16_t address)
{
    sync_ = true;
    return hw_.readRegisterPair(address);
}

void MspBridge::writeMspRegisterPair(uint16_t address, uint16_t value)
{
    sync_ = true;
    hw_.writeRegisterPair(address, value);
    takeMspCheck();
}

// ---- CSP main storage (M-01 .. M-05) -------------------------------------

void MspBridge::setSb4(uint8_t bits)
{
    hw_.writeRegister(HW::kRegSb4, static_cast<uint8_t>(hw_.statusBytes().sb4 | bits));
}

bool MspBridge::resolveMain(uint16_t address, bool forWrite, int& real)
{
    sync_ = true;
    const machine::MspRegisters& r = m_.msp;
    // PCSP bit 80 off: real, PCSP's low 7 bits above the address (M-01).
    // On: through the ATR group the CMR's bank code names (M-02).  A
    // protected or invalid ATR is a storage exception to the CSP itself:
    // SB4 01, which SB2 02 reflects, and the core's machine check (M-03,
    // I-06).  The ATR's width is the machine's AtrFormat.
    const int group = kCmrGroupBase[(r.cmr >> 1) & 0x03];
    // Storage configuration register 36 with bit 80 on: no CSP access finds
    // valid storage, SB4 10 (section 18.4, ASSUMED: one test, which sets the
    // bit and expects a store to fail that way).
    if ((hw_.readRegister(kRegStorageConfig) & kStorageConfigInhibit) != 0) {
        setSb4(HW::kSb4NotValidAddress);
        return false;
    }
    if (!m_.resolve(address, r.pactCsp, group, forWrite, real)) {
        setSb4(HW::kSb4StorageException);
        return false;
    }
    // Beyond the storage behind the machine: SB4 10, not valid MS address
    // (M-04).  That the access then fails like a storage exception is
    // ASSUMED; the research model wraps instead and counts it.
    if (!m_.inRange(real, 1)) {
        setSb4(HW::kSb4NotValidAddress | HW::kSb4BeyondStorage);
        return false;
    }
    // The access takes part in the MS address compare (CCR 10 inhibits it).
    hw_.cspStorageAccess(address, real);
    return true;
}

bool MspBridge::readMain(uint16_t address, uint8_t& value)
{
    int real = 0;
    if (!resolveMain(address, false, real)) return false;
    value = m_.readByte(real);
    if (!ecc_.empty()) value = eccRead(real, value);
    return true;
}

bool MspBridge::takeMainStorageCheck()
{
    const bool check = storageCheck_;
    storageCheck_ = false;
    return check;
}

namespace {

// The main storage ECC: a (22,16) single-error-correcting, double-error-
// detecting code on each halfword with six check bits.  Each data bit's
// column (bit 15 first) has three of the six syndrome bits on; a check bit's
// column is its own bit.  Derived from IBM's MS ECC test T2061 (DSKT01);
// section 18.4, INFERRED.
constexpr uint8_t kEccDataColumn[16] = {0x0B, 0x13, 0x23, 0x0D, 0x25, 0x0E, 0x16, 0x26,
                                        0x19, 0x1A, 0x1C, 0x29, 0x2C, 0x31, 0x32, 0x34};

uint8_t eccCheckBits(uint16_t data)
{
    uint8_t c = 0;
    for (int bit = 0; bit < 16; ++bit)
        if ((data >> (15 - bit)) & 1) c ^= kEccDataColumn[bit];
    return c;
}

bool oddParity(uint8_t v)
{
    v ^= static_cast<uint8_t>(v >> 4);
    v ^= static_cast<uint8_t>(v >> 2);
    v ^= static_cast<uint8_t>(v >> 1);
    return (v & 1) != 0;
}

}  // namespace

// A CSP store in ECC mode (SB6 10) writes the check bits from the two bytes'
// parities as they arrived, check bit 0 from the high byte and 1 from the
// low, and the other four as zero, instead of generating them (section 18.4,
// INFERRED).  Any other store generates them: nothing to keep.
void MspBridge::eccStore(int real, bool badParity)
{
    const int half = real & ~1;
    if ((hw_.statusBytes().sb6 & HW::kSb6EccMode) == 0) {
        if (!ecc_.empty()) ecc_.erase(half);
        return;
    }
    EccHalfword e;
    if (auto it = ecc_.find(half); it != ecc_.end()) e = it->second;
    if ((real & 1) != 0) e.badLow = badParity;
    else e.badHigh = badParity;
    e.data = static_cast<uint16_t>((m_.readByte(half) << 8) | m_.readByte(half + 1));
    const bool high = oddParity(static_cast<uint8_t>(e.data >> 8)) != e.badHigh;
    const bool low = oddParity(static_cast<uint8_t>(e.data)) != e.badLow;
    e.check = static_cast<uint8_t>((high ? 0x01 : 0x00) | (low ? 0x02 : 0x00));
    ecc_[half] = e;
}

// A CSP read of a halfword whose check bits disagree: a syndrome that names
// one bit corrects it (a check bit's error leaves the data alone), any other
// is uncorrectable and the data come as stored.  With SB6 08 or 04 on the
// error is an MSP check (section 18.4, INFERRED).
uint8_t MspBridge::eccRead(int real, uint8_t stored)
{
    const int half = real & ~1;
    const auto it = ecc_.find(half);
    if (it == ecc_.end()) return stored;
    uint16_t data = static_cast<uint16_t>((m_.readByte(half) << 8) | m_.readByte(half + 1));
    if (data != it->second.data) { ecc_.erase(it); return stored; }   // rewritten since
    const uint8_t syndrome = static_cast<uint8_t>(eccCheckBits(data) ^ it->second.check);
    if (syndrome == 0) return stored;
    bool corrected = (syndrome & (syndrome - 1)) == 0;   // one check bit
    for (int bit = 0; bit < 16 && !corrected; ++bit) {
        if (kEccDataColumn[bit] == syndrome) {
            data = static_cast<uint16_t>(data ^ (0x8000 >> bit));
            corrected = true;
        }
    }
    if ((hw_.statusBytes().sb6 & HW::kSb6StorageChecks) != 0) {
        hw_.storageEccCheck(real, corrected);
        storageCheck_ = true;
    }
    return static_cast<uint8_t>((real & 1) != 0 ? data : data >> 8);
}

bool MspBridge::writeMain(uint16_t address, uint8_t value)
{
    int real = 0;
    if (!resolveMain(address, true, real)) return false;
    m_.writeByte(real, value);
    lastWriteReal_ = real;
    eccStore(real, false);
    return true;
}

// An attachment's cycle steal always goes through its I/O ATR group,
// whatever PCSP and the CMR say about the CSP's own accesses (M-04).  No
// program seen so far tells the two rules apart once the CMR is written
// right: the 5362 customer setup keeps PCSP on while it cycle-steals.
bool MspBridge::cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value)
{
    int real = 0;
    if (!m_.translate(address, atrGroup - 0x80, write, real) || !m_.inRange(real, 1)) return false;
    if (write)
        m_.writeByte(real, value);
    else
        value = m_.readByte(real);
    return true;
}

// ---- run controls (C-01 .. C-06) -------------------------------------------

void MspBridge::resetMsp()
{
    sync_ = true;
    hw_.resetMsp();
}

void MspBridge::markMspRegisterBadParity(uint16_t address)
{
    sync_ = true;
    hw_.markBadParity(address);
}

void MspBridge::mspAddressParityCheck(bool write, bool lowByte)
{
    sync_ = true;
    hw_.cspAddressParityCheck(write, lowByte);
}

void MspBridge::mainStorageDataParityCheck(uint16_t address)
{
    sync_ = true;
    (void)address;   // the byte the last CSP store wrote
    hw_.storageDataParityCheck(lastWriteReal_);
    eccStore(lastWriteReal_, true);
}

void MspBridge::resetMspByCsp()
{
    resetMsp();
    hw_.raiseResetLevelFive();
}

void MspBridge::startMsp()
{
    sync_ = true;
    hw_.startMsp();
}

void MspBridge::setStopLatch(bool on)
{
    sync_ = true;
    hw_.setStopLatch(on);
}

void MspBridge::setTemporaryStopRequest(bool on)
{
    sync_ = true;
    temporaryStop_ = on;
}

void MspBridge::setStepMode(bool on)
{
    sync_ = true;
    hw_.setStepMode(on);
}

bool MspBridge::mspRunning() const { return hw_.mspRunning(); }

bool MspBridge::mspHeld() const { return temporaryStop_ && msp_.atPreemptionPoint(); }

// ---- level 5 (I-01, I-01a, I-02) ---------------------------------------------

void MspBridge::sampleLevelFive()
{
    if (!hw_.levelFiveRequest() || s_.instructions < levelFiveDue_) return;
    if (s_.externalIl5Enabled && s_.il5InterruptEnabled) s_.request[5] = true;
}

bool MspBridge::takeSynchronisation()
{
    const bool was = sync_;
    sync_ = false;
    return was;
}

}  // namespace sim36::processors::microcode
