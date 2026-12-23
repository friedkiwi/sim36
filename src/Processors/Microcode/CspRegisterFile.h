// The local storage registers as the running level sees them.  On the P3
// families a level's WR0-WR7, MAR and MAB are fixed LSR addresses: main
// 00-07/08/09, machine check main's 00-07 with 0A/0B, level 1 10-17/0C/0D,
// level 2 18-1F/0E/0F, level 3 20-27/28/29, level 4 30-37/2C/2D, level 5
// 38-3F/2E/2F; LSR 2A/2B are the prefix registers.  MAR is the instruction
// address and MAB the link register: writing the running level's MAR is a
// jump.  The Stage 3 register file (level blocks mirrored in control
// storage) is a later family.
#pragma once

#include <cstdint>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspRegisterFile {
public:
    CspRegisterFile(CspState& state, const CspFamily& family);

    // The LSR address of a level's work register n (0-7), MAR and MAB.
    uint8_t workRegister(CspLevel level, int n) const;
    uint8_t mar(CspLevel level) const;
    uint8_t mab(CspLevel level) const;

    // The running level's registers.
    uint16_t wr(int n) const;
    void setWr(int n, uint16_t value);
    // Byte select: high = true picks the high byte.
    uint8_t wrByte(int n, bool high) const;
    void setWrByte(int n, bool high, uint8_t value);
    uint16_t marValue() const;
    void setMarValue(uint16_t value);
    uint16_t mabValue() const;
    void setMabValue(uint16_t value);

    // Any LSR by address (MVR, the panel, the trace).
    uint16_t lsr(uint8_t address) const;
    void setLsr(uint8_t address, uint16_t value);

    // The system reference code (LSR 0B).
    uint16_t src() const { return lsr(0x0B); }

private:
    CspState& s_;
    const CspFamily& family_;
};

}  // namespace sim36::processors::microcode
