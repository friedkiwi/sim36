#include "Processors/Microcode/CspFamily.h"

#include <stdexcept>

namespace sim36::processors::microcode {

namespace {

// The 5362 (06 section 2): the P3 convention (M-02), its own IPL ROS, the
// control panel as service processor, the pre-Stage 3 MSP card.
CspFamily family5362()
{
    CspFamily f;
    f.model = "5362";
    f.convention = CspConvention::P3;
    f.firmwareModel = "5362";
    // The 536x basic assurance test fills and tests all 64K words of control
    // storage (B-08, P-38): installed control storage is the full 64K.
    f.installedControlStoreWords = 0x10000;
    // An I/O to an absent device with checks enabled is a machine check with
    // no PEB bit on the 536x; CEB 40 says why (I-70, M-08).
    f.absentDevicePeb = 0x00;
    f.mspGeneration = MspCardGeneration::PreStage3;
    f.service = CspServiceKind::Panel;
    // The channel's bus state as the 536x BAT expects it: data bus 0000, tag
    // bus and ARS 0034 (M-09, PARKED: assumed, not measured).
    f.channelBusData = 0x0000;
    f.channelBusTag = 0x0034;
    // No immediate parity check on a sense in even parity mode, and none on
    // an I/O load (M-07).
    f.evenParitySensePeb = 0x00;
    f.evenParityLoadCheck = false;
    return f;
}

}  // namespace

CspFamily CspFamily::forModel(const std::string& model)
{
    if (model == "5362") return family5362();
    throw std::invalid_argument("the microcode CSP does not support machine model " + model);
}

bool CspFamily::supportsModel(const std::string& model) { return model == "5362"; }

}  // namespace sim36::processors::microcode
