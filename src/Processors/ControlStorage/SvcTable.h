// The SVC dispatch classes, the implemented set and the inline parameter
// counts.  The R-byte ranges are structural: 0x00-0x36 dispatch through one
// table, 0x40-0x4C through another, 0x50-0x53 on a third path, and the gaps
// are rejected outright - except 0x3F, which a pre-A/36 release issues.
#pragma once

#include <cstdint>

#include "Processors/ControlStorage/IControlStorageProcessor.h"

namespace sim36::processors::controlstorage {

class SvcTable {
public:
    // Refused before the switch: ten are undocumented on the System/36 and
    // two the manual documents but address hardware this model does not
    // carry (47, the magnetic character reader; 49, LAN/X.21).  An emulator
    // modelling decision, not "error 6 from the machine".
    static bool isRejected(uint8_t r);
    // SVC 3F.  The Advanced/36 has no call here: NuEmul::nusvc compares
    // R > 0x36 at c18e3730 and sends 37-3F to nuerio(6) at c18e3760, which
    // abends the issuing task through nuerr2/nuab.  SSP R2 (5727-SS1 R02)
    // issues it exactly once, `F4 40 3F` with no inline bytes at SPWRT+09C5,
    // and the spool writer runs straight on to an SVC 04 without testing a
    // condition, register or storage byte.  SSP R1 and R3 through R5.1 carry
    // the identical spool-writer code with those three bytes deleted, and
    // neither 5.1 nor 7.5 issues 3F anywhere.  So 3F is accepted and returns
    // to the next instruction, which is what the pre-A/36 machine R2 ran on
    // had to do for the spool writer to finish a print file.
    static constexpr uint8_t kSpoolWriterSvc = 0x3F;
    static bool isImplemented(uint8_t r);
    // The eight immediate calls; everything else in 0x00-0x36 is overlapped;
    // delayed is exactly the contiguous range 40-52.
    static DispatchClass classify(uint8_t r);
    // SVC 51 is delayed, but reads are regarded as immediate when the disk
    // cache is active and the data is found in it.
    static DispatchClass classifyRequest(uint8_t r, bool diskCacheHit);
    // Inline parameter counts.  SVC is 3 to 6 bytes; without this the
    // instruction stream desynchronises.
    static int inlineParameters(uint8_t r);
    static int instructionLength(uint8_t r) { return 3 + inlineParameters(r); }
};

}  // namespace sim36::processors::controlstorage
