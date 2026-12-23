#include "Processors/Microcode/ControlStore.h"

#include <algorithm>

namespace sim36::processors::microcode {

ControlStore::ControlStore(uint32_t installedWords)
    : installed_(installedWords > 0x10000 ? 0x10000 : installedWords), words_(0x10000, kFill), badParity_(0x10000, 0)
{
}

void ControlStore::setWord(uint32_t address, uint16_t value, bool badParity)
{
    if (!watches_.empty()) noteStore(address, value);
    words_[address & 0xFFFF] = value;
    badParity_[address & 0xFFFF] = badParity ? 1 : 0;
}

uint8_t ControlStore::byte(uint32_t byteAddress) const
{
    const uint16_t w = words_[(byteAddress >> 1) & 0xFFFF];
    return (byteAddress & 1) ? static_cast<uint8_t>(w & 0xFF) : static_cast<uint8_t>(w >> 8);
}

void ControlStore::setByte(uint32_t byteAddress, uint8_t value)
{
    uint16_t& w = words_[(byteAddress >> 1) & 0xFFFF];
    const uint16_t after = (byteAddress & 1) ? static_cast<uint16_t>((w & 0xFF00) | value)
                                             : static_cast<uint16_t>((w & 0x00FF) | (value << 8));
    if (!watches_.empty()) noteStore(byteAddress >> 1, after);
    w = after;
}

void ControlStore::noteStore(uint32_t address, uint16_t after)
{
    const auto word = static_cast<uint16_t>(address & 0xFFFF);
    if (!watchHook_) return;
    for (const auto& w : watches_)
        if (word >= w.first && word <= w.second) {
            watchHook_(word, words_[word], after);
            return;
        }
}

void ControlStore::clear()
{
    std::fill(words_.begin(), words_.end(), kFill);
    std::fill(badParity_.begin(), badParity_.end(), 0);
}

void ControlStore::load(uint16_t at, const std::vector<uint16_t>& words)
{
    for (size_t i = 0; i < words.size(); ++i) {
        const auto address = static_cast<uint16_t>(at + i);
        words_[address] = words[i];
        badParity_[address] = 0;
    }
}

}  // namespace sim36::processors::microcode
