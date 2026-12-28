// TWX1: twinax messages over a byte stream.  The records only, no sockets.
//
//   both ways, once         "TWX1\n"
//   controller -> stations  'M', frame count (2 bytes, big-endian), then an
//                           address and a data byte for each frame
//   stations -> controller  'R', the same layout; no frames: no answer
//
// The two sides alternate strictly: every M gets exactly one R.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Host/TwinaxCable.h"

namespace sim36::host::twx1 {

constexpr char kGreeting[] = "TWX1\n";
constexpr std::size_t kGreetingLength = sizeof(kGreeting) - 1;
constexpr uint8_t kMessage = 'M';
constexpr uint8_t kAnswer = 'R';
// The port terminals take when they are given none.
constexpr int kDefaultPort = 5251;

std::vector<uint8_t> encode(uint8_t type, const std::vector<TwinaxFrame>& frames);

// Takes one direction's bytes as they arrive and gives back whole records.
class Decoder {
public:
    enum class Result { Incomplete, Record, Bad };

    // `type`: the record this direction carries.
    explicit Decoder(uint8_t type) : type_(type) {}

    void feed(const uint8_t* data, std::size_t length) { buffer_.insert(buffer_.end(), data, data + length); }
    // The next record.  `Bad`: `error()` says what is wrong, and the stream
    // cannot be read on.
    Result next(std::vector<TwinaxFrame>& frames);
    bool greeted() const { return greeted_; }
    // Nothing is waiting to be decoded.
    bool empty() const { return buffer_.empty(); }
    const std::string& error() const { return error_; }

private:
    Result bad(const char* why);

    uint8_t type_;
    std::vector<uint8_t> buffer_;
    bool greeted_ = false;
    std::string error_;
};

}  // namespace sim36::host::twx1
