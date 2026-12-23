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

enum class CspServiceKind : uint8_t {
    Panel,   // 5360, 5362, 5363: the control panel answers directly
    Pc,      // 5364: the PC stops the CSP and emulates the instruction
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
    // What answers the panel functions (06 section 3 "service"): the control
    // panel, or on the 5364 the PC, where they are stop-and-emulate (P-43).
    CspServiceKind service = CspServiceKind::Panel;
    // The channel's bus state as IOCS 4 (data bus out and in) and IOCS 5
    // (tag bus in and ARS) sense it, 16 bits each (M-09, PARKED: assumed
    // per family).
    uint16_t channelBusData = 0x0000;
    uint16_t channelBusTag = 0x0000;
    // A byte sensed from the channel in forced even parity mode: the PEB
    // bits the sense itself raises at once (M-07): none on the 536x, 80 on
    // the 5360 before Stage 3, 50 on Stage 3.  The byte keeps bad parity
    // either way.
    uint8_t evenParitySensePeb = 0x00;
    // Whether an I/O load or I/O control load sent in forced even parity
    // mode is a channel check (CEB 04, PEB 02): the 5360 before Stage 3.
    bool evenParityLoadCheck = false;

    // The family of a model the microcode CSP supports; throws
    // std::invalid_argument for any other.
    static CspFamily forModel(const std::string& model);
    static bool supportsModel(const std::string& model);
};

}  // namespace sim36::processors::microcode
