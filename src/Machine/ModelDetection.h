#pragma once

// Choosing the machine model from the media when the operator has not set
// one.  No single model serves every SSP release: SSP 5.1 refuses anything
// but a 5363 or 5364, R3 and R4 only ask for microcode we hold as a 5360 or
// 5362, and SSP 7.5 wants an Advanced/36.  A real machine never faces the
// question, because its identity comes from the CE's customization of that
// machine, which is what the disk's unit definition table records.
//
// Detection runs when `ipl` constructs the machine, from what is attached
// then, in this order:
//   1. an explicit `set machine model` (never overridden);
//   2. an IBM-written UDT system entry on the disk: its customize[0];
//   3. on a diskette IPL, the IPL diskette's program product: 5727-SS1
//      (the 8-inch SSP) is a 5360, 5727-SS6 (the 5.25-inch SSP) a 5364;
//   4. the UDT SIM/36 wrote on the disk at its last IPL: its customize[0]
//      is the model that IPL chose, as the CE's customization is on a real
//      machine;
//   5. the CSP type's default: advanced36, or 5362 on the microcode CSP.
// A model the CSP type does not run gives way to that default too.
// The diskette outranks SIM/36's own table so that installing a release
// over a disk another release used is judged by the release being
// installed.

#include <cstdint>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"

namespace sim36::machine {

struct ModelDetection {
    std::string model;
    configuration::ModelOrigin origin = configuration::ModelOrigin::Default;
    std::string evidence;
};

// What the unit definition table's persisted prefix says.  `found` is false
// when it does not begin with a system entry carrying an identity some model
// presents (a blank disk, a mirror not written yet, the unassigned 8A).
struct UdtIdentity {
    bool found = false;
    bool emulatorWritten = false;
    uint8_t identity = 0;
    std::string model;
};
UdtIdentity identifyUnitDefinitionTable(const std::vector<uint8_t>& udt);

// The model for an IPL diskette's VOL1 owner identifier, or empty.  IBM
// writes the program-product number there: "5727SS15190V01" (R5.1),
// "5727SS1R3VOL01" (R3), "SS1R1M0VOL1" (R1, without the 5727 prefix),
// "5727SS65190V01" (SSP 5.1 for the 5363 and 5364).
std::string modelForIplDisketteOwner(const std::string& owner);

// Apply the order above to a definition.  Reads the volume and the
// diskette read-only and never fails: media that cannot be read is simply
// no evidence, and the machine's own attach reports the fault.
ModelDetection detectMachineModel(const configuration::EmulatorConfig& cfg);

}  // namespace sim36::machine
