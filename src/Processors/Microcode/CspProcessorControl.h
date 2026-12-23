// Processor load and processor sense (op B functions A and 6): the condition
// latches, the storage control byte, the timer level, the BAR, the level 5
// and timer controls, the interrupt and check enables, machine-check entry
// and return, the MSP run controls (through the bridge) and the panel
// functions (through the service processor).  Also the 8-ms timer and the
// I/O clocks, which advance with guest time.
#pragma once

#include <cstdint>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class MspBridge;
class ServiceProcessor;

class CspProcessorControl final : public CspProcessorPort {
public:
    CspProcessorControl(CspState& state, const CspFamily& family, MspBridge& msp, ServiceProcessor& panel);

    void processorLoad(uint8_t m, uint8_t operand) override;
    uint8_t processorSense(uint8_t m) override;

    // Guest time moved on by `instructions` CSP instruction units: tick the
    // I/O clocks and fire the 8-ms timer at its level.
    void advance(uint64_t instructions);

private:
    CspState& s_;
    const CspFamily& family_;
    MspBridge& msp_;
    ServiceProcessor& panel_;
    uint64_t timerRemainder_ = 0;
    uint64_t clockRemainder_ = 0;
};

}  // namespace sim36::processors::microcode
