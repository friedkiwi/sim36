#include "Processors/Microcode/CspProcessorControl.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

CspProcessorControl::CspProcessorControl(CspState& state, const CspFamily& family, MspBridge& msp,
                                         ServiceProcessor& panel)
    : s_(state), family_(family), msp_(msp), panel_(panel)
{
}

void CspProcessorControl::processorLoad(uint8_t, uint8_t) { notYet("processor load"); }
uint8_t CspProcessorControl::processorSense(uint8_t) { notYet("processor sense"); }
void CspProcessorControl::advance(uint64_t) { notYet("the timer"); }

}  // namespace sim36::processors::microcode
