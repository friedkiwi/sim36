#include "Processors/Microcode/Bootstrap.h"

namespace sim36::processors::microcode {

void Bootstrap::powerOn(ControlStore& cs, const CspFamily&, const firmware::RosLoad& ros)
{
    cs.clear();
    cs.load(ros.loadAddress, ros.words);
}

}  // namespace sim36::processors::microcode
