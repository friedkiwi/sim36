// SHA-256 (FIPS 180-4), self-contained.
//
// The autoinstall downloads are pinned by SHA-256.  libcurl brings OpenSSL
// on Linux and macOS but uses Schannel on Windows, so no hash library is
// common to the three hosts; this is the small portable implementation
// instead.  It is used to verify media, never for anything secret.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace sim36::install {

class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t length);
    void update(const std::string& text) { update(text.data(), text.size()); }
    // The digest; the object is spent afterwards (call reset() to reuse it).
    std::array<uint8_t, 32> finish();
    // The digest as 64 lower-case hexadecimal digits.
    std::string finishHex();
    void reset();

    static std::string hex(const std::string& text);
    // Hash a whole file.  Throws std::runtime_error when it cannot be read.
    static std::string fileHex(const std::string& path);

private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buffer_[64];
    std::size_t used_ = 0;
    uint64_t total_ = 0;
};

}  // namespace sim36::install
