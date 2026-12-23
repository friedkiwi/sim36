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
#pragma once

#include <cstdint>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::machine { class MachineState; }
namespace sim36::processors { class MainStorageProcessor; class MspHardwareControl; }

namespace sim36::processors::microcode {

class MspBridge final : public CspMspPort {
public:
    // Enables the MSP's hardware surfaces for the family's card.
    MspBridge(CspState& state, const CspFamily& family, MainStorageProcessor& msp, machine::MachineState& m);

    uint8_t readMspRegister(uint16_t address) override;
    void writeMspRegister(uint16_t address, uint8_t value) override;
    uint16_t readMspRegisterPair(uint16_t address) override;
    void writeMspRegisterPair(uint16_t address, uint16_t value) override;
    bool readMain(uint16_t address, uint8_t& value) override;
    bool writeMain(uint16_t address, uint8_t value) override;

    // The run controls processor control forwards: E,8 reset, E,B start,
    // F,5 / F,1 stop latch, F,3 / E,F temporary stop request, E,1 / E,2
    // I/O service request (step).
    void resetMsp();
    void startMsp();
    void setStopLatch(bool on);
    void setTemporaryStopRequest(bool on);
    void setStepMode(bool on);

    // Whether the MSP is running, so the run loop interleaves it.
    bool mspRunning() const;
    MspHardwareControl& hardware() { return hw_; }

private:
    CspState& s_;
    const CspFamily& family_;
    MainStorageProcessor& msp_;
    machine::MachineState& m_;
    MspHardwareControl& hw_;
};

}  // namespace sim36::processors::microcode
