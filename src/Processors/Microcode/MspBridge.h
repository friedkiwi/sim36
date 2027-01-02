// The MSP as the microcode CSP sees it: the CSP side of the hardware seam.
// It turns the CSP's MSP register accesses, its main storage accesses and
// its MSP run controls into calls on the MSP's hardware surfaces
// (MspHardwareControl), and the MSP's level 5 request into the CSP's level
// 5 request latch, gated by the IL5 enables.
//
// Main storage: the PACT CSP register (MSP register A7) with bit 80 off
// gives a real address (its low 7 bits above the 16-bit address); with it
// on, the address is translated through the ATR group the control mode
// register (3E) selects.  A protected or invalid ATR fails the access.
//
// Rule ids (R-nn, C-nn, I-nn, M-nn) are those MspHardwareControl.h cites.
#pragma once

#include <cstdint>
#include <unordered_map>

#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"
#include "Processors/MspHardwareControl.h"
#include "Processors/MspServiceHost.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::machine { class MachineState; }
namespace sim36::processors { class MainStorageProcessor; }

namespace sim36::processors::microcode {

class MspBridge final : public CspMspPort, public CspCycleStealPort {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    // Enables the MSP's hardware surfaces for the family's card and listens
    // for the MSP's level 5 request.
    MspBridge(CspState& state, const CspFamily& family, MainStorageProcessor& msp, machine::MachineState& m);
    ~MspBridge() override;
    MspBridge(const MspBridge&) = delete;
    MspBridge& operator=(const MspBridge&) = delete;

    uint8_t readMspRegister(uint16_t address) override;
    void writeMspRegister(uint16_t address, uint8_t value) override;
    uint16_t readMspRegisterPair(uint16_t address) override;
    void writeMspRegisterPair(uint16_t address, uint16_t value) override;
    void markMspRegisterBadParity(uint16_t address) override;
    void mspAddressParityCheck(bool write, bool lowByte) override;
    void mainStorageDataParityCheck(uint16_t address) override;
    bool readMain(uint16_t address, uint8_t& value) override;
    bool takeMainStorageCheck() override;
    bool writeMain(uint16_t address, uint8_t value) override;
    // An attachment's cycle steal (CH-06, M-04, SO-21): real while the PACT
    // CSP register's bit 80 is off, else through the I/O ATR group the
    // attachment names, not the CMR's.  Not a CSP access: no SB4 status and
    // no address compare (ASSUMED: no source says a cycle steal sets them),
    // and not a synchronisation point.
    bool cycleStealMain(uint16_t address, uint8_t atrGroup, bool write, uint8_t& value) override;

    // The run controls processor control forwards: E,8 reset, E,B start,
    // F,5 / F,1 stop latch, F,3 / E,F temporary stop request, E,1 / E,2
    // I/O service request (step).
    void resetMsp();
    // MPLF E,8 from the CSP: the reset and its level 5 request (18.4).
    void resetMspByCsp();
    void startMsp();
    void setStopLatch(bool on);
    void setTemporaryStopRequest(bool on);
    void setStepMode(bool on);

    // Whether the MSP is running, so the run loop interleaves it.
    bool mspRunning() const;
    // A temporary stop request holds a running MSP at its next preemption
    // point until it is reset (spec 00 section 5; ASSUMED: no IBM program
    // we know of senses the difference from a stopped MSP).
    bool temporaryStopRequested() const { return temporaryStop_; }
    // Whether the run loop must hold the MSP before its next instruction.
    bool mspHeld() const;
    MspHardwareControl& hardware() { return hw_; }

    // ---- what the run loop asks ------------------------------------------
    // Pass the MSP's level 5 request to the CSP's level 5 request latch if
    // it is due and the gates are open: the external IL5 request enable
    // (I-02) and the IL5 interrupt enable (I-01a).  The latch, once set,
    // stays until the level's own reset clears it.  Called between CSP
    // instructions, so a gate opened while the MSP still requests lets the
    // request in at once.
    void sampleLevelFive()
    {
        if (s_.externalIl5Enabled && s_.il5InterruptEnabled && hw_.levelFiveRequest() &&
            s_.instructions >= levelFiveDue_)
            s_.request[5] = true;
    }
    // Whether that sampling has anything to do: with the gates as they are it
    // is called for nothing until the MSP raises its request.
    bool levelFiveOffered() const
    {
        return s_.externalIl5Enabled && s_.il5InterruptEnabled && hw_.levelFiveRequest();
    }
    // What takeSynchronisation() would answer.
    bool synchronisationPending() const { return sync_; }
    // True once since the last call if the CSP touched the MSP (a register,
    // a run control, a main storage byte) or the MSP raised level 5: the
    // points where the two processors synchronise and the run loop ends a
    // CSP quantum early.
    bool takeSynchronisation()
    {
        const bool was = sync_;
        sync_ = false;
        return was;
    }

private:
    // The real address of a CSP main storage access (M-01, M-02), or false
    // with the status set (M-03, M-04).
    bool resolveMain(uint16_t address, bool forWrite, int& real);
    void setSb4(uint8_t bits);
    // A register write that raised an MSP check: PEB 01 and the machine check.
    void takeMspCheck();
    int lastWriteReal_ = 0;
    // Main storage ECC (section 18.4).  Only halfwords whose check bits do
    // not match their data are kept: those an ECC-mode store wrote.  A
    // halfword whose data changed since is no longer one of them.
    struct EccHalfword {
        uint16_t data = 0;
        uint8_t check = 0;
        bool badHigh = false;
        bool badLow = false;
    };
    std::unordered_map<int, EccHalfword> ecc_;
    bool storageCheck_ = false;
    void eccStore(int real, bool badParity);
    uint8_t eccRead(int real, uint8_t stored);
    static constexpr uint16_t kRegStorageConfig = 0x36;
    static constexpr uint8_t kStorageConfigInhibit = 0x80;
    static constexpr uint8_t kPebMspCheck = 0x01;

    CspState& s_;
    MainStorageProcessor& msp_;
    machine::MachineState& m_;
    MspHardwareControl& hw_;
    bool temporaryStop_ = false;
    bool sync_ = false;
    // When the MSP's last level 5 request reaches the CSP, in CSP
    // instruction units (CspState::instructions).
    uint64_t levelFiveDue_ = 0;
};

}  // namespace sim36::processors::microcode
