// The microcode CSP's state and history as text, for `show csp` and the
// panic dump.
#pragma once

#include <cstddef>
#include <string>

#include "Processors/Microcode/MicrocodeControlProcessor.h"

namespace sim36::monitor::cspreport {

// `show csp[:<address>]`: the status line, the running level's registers
// and conditions, the LSRs, the interrupt requests and enables, the error
// and control bytes, and what each card on the channel holds.
std::string state(processors::microcode::MicrocodeControlProcessor& mc,
                  const processors::microcode::CspProcessorView& cp, const std::string& model);

// The rows of `show csp[:<address>] history`: the last `count` recorded
// instructions, oldest first, disassembled.  Empty with nothing recorded.
std::string historyRows(const processors::microcode::CspProcessorView& cp, std::size_t count);

}  // namespace sim36::monitor::cspreport
