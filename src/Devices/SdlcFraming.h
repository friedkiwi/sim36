// SDLC on the wire, a bit at a time: flags, zero insertion, the frame check
// and NRZI, for the far end of an emulated line.  The line card has its own
// transmitter and receiver (Processors/Microcode/Attachments/LineCard), which
// report what these two only act on; both share the frame check.
//
// A frame here is its address, control and information bytes, without the
// frame check.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace sim36::devices {

// A flag, as the line carries it.
inline constexpr uint8_t kSdlcFlagBits[] = {0, 1, 1, 1, 1, 1, 1, 0};

// The frame check sequence, CRC-16/X.25: sent low byte first.
class SdlcFrameCheck {
public:
    void add(uint8_t byte)
    {
        crc_ ^= byte;
        for (int i = 0; i < 8; i++) crc_ = static_cast<uint16_t>((crc_ & 1) != 0 ? (crc_ >> 1) ^ 0x8408 : crc_ >> 1);
    }
    uint16_t value() const { return static_cast<uint16_t>(crc_ ^ 0xFFFF); }
    void reset() { crc_ = 0xFFFF; }
    // Whether the bytes end in their own frame check.
    static bool good(const std::vector<uint8_t>& frameWithCheck);

    template <typename Archive>
    void checkpoint(Archive& a)
    {
        a.io(crc_);
    }

private:
    uint16_t crc_ = 0xFFFF;
};

// Frames to line bits.  Idle is continuous ones.
class SdlcEncoder {
public:
    // Queue a frame, after `gap` bits of idle.  `badCheck` sends a wrong
    // frame check.
    void send(const std::vector<uint8_t>& frame, int gap, bool badCheck = false);
    // Queue flags alone: between the frames of one transmission.
    void sendFlags(int count);
    bool busy() const { return !bits_.empty(); }
    void clear();
    // The next line bit.
    bool next(bool nrzi);

    template <typename Archive>
    void checkpoint(Archive& a)
    {
        a.io(bits_);
        a.io(level_);
    }

private:
    std::deque<uint8_t> bits_;   // before NRZI
    bool level_ = true;
};

// Line bits to frames.
class SdlcDecoder {
public:
    struct Frame {
        std::vector<uint8_t> bytes;   // without the frame check
        bool good = false;            // the frame check matched, whole bytes only
    };
    // Take a line bit.  True when it ended a frame of at least an address, a
    // control byte and a frame check; `out` is that frame.
    bool take(bool bit, bool nrzi, Frame& out);
    void clear();

    template <typename Archive>
    void checkpoint(Archive& a)
    {
        a.io(level_);
        a.io(ones_);
        a.io(inFrame_);
        a.io(bits_);
    }

private:
    // Longest frame held: the information field a station can send, and more.
    static constexpr std::size_t kMaxBits = 8 * 20000;

    bool level_ = true;
    int ones_ = 0;
    bool inFrame_ = false;
    std::vector<uint8_t> bits_;
};

}  // namespace sim36::devices
