#include "Devices/SdlcFraming.h"

namespace sim36::devices {

bool SdlcFrameCheck::good(const std::vector<uint8_t>& f)
{
    if (f.size() < 2) return false;
    SdlcFrameCheck check;
    for (std::size_t i = 0; i + 2 < f.size(); i++) check.add(f[i]);
    return check.value() == (f[f.size() - 2] | (f[f.size() - 1] << 8));
}

void SdlcEncoder::sendFlags(int count)
{
    for (int i = 0; i < count; i++)
        for (const uint8_t b : kSdlcFlagBits) bits_.push_back(b);
}

void SdlcEncoder::send(const std::vector<uint8_t>& frame, int gap, bool badCheck)
{
    for (int i = 0; i < gap; i++) bits_.push_back(1);
    int ones = 0;
    auto byte = [&](uint8_t v) {
        for (int i = 0; i < 8; i++) {
            const auto b = static_cast<uint8_t>((v >> i) & 1);
            bits_.push_back(b);
            ones = b != 0 ? ones + 1 : 0;
            if (ones == 5) {
                bits_.push_back(0);
                ones = 0;
            }
        }
    };
    SdlcFrameCheck check;
    sendFlags(1);
    for (const uint8_t v : frame) {
        byte(v);
        check.add(v);
    }
    const auto fcs = static_cast<uint16_t>(check.value() ^ (badCheck ? 0x0100 : 0));
    byte(static_cast<uint8_t>(fcs & 0xFF));
    byte(static_cast<uint8_t>(fcs >> 8));
    sendFlags(1);
}

void SdlcEncoder::clear()
{
    bits_.clear();
}

bool SdlcEncoder::next(bool nrzi)
{
    bool bit = true;
    if (!bits_.empty()) {
        bit = bits_.front() != 0;
        bits_.pop_front();
    }
    if (!nrzi) return level_ = bit;
    if (!bit) level_ = !level_;
    return level_;
}

void SdlcDecoder::clear()
{
    level_ = true;
    ones_ = 0;
    inFrame_ = false;
    bits_.clear();
}

bool SdlcDecoder::take(bool line, bool nrzi, Frame& out)
{
    const bool bit = nrzi ? line == level_ : line;
    level_ = line;
    if (bit) {
        if (ones_ < 7) ones_++;
        if (ones_ == 7) {   // an abort, or an idle line
            inFrame_ = false;
            bits_.clear();
        } else if (inFrame_ && bits_.size() < kMaxBits) {
            bits_.push_back(1);
        }
        return false;
    }
    const int ones = ones_;
    ones_ = 0;
    if (ones == 5) return false;   // an inserted zero
    if (ones != 6) {
        if (inFrame_ && bits_.size() < kMaxBits) bits_.push_back(0);
        return false;
    }
    // A flag: its first zero and six ones are at the end of bits_.
    const std::size_t n = bits_.size() >= 7 ? bits_.size() - 7 : 0;
    bool ended = false;
    if (inFrame_ && n >= 32) {
        std::vector<uint8_t> bytes(n / 8, 0);
        for (std::size_t i = 0; i < bytes.size() * 8; i++)
            if (bits_[i] != 0) bytes[i / 8] = static_cast<uint8_t>(bytes[i / 8] | (1 << (i % 8)));
        out.good = n % 8 == 0 && SdlcFrameCheck::good(bytes);
        bytes.resize(bytes.size() - 2);
        out.bytes = std::move(bytes);
        ended = true;
    }
    inFrame_ = true;
    bits_.clear();
    return ended;
}

}  // namespace sim36::devices
