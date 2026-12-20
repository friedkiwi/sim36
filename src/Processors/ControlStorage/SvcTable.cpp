#include "Processors/ControlStorage/SvcTable.h"

namespace sim36::processors::controlstorage {

bool SvcTable::isRejected(uint8_t r)
{
    switch (r) {
        case 0x15: case 0x16: case 0x1C: case 0x1F: case 0x27: case 0x28: case 0x29: case 0x2A:
        case 0x47: case 0x49: case 0x4A: case 0x4B:
            return true;
        default:
            return false;
    }
}

bool SvcTable::isImplemented(uint8_t r)
{
    if (isRejected(r)) return false;
    if (r <= 0x36) return true;
    if (r == kSpoolWriterSvc) return true;   // pre-A/36: see SvcTable.h
    if (r >= 0x40 && r <= 0x4C) return true;
    if (r >= 0x50 && r <= 0x53) return true;   // 0x53: undocumented, dispatched on the A/36 only
    return false;
}

DispatchClass SvcTable::classify(uint8_t r)
{
    switch (r) {
        case 0x09: case 0x0A: case 0x0C: case 0x0D: case 0x0E: case 0x1A: case 0x1B: case 0x22:
            return DispatchClass::Immediate;
        default:
            break;
    }
    if (r >= 0x40 && r <= 0x52) return DispatchClass::Delayed;
    return DispatchClass::Overlapped;
}

DispatchClass SvcTable::classifyRequest(uint8_t r, bool diskCacheHit)
{
    if (r == 0x51 && diskCacheHit) return DispatchClass::Immediate;
    return classify(r);
}

int SvcTable::inlineParameters(uint8_t r)
{
    switch (r) {
        case 0x00: case 0x01: case 0x03: case 0x12: case 0x19: case 0x1B: case 0x22:
            return 2;
        // 0F is 3: SA21-9436 3-89 names "Inline parameter 3", its worked
        // example is the six-byte F4000F204700, and phase 1 only decodes
        // coherently with 3.  14 is the Advanced/36's private transfer,
        // whose handler reads all three saved inline bytes.
        case 0x0E: case 0x0F: case 0x10: case 0x14: case 0x1A: case 0x50: case 0x51:
            return 3;
        // 1E Task Wait (3-102) prints Byte 4; 08 (3-97) Byte 4 only; 05
        // (3-103) takes op code, Q-byte, R-byte and nothing else.
        case 0x04: case 0x08: case 0x0B: case 0x0C: case 0x0D: case 0x13: case 0x17: case 0x1D:
        case 0x1E: case 0x21: case 0x23: case 0x24: case 0x2B: case 0x4C: case 0x52:
            return 1;
        default:
            return 0;
    }
}

bool SvcTable::isImplementedOnSystemUnit(uint8_t r)
{
    return r != 0x53 && isImplemented(r);
}

bool SvcTable::isPrivilegedOnSystemUnit(uint8_t r)
{
    switch (r) {
        case 0x04: case 0x09: case 0x0A: case 0x0C: case 0x12: case 0x1A: case 0x22: case 0x3F:
        case 0x50: case 0x52:
        // Error-06 slots: refused whatever the task's state.
        case 0x15: case 0x16: case 0x1F: case 0x27: case 0x28: case 0x29: case 0x2A:
            return false;
        default:
            break;
    }
    if (r <= 0x36) return true;
    if (r >= 0x40 && r <= 0x4C) return true;
    return r == 0x51;
}

DispatchClass SvcTable::classifyOnSystemUnit(uint8_t r)
{
    switch (r) {
        case 0x0A: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x1A: case 0x1B: case 0x22: case 0x3F:
            return DispatchClass::Immediate;
        default:
            break;
    }
    if (r >= 0x40 && r <= 0x52) return DispatchClass::Delayed;
    return DispatchClass::Overlapped;
}

uint16_t SvcTable::deviceEventTypeOnSystemUnit(uint8_t r)
{
    switch (r) {
        case 0x40: return 0x8000;   // disk
        case 0x41: return 0x4000;   // diskette
        case 0x42: return 0x2000;   // work station and printer
        case 0x43: return 0x1000;   // work station
        case 0x44: return 0x0800;   // communications
        case 0x46: return 0x0200;   // tape
        default: return 0x0000;
    }
}

uint16_t SvcTable::deviceEventType(bool systemUnit, uint8_t r, uint8_t q, uint16_t wr6)
{
    constexpr uint8_t kEventTypeInWr6 = 0x04;
    const bool fromWr6 = (q & kEventTypeInWr6) != 0;
    if (systemUnit) return fromWr6 ? wr6 : deviceEventTypeOnSystemUnit(r);
    switch (r) {
        case 0x42: return 0x2000;
        case 0x43: return 0x1000;
        case 0x44: return fromWr6 ? wr6 : 0x0800;
        default: return 0x0000;
    }
}

}  // namespace sim36::processors::controlstorage
