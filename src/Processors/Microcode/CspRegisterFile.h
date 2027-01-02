// The local storage registers as the running level sees them.  On the P3
// families a level's WR0-WR7, MAR and MAB are fixed LSR addresses: main
// 00-07/08/09, machine check main's 00-07 with 0A/0B, level 1 10-17/0C/0D,
// level 2 18-1F/0E/0F, level 3 20-27/28/29, level 4 30-37/2C/2D, level 5
// 38-3F/2E/2F; LSR 2A/2B are the prefix registers.  MAR is the instruction
// address and MAB the link register: writing the running level's MAR is a
// jump.  The Stage 3 register file (level blocks mirrored in control
// storage) is a later family.
//
// Every instruction reads and writes registers through here several times,
// so the accessors are inline.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspRegisterFile {
public:
    // Throws for a family whose register file is not written yet.
    CspRegisterFile(CspState& state, const CspFamily& family);

    // The LSR address of a level's work register n (0-7), MAR and MAB.
    uint8_t workRegister(CspLevel level, int n) const { return static_cast<uint8_t>(map(level).workBase + (n & 7)); }
    uint8_t mar(CspLevel level) const { return map(level).mar; }
    uint8_t mab(CspLevel level) const { return map(level).mab; }

    // The running level's registers.
    uint16_t wr(int n) const { return s_.lsr[workRegister(s_.level, n)]; }
    void setWr(int n, uint16_t value) { s_.lsr[workRegister(s_.level, n)] = value; }
    // Byte select: high = true picks the high byte.
    uint8_t wrByte(int n, bool high) const
    {
        const uint16_t v = wr(n);
        return high ? static_cast<uint8_t>(v >> 8) : static_cast<uint8_t>(v & 0xFF);
    }
    void setWrByte(int n, bool high, uint8_t value)
    {
        const uint16_t v = wr(n);
        setWr(n, high ? static_cast<uint16_t>((v & 0x00FF) | (value << 8))
                      : static_cast<uint16_t>((v & 0xFF00) | value));
    }
    // MAR and MAB are the live instruction address and link register, not
    // copies of them (P-02): they are simply the level's LSRs, so writing the
    // running level's MAR LSR by any route is a jump.
    uint16_t marValue() const { return s_.lsr[mar(s_.level)]; }
    void setMarValue(uint16_t value) { s_.lsr[mar(s_.level)] = value; }
    uint16_t mabValue() const { return s_.lsr[mab(s_.level)]; }
    void setMabValue(uint16_t value) { s_.lsr[mab(s_.level)] = value; }

    // Any LSR by address (MVR, the panel, the trace).
    uint16_t lsr(uint8_t address) const { return s_.lsr[address & 0x3F]; }
    void setLsr(uint8_t address, uint16_t value) { s_.lsr[address & 0x3F] = value; }

    // The system reference code (LSR 0B).
    uint16_t src() const { return lsr(0x0B); }

private:
    // The P3 map (P-01).  The machine-check level has no work registers of
    // its own on these families: it runs on the main level's (P-03).
    struct LevelRegisters {
        uint8_t workBase;
        uint8_t mar;
        uint8_t mab;
    };
    static constexpr std::array<LevelRegisters, kCspLevels> kP3Map{{
        {0x00, 0x08, 0x09},   // main
        {0x10, 0x0C, 0x0D},   // level 1
        {0x18, 0x0E, 0x0F},   // level 2
        {0x20, 0x28, 0x29},   // level 3
        {0x30, 0x2C, 0x2D},   // level 4
        {0x38, 0x2E, 0x2F},   // level 5
        {0x00, 0x0A, 0x0B},   // machine check: main's WR0-7 (P-03)
    }};
    static const LevelRegisters& map(CspLevel level) { return kP3Map[static_cast<std::size_t>(level)]; }

    CspState& s_;
};

}  // namespace sim36::processors::microcode
