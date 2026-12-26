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
    return true;
}

bool MspBridge::writeMain(uint16_t address, uint8_t value)
{
    int real = 0;
    if (!resolveMain(address, true, real)) return false;
    m_.writeByte(real, value);
    lastWriteReal_ = real;
    return true;
}

bool MspBridge::cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value)
{
    const machine::MspRegisters& r = m_.msp;
    int real = 0;
    if (!m_.resolve(address, r.pactCsp, atrGroup - 0x80, write, real) || !m_.inRange(real, 1)) return false;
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

void MspBridge::mspAddressParityCheck(bool write)
{
    sync_ = true;
    hw_.cspAddressParityCheck(write);
}

void MspBridge::mainStorageDataParityCheck(uint16_t address)
{
    sync_ = true;
    (void)address;   // the byte the last CSP store wrote
    hw_.storageDataParityCheck(lastWriteReal_);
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
