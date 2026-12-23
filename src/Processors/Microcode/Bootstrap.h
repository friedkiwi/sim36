// Power-on of the microcode CSP: control storage cleared to BEA3, the
// family's IPL ROS loaded from the user's firmware file, the CSP reset to
// start at 0000.
#pragma once

#include <string>

#include "Firmware/FirmwareLocator.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspFamily.h"

namespace sim36::processors::microcode {

class Bootstrap {
public:
    // Clear control storage and load the ROS.  Throws FirmwareError when the
    // ROS is not available.
    static void powerOn(ControlStore& cs, const CspFamily& family, const firmware::RosLoad& ros);
};

}  // namespace sim36::processors::microcode
