#include "Processors/Microcode/CspCore.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

CspCore::CspCore(CspState& state, ControlStore& cs, const CspFamily& family, CspMspPort& msp, CspIoPort& io,
                 CspProcessorPort& processor)
    : s_(state), cs_(cs), family_(family), msp_(msp), io_(io), processor_(processor), regs_(state, family)
{
}

void CspCore::reset() { notYet("the core"); }
bool CspCore::step() { notYet("the core"); }
uint64_t CspCore::run(uint64_t) { notYet("the core"); }
void CspCore::machineCheck(uint8_t) { notYet("the core"); }

}  // namespace sim36::processors::microcode
