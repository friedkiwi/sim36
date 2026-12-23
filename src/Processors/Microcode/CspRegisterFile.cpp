#include "Processors/Microcode/CspRegisterFile.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

namespace {

// The P3 map (P-01).  The machine-check level has no work registers of its
// own on these families: it runs on the main level's (P-03).
struct LevelRegisters {
    uint8_t workBase;
    uint8_t mar;
    uint8_t mab;
};

constexpr LevelRegisters kP3Map[kCspLevels] = {
    {0x00, 0x08, 0x09},   // main
    {0x10, 0x0C, 0x0D},   // level 1
    {0x18, 0x0E, 0x0F},   // level 2
    {0x20, 0x28, 0x29},   // level 3
    {0x30, 0x2C, 0x2D},   // level 4
    {0x38, 0x2E, 0x2F},   // level 5
    {0x00, 0x0A, 0x0B},   // machine check: main's WR0-7 (P-03)
};

const LevelRegisters& p3(const CspFamily& family, CspLevel level)
{
    // The Stage 3 register file (P-12..P-17) keeps a block per level and
    // mirrors it in control storage; it comes with the 5360 Stage 3 family.
    if (family.convention != CspConvention::P3) notYet("the Stage 3 register file");
    return kP3Map[static_cast<int>(level)];
}

}  // namespace

CspRegisterFile::CspRegisterFile(CspState& state, const CspFamily& family) : s_(state), family_(family) {}

uint8_t CspRegisterFile::workRegister(CspLevel level, int n) const
{
    return static_cast<uint8_t>(p3(family_, level).workBase + (n & 7));
}

uint8_t CspRegisterFile::mar(CspLevel level) const { return p3(family_, level).mar; }
uint8_t CspRegisterFile::mab(CspLevel level) const { return p3(family_, level).mab; }

uint16_t CspRegisterFile::wr(int n) const { return s_.lsr[workRegister(s_.level, n)]; }
void CspRegisterFile::setWr(int n, uint16_t value) { s_.lsr[workRegister(s_.level, n)] = value; }

uint8_t CspRegisterFile::wrByte(int n, bool high) const
{
    const uint16_t v = wr(n);
    return high ? static_cast<uint8_t>(v >> 8) : static_cast<uint8_t>(v & 0xFF);
}

void CspRegisterFile::setWrByte(int n, bool high, uint8_t value)
{
    const uint16_t v = wr(n);
    setWr(n, high ? static_cast<uint16_t>((v & 0x00FF) | (value << 8)) : static_cast<uint16_t>((v & 0xFF00) | value));
}

// MAR and MAB are the live instruction address and link register, not
// copies of them (P-02): they are simply the level's LSRs, so writing the
// running level's MAR LSR by any route is a jump.
uint16_t CspRegisterFile::marValue() const { return s_.lsr[mar(s_.level)]; }
void CspRegisterFile::setMarValue(uint16_t value) { s_.lsr[mar(s_.level)] = value; }
uint16_t CspRegisterFile::mabValue() const { return s_.lsr[mab(s_.level)]; }
void CspRegisterFile::setMabValue(uint16_t value) { s_.lsr[mab(s_.level)] = value; }

uint16_t CspRegisterFile::lsr(uint8_t address) const { return s_.lsr[address & 0x3F]; }
void CspRegisterFile::setLsr(uint8_t address, uint16_t value) { s_.lsr[address & 0x3F] = value; }

}  // namespace sim36::processors::microcode
