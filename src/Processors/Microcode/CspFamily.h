// The family switch of the microcode control storage processor (CSP): every
// place where the CSP models differ, as one value object handed to the core
// and the attachments.  Nothing else in Processors/Microcode tests a model
// name.
//
// One instruction set, two conventions: the pre-Stage 3 families (5360
// before Stage 3, 5362, 5363, 5364) follow the "P3" rules; the 5360 Stage 3
// follows the "S3" rules (a register file of level blocks, timer and level 5
// controls as processor loads instead of channel commands).  The research
// notes' family table lists the differences this object carries.
#pragma once

#include <cstdint>
#include <string>

#include "Processors/MspHardwareControl.h"

namespace sim36::processors::microcode {

enum class CspConvention : uint8_t {
    P3,   // 5360 before Stage 3, 5362, 5363, 5364
    S3,   // 5360 Stage 3
};

struct CspFamily {
    std::string model;                    // the machine model, "5362"
    CspConvention convention = CspConvention::P3;
    // The model key of the IPL ROS in the firmware table ("5362").
    std::string firmwareModel;
    // Installed control storage, in 16-bit words.  An access at or beyond it
    // is a processor check (PEB 08).
    uint32_t installedControlStoreWords = 0x10000;
    // The PEB bits an I/O to an absent device sets with checks enabled:
    // 02 (channel check) on the 5360, none on the 536x.  The channel error
    // byte gets 40 either way.
    uint8_t absentDevicePeb = 0x00;
    // The MSP card the family carries.
    MspCardGeneration mspGeneration = MspCardGeneration::PreStage3;

    // The family of a model the microcode CSP supports; throws
    // std::invalid_argument for any other.
    static CspFamily forModel(const std::string& model);
    static bool supportsModel(const std::string& model);
};

}  // namespace sim36::processors::microcode
