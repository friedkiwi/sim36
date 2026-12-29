// A twinax cable whose stations are somewhere else: what a work station
// controller, IBM's or our own, drives when a bus is not modelled here.
//
// The controller sends a message (one transmission) and gets back the frames
// of whichever station answered, or none.  A cable with nothing plugged into
// it answers nothing.  What is on the cable, and at which addresses, only
// the exchange itself tells.
#pragma once

#include <cstdint>
#include <vector>

namespace sim36::host {

// One frame on the cable: eight data bits and a three-bit address, 0-6 a
// station, 7 the mark on the last frame of a message.
struct TwinaxFrame {
    uint8_t data = 0;
    uint8_t address = 0;

    friend bool operator==(const TwinaxFrame& a, const TwinaxFrame& b)
    {
        return a.data == b.data && a.address == b.address;
    }
};

class TwinaxCable {
public:
    static constexpr uint8_t kEndOfMessage = 7;
    // The most frames one message carries.
    static constexpr std::size_t kMaxFrames = 8192;

    virtual ~TwinaxCable() = default;

    // Something is plugged in.  It may still answer nothing.
    virtual bool connected() const = 0;
    // One message to the cable, and the answer.  Blocks until the answer
    // is in, for at most the cable's answer time-out.  One caller at a time.
    virtual std::vector<TwinaxFrame> exchange(const std::vector<TwinaxFrame>& message) = 0;

    // The guest's time of the next message, in tenths of a nanosecond.  May
    // block until that time has come on the host's clock.
    virtual void lineTime(uint64_t now) { (void)now; }

    // A message as its frames: the first carries the station's address, and
    // the last, when there is more than one, the end-of-message mark.
    static std::vector<TwinaxFrame> message(uint8_t address, const std::vector<uint8_t>& bytes)
    {
        std::vector<TwinaxFrame> frames;
        frames.reserve(bytes.size());
        for (const uint8_t b : bytes) frames.push_back(TwinaxFrame{b, address});
        if (frames.size() > 1) frames.back().address = kEndOfMessage;
        return frames;
    }
};

}  // namespace sim36::host
