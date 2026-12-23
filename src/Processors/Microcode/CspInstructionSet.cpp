#include "Processors/Microcode/CspInstructionSet.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

int CspInstructionSet::lengthOf(uint16_t) { notYet("the decoder"); }
CspInstruction CspInstructionSet::decode(uint16_t, uint16_t, CspConvention) { notYet("the decoder"); }
std::string CspInstructionSet::disassemble(const CspInstruction&, CspConvention) { notYet("the disassembler"); }

}  // namespace sim36::processors::microcode
