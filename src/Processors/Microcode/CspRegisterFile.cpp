#include "Processors/Microcode/CspRegisterFile.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

CspRegisterFile::CspRegisterFile(CspState& state, const CspFamily& family) : s_(state)
{
    // The Stage 3 register file (P-12..P-17) keeps a block per level and
    // mirrors it in control storage; it comes with the 5360 Stage 3 family.
    if (family.convention != CspConvention::P3) notYet("the Stage 3 register file");
}

}  // namespace sim36::processors::microcode
