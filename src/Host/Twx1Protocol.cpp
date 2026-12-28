#include "Host/Twx1Protocol.h"

#include <algorithm>

namespace sim36::host::twx1 {

std::vector<uint8_t> encode(uint8_t type, const std::vector<TwinaxFrame>& frames)
{
    std::vector<uint8_t> record{type, static_cast<uint8_t>(frames.size() >> 8), static_cast<uint8_t>(frames.size())};
    record.reserve(record.size() + 2 * frames.size());
    for (const TwinaxFrame& f : frames) {
        record.push_back(f.address);
        record.push_back(f.data);
    }
    return record;
}

Decoder::Result Decoder::bad(const char* why)
{
    error_ = why;
    return Result::Bad;
}

Decoder::Result Decoder::next(std::vector<TwinaxFrame>& frames)
{
    constexpr std::size_t kHeader = 3;
    if (!error_.empty()) return Result::Bad;
    if (!greeted_) {
        // A wrong byte is known at once; the rest need not arrive.
        const std::size_t have = std::min(buffer_.size(), kGreetingLength);
        if (!std::equal(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(have), kGreeting,
                        [](uint8_t a, char b) { return a == static_cast<uint8_t>(b); }))
            return bad("not a TWX1 client");
        if (have < kGreetingLength) return Result::Incomplete;
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(kGreetingLength));
        greeted_ = true;
    }
    if (buffer_.empty()) return Result::Incomplete;
    if (buffer_[0] != type_) return bad("unexpected record type");
    if (buffer_.size() < kHeader) return Result::Incomplete;
    const std::size_t count = static_cast<std::size_t>(buffer_[1]) << 8 | buffer_[2];
    if (count > TwinaxCable::kMaxFrames || (type_ == kMessage && count == 0)) return bad("bad frame count");
    const std::size_t length = kHeader + 2 * count;
    if (buffer_.size() < length) return Result::Incomplete;
    frames.clear();
    for (std::size_t at = kHeader; at < length; at += 2)
        frames.push_back(TwinaxFrame{buffer_[at + 1], static_cast<uint8_t>(buffer_[at] & 7)});
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(length));
    return Result::Record;
}

}  // namespace sim36::host::twx1
