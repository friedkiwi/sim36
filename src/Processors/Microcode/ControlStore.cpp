#include "Processors/Microcode/ControlStore.h"

#include <algorithm>

namespace sim36::processors::microcode {

ControlStore::ControlStore(uint32_t installedWords)
    : installed_(installedWords > 0x10000 ? 0x10000 : installedWords)
{
}

void ControlStore::setWord(uint32_t address, uint16_t value, bool badParity)
{
    if (!watches_.empty()) noteStore(address, value);
    words_.set(address, value, badParity);
}

uint8_t ControlStore::byte(uint32_t byteAddress) const
{
    const uint16_t w = word(byteAddress >> 1);
    return (byteAddress & 1) ? static_cast<uint8_t>(w & 0xFF) : static_cast<uint8_t>(w >> 8);
}

void ControlStore::setByte(uint32_t byteAddress, uint8_t value)
{
    const uint32_t address = (byteAddress >> 1) & 0xFFFF;
    const bool high = (byteAddress & 1) == 0;
    if (!watches_.empty()) noteStore(address, Words::merged(word(address), high, value));
    words_.setByte(address, high, value);
}

void ControlStore::noteStore(uint32_t address, uint16_t after)
{
    const auto word = static_cast<uint16_t>(address & 0xFFFF);
    if (!watchHook_) return;
    for (const auto& w : watches_)
        if (word >= w.first && word <= w.second) {
            watchHook_(word, words_.word(word), after);
            return;
        }
}

void ControlStore::Words::fill(uint16_t value)
{
    if (listener != nullptr) listener->replacing();
    std::fill(words_.begin(), words_.end(), value);
    std::fill(badParity_.begin(), badParity_.end(), uint8_t{0});
}

void ControlStore::clear() { words_.fill(kFill); }

void ControlStore::load(uint16_t at, const std::vector<uint16_t>& words)
{
    for (size_t i = 0; i < words.size(); ++i) words_.set(static_cast<uint32_t>(at + i), words[i], false);
}

}  // namespace sim36::processors::microcode
