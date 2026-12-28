// Milestone 2 scaffolding: a part that is not written yet says so when it is
// reached.  Removed once every part is in.
#pragma once

#include <stdexcept>
#include <string>

namespace sim36::processors::microcode {
[[noreturn]] inline void notYet(const char* what)
{
    throw std::logic_error(std::string("microcode CSP: ") + what + " is not written yet");
}
}  // namespace sim36::processors::microcode
