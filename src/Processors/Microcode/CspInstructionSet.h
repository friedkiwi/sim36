// Decoding and disassembling CSP instructions.  One 16-bit word, op code in
// bits 0-3; BX and BALX (2F80 / 2FC0) and IOBOC (B m D 0) take a second
// word.  The decoder is pure: it does not touch the machine, so the core,
// the monitor's disassembler and the instruction vectors share it.
#pragma once

#include <cstdint>
#include <string>

#include "Processors/Microcode/CspFamily.h"

namespace sim36::processors::microcode {

struct CspInstruction {
    uint16_t word = 0;
    uint16_t secondWord = 0;
    uint8_t op = 0;          // bits 0-3
    int length = 1;          // words
    bool defined = true;     // false: an encoding the instruction set leaves undefined
};

class CspInstructionSet {
public:
    // Whether `word` takes a second word.
    static int lengthOf(uint16_t word);
    static CspInstruction decode(uint16_t word, uint16_t secondWord, CspConvention convention);
    // One line of disassembly: mnemonic and operands, no address.
    static std::string disassemble(const CspInstruction& insn, CspConvention convention);
};

}  // namespace sim36::processors::microcode
