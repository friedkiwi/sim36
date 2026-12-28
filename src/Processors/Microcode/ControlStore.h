// Control storage: up to 64K 16-bit words, of which the family installs a
// part.  Unused storage reads BEA3 (processor check halt), the fill IBM's
// code relies on to report a wild branch.  A word stored with bad parity
// stays bad and checks when it is read.
#pragma once

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class ControlStore {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    static constexpr uint16_t kFill = 0xBEA3;

    explicit ControlStore(uint32_t installedWords);

    uint32_t installedWords() const { return installed_; }
    bool installed(uint32_t word) const { return word < installed_; }

    // Word access.  The caller checks installed() first: an access beyond
    // the installed size is a processor check, which is the core's to raise.
    uint16_t word(uint32_t address) const { return words_[address & 0xFFFF]; }
    void setWord(uint32_t address, uint16_t value, bool badParity = false);
    bool badParity(uint32_t address) const { return badParity_[address & 0xFFFF] != 0; }

    // Byte access by 17-bit byte address (the BAR is bit 16): word
    // address >> 1, the high byte at the even address.
    uint8_t byte(uint32_t byteAddress) const;
    void setByte(uint32_t byteAddress, uint8_t value);

    // Fill everything with BEA3 and clear the parity marks.
    void clear();
    // Copy a block of words in, with good parity (the IPL ROS at power-on,
    // the monitor's poke and loadfile).  Not a store: no watch sees it.
    void load(uint16_t at, const std::vector<uint16_t>& words);

    // ---- the monitor's watchpoints (`watch cs`) ---------------------------
    // A store into a watched word (setWord, setByte) is handed to the hook
    // with the word's address and its value before and after.  With no
    // watch set a store costs one empty check.
    using WatchHook = std::function<void(uint16_t address, uint16_t before, uint16_t after)>;
    void setWatchHook(WatchHook hook) { watchHook_ = std::move(hook); }
    // Watch words first..last, both inclusive.
    void addWatch(uint16_t first, uint16_t last) { watches_.emplace_back(first, last); }
    void clearWatches() { watches_.clear(); }
    const std::vector<std::pair<uint16_t, uint16_t>>& watches() const { return watches_; }

private:
    void noteStore(uint32_t address, uint16_t after);

    uint32_t installed_;
    std::vector<uint16_t> words_;
    std::vector<uint8_t> badParity_;
    std::vector<std::pair<uint16_t, uint16_t>> watches_;
    WatchHook watchHook_;
};

}  // namespace sim36::processors::microcode
