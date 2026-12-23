// Control storage: up to 64K 16-bit words, of which the family installs a
// part.  Unused storage reads BEA3 (processor check halt), the fill IBM's
// code relies on to report a wild branch.  A word stored with bad parity
// stays bad and checks when it is read.
#pragma once

#include <cstdint>
#include <vector>

namespace sim36::processors::microcode {

class ControlStore {
public:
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
    // Copy a block of words in (the IPL ROS at power-on).
    void load(uint16_t at, const std::vector<uint16_t>& words);

private:
    uint32_t installed_;
    std::vector<uint16_t> words_;
    std::vector<uint8_t> badParity_;
};

}  // namespace sim36::processors::microcode
