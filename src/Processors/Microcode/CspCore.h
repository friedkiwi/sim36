// The CSP's fetch, decode and execute loop, the levels and the interrupt
// sampling between instructions.  Everything outside the processor goes
// through the ports (CspPorts.h).
#pragma once

#include <cstdint>

#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspPorts.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspCore {
public:
    CspCore(CspState& state, ControlStore& cs, const CspFamily& family, CspMspPort& msp, CspIoPort& io,
            CspProcessorPort& processor);

    // The CSP's power-on reset: levels, latches and enables to their reset
    // values, the main level's MAR at 0000.  Control storage and the LSRs
    // are left as they are.
    void reset();

    // Take a pending interrupt if one is due, then run one instruction.
    // False when the CSP is stopped (CspState::stop says why) and nothing ran.
    bool step();
    // Run up to `limit` instructions; returns how many ran.
    uint64_t run(uint64_t limit);

    // Raise a machine check from outside an instruction (a device, the
    // bridge).  Taken after the current instruction, as the hardware does.
    void machineCheck(uint8_t pebBits);

    CspRegisterFile& registers() { return regs_; }
    void setTraceSink(CspTraceSink* sink) { trace_ = sink; }

private:
    CspState& s_;
    ControlStore& cs_;
    const CspFamily& family_;
    CspMspPort& msp_;
    CspIoPort& io_;
    CspProcessorPort& processor_;
    CspRegisterFile regs_;
    CspTraceSink* trace_ = nullptr;
};

}  // namespace sim36::processors::microcode
