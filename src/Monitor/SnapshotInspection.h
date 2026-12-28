// `show snapshot` and `dump snapshot`: what a checkpoint file holds, read from the
// file without restoring it.  docs/hardware-csp.md section 10.2.
#pragma once

#include <string>
#include <vector>

#include "Processors/Microcode/CspFamily.h"
#include "Processors/Microcode/CspState.h"

namespace sim36::monitor::snapshotview {

// show snapshot <file>
//   the version, each section and its size (marking the media sections
//   `extract snapshot` can write out), the machine the definition
//   describes, and for a constructed machine where it stood.
// dump snapshot <file> [cs[:<address>]] <address> [length]
//   main storage, or control storage (the CSP's, or a controller
//   processor's), in the format `dump` and `dump cs` use.
// show snapshot <file> csp[:<address>]|cpu|disk
//   the CSP's or a controller processor's registers as `show csp` shows
//   them, or the MSP's registers.
// Returns the text; throws MonitorError on a bad file or argument.
std::string command(const std::vector<std::string>& a);

// The register part of `show csp`, shared with the live monitor: the
// running level's registers and conditions, each level's MAR and MAB, the
// LSRs, the requests and enables, the error and control bytes.
std::string cspRegisters(processors::microcode::CspState& state, const processors::microcode::CspFamily& family);

}  // namespace sim36::monitor::snapshotview
