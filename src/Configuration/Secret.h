// A credential held in memory.  It has no formatter, no stream operator and
// no implicit conversion: the only way to the characters is reveal(), which
// the code that puts the credential on the wire calls, and nothing else
// should.  Configuration renderers, snapshots and panic dumps describe the
// SOURCE of a credential, never this value.
#pragma once

#include <string>

namespace sim36::configuration {

class Secret {
public:
    Secret() = default;
    explicit Secret(std::string value) : value_(std::move(value)) {}
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;
    ~Secret()
    {
        // Best effort: overwrite before the allocation is released.
        volatile char* p = value_.empty() ? nullptr : &value_[0];
        for (std::size_t i = 0; p != nullptr && i < value_.size(); ++i) p[i] = 0;
    }

    bool empty() const { return value_.empty(); }
    const std::string& reveal() const { return value_; }

private:
    std::string value_;
};

}  // namespace sim36::configuration
