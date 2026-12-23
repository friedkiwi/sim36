#include "Processors/Microcode/CspRegisterFile.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

CspRegisterFile::CspRegisterFile(CspState& state, const CspFamily& family) : s_(state), family_(family) {}

uint8_t CspRegisterFile::workRegister(CspLevel, int) const { notYet("the register file"); }
uint8_t CspRegisterFile::mar(CspLevel) const { notYet("the register file"); }
uint8_t CspRegisterFile::mab(CspLevel) const { notYet("the register file"); }
uint16_t CspRegisterFile::wr(int) const { notYet("the register file"); }
void CspRegisterFile::setWr(int, uint16_t) { notYet("the register file"); }
uint8_t CspRegisterFile::wrByte(int, bool) const { notYet("the register file"); }
void CspRegisterFile::setWrByte(int, bool, uint8_t) { notYet("the register file"); }
uint16_t CspRegisterFile::marValue() const { notYet("the register file"); }
void CspRegisterFile::setMarValue(uint16_t) { notYet("the register file"); }
uint16_t CspRegisterFile::mabValue() const { notYet("the register file"); }
void CspRegisterFile::setMabValue(uint16_t) { notYet("the register file"); }
uint16_t CspRegisterFile::lsr(uint8_t address) const { return s_.lsr[address & 0x3F]; }
void CspRegisterFile::setLsr(uint8_t address, uint16_t value) { s_.lsr[address & 0x3F] = value; }

}  // namespace sim36::processors::microcode
