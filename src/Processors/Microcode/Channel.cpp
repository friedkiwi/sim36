#include "Processors/Microcode/Channel.h"

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

Channel::Channel(CspState& state, const CspFamily& family) : s_(state), family_(family) {}

void Channel::ioLoad(uint8_t, uint8_t, uint8_t) { notYet("the channel"); }
uint8_t Channel::ioSense(uint8_t, uint8_t) { notYet("the channel"); }
void Channel::ioControlLoad(uint8_t, uint8_t, uint8_t) { notYet("the channel"); }
uint8_t Channel::ioControlSense(uint8_t, uint8_t) { notYet("the channel"); }
uint8_t Channel::senseInterruptLevelStatus(uint8_t) { notYet("the channel"); }
bool Channel::ioCondition(uint8_t, uint8_t) { notYet("the channel"); }
void Channel::ioStorage(uint8_t, uint8_t, bool, uint8_t&) { notYet("the channel"); }
void Channel::attach(std::unique_ptr<CspAttachment> card) { cards_.push_back(std::move(card)); }
CspAttachment* Channel::find(uint8_t device)
{
    for (auto& c : cards_)
        if (c->answers(device)) return c.get();
    return nullptr;
}
void Channel::absent(uint8_t) { notYet("the channel"); }

}  // namespace sim36::processors::microcode
