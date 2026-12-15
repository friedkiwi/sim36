#include "Machine/MspRegisters.h"

namespace sim36::machine {

uint8_t MspRegisters::normalisedPsr(uint8_t value)
{
    uint8_t v = value;
    if ((v & 0x01) != 0)            // bit 7 on -> 5 and 6 forced off
        v = static_cast<uint8_t>((v & ~0x06) | 0x01);
    else if ((v & 0x02) == 0)       // bits 6 and 7 off -> bit 5 on
        v |= 0x04;
    else                            // bit 6 on, 7 off -> bit 5 off
        v &= 0xFB;
    return v;
}

const char* MspRegisters::psrLoadRule(uint8_t value)
{
    if (normalisedPsr(value) == value) return nullptr;
    if ((value & 0x01) != 0) return "bit 7 (equal) on forces bits 5 (high) and 6 (low) off";
    if ((value & 0x02) == 0) return "bits 6 (low) and 7 (equal) off force bit 5 (high) on";
    return "bit 6 (low) on with bit 7 off forces bit 5 (high) off";
}

void MspRegisters::loadPsr(uint8_t value) { psr_ = normalisedPsr(value); }

void MspRegisters::loadPsrFromWmpr(uint8_t wmpr)
{
    const bool b7 = (wmpr & 0x01) != 0;
    const bool b5 = (wmpr & 0x04) != 0;
    if (b7) psr_ = static_cast<uint8_t>((psr_ & ~0x06) | 0x01);
    else if (!b5) psr_ = static_cast<uint8_t>((psr_ & ~0x01) | 0x02);
    else psr_ = static_cast<uint8_t>(psr_ & ~0x02);
}

uint8_t MspRegisters::pmr() const
{
    uint8_t v = static_cast<uint8_t>(pmrOwnBits_ & (kPmrTaskDispatch | kPmrNotPrivileged));
    if (pactXr1Bit()) v |= kPmrPxr1;
    if (pactIarBit()) v |= kPmrPiar;
    if (pactXr2Bit()) v |= kPmrPxr2;
    if (pactPdirBit()) v |= kPmrPdir;
    return v;
}

void MspRegisters::setPmr(uint8_t value)
{
    pmrOwnBits_ = static_cast<uint8_t>(value & (kPmrTaskDispatch | kPmrNotPrivileged));
    setPactXr1Bit((value & kPmrPxr1) != 0);
    setPactIarBit((value & kPmrPiar) != 0);
    setPactXr2Bit((value & kPmrPxr2) != 0);
    setPactPdirBit((value & kPmrPdir) != 0);
}

void MspRegisters::setTranslatedAddressing(bool on)
{
    cmr = static_cast<uint8_t>(on ? (cmr | 0x01) : (cmr & ~0x01));
    pactCsp = setBit(pactCsp, on);
}

void MspRegisters::reset()
{
    iar = arr = xr1 = xr2 = 0;
    psr_ = 0;
    pactDir = pactXr1 = pactXr2 = pactIar = pactCsp = 0;   // untranslated
    pactReg = pactAtr = 0;
    pmrOwnBits_ = cmr = 0;
    for (uint16_t& w : wr) w = 0;
}

}  // namespace sim36::machine
