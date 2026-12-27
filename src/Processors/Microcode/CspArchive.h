// One archive for both directions of a microcode CSP checkpoint: each part
// of the machine describes its state once, in a checkpoint(CspArchive&)
// method, and the same code writes it and reads it back.  The record is a
// private, versioned part of the SIM/36 checkpoint file (MachineSnapshot);
// it carries no meaning outside one build's own reader.
//
// Values are little-endian and fixed-width; containers carry their size.
// A plain struct takes part through a free checkpointOf(CspArchive&, T&)
// beside it; a class through its checkpoint(CspArchive&) member.
// section() writes a tag and checks it on the way back, so a reader that
// has drifted from its writer stops at the part that drifted, by name.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sim36::processors::microcode {

class CspArchive {
public:
    // A writer, empty.
    CspArchive() = default;
    // A reader over a record a writer produced.
    explicit CspArchive(std::vector<uint8_t> record) : bytes_(std::move(record)), loading_(true) {}

    bool loading() const { return loading_; }
    const std::vector<uint8_t>& bytes() const { return bytes_; }
    bool atEnd() const { return at_ == bytes_.size(); }

    // A named mark between parts.
    void section(const std::string& tag)
    {
        std::string seen = tag;
        io(seen);
        if (loading_ && seen != tag)
            throw std::runtime_error("microcode CSP checkpoint: expected part '" + tag + "', found '" + seen + "'");
    }

    template <typename T>
    void io(T& v)
    {
        if constexpr (std::is_same_v<T, bool>) {
            uint8_t b = v ? 1 : 0;
            raw(&b, 1);
            if (loading_) {
                if (b > 1) fail("a flag that is neither 0 nor 1");
                v = b != 0;
            }
        } else if constexpr (std::is_enum_v<T>) {
            auto u = static_cast<std::underlying_type_t<T>>(v);
            io(u);
            v = static_cast<T>(u);
        } else if constexpr (std::is_integral_v<T> || std::is_floating_point_v<T>) {
            uint8_t b[sizeof(T)];
            if (!loading_) {
                std::memcpy(b, &v, sizeof(T));   // host order: the record never leaves its build
                raw(b, sizeof(T));
            } else {
                raw(b, sizeof(T));
                std::memcpy(&v, b, sizeof(T));
            }
        } else {
            checkpointOf(*this, v);   // a plain struct's own overload, found by argument
        }
    }

    void io(std::string& s)
    {
        uint64_t n = s.size();
        io(n);
        if (loading_) {
            need(n);
            s.assign(reinterpret_cast<const char*>(bytes_.data() + at_), static_cast<std::size_t>(n));
            at_ += static_cast<std::size_t>(n);
        } else {
            bytes_.insert(bytes_.end(), s.begin(), s.end());
        }
    }

    void io(std::vector<uint8_t>& v)
    {
        uint64_t n = v.size();
        io(n);
        if (loading_) {
            need(n);
            v.assign(bytes_.begin() + static_cast<std::ptrdiff_t>(at_),
                     bytes_.begin() + static_cast<std::ptrdiff_t>(at_ + n));
            at_ += static_cast<std::size_t>(n);
        } else {
            bytes_.insert(bytes_.end(), v.begin(), v.end());
        }
    }

    void io(std::vector<bool>& v)
    {
        uint64_t n = v.size();
        io(n);
        if (loading_) {
            need(n);
            v.assign(static_cast<std::size_t>(n), false);
        }
        for (std::size_t i = 0; i < v.size(); ++i) {
            bool b = v[i];
            io(b);
            v[i] = b;
        }
    }

    template <typename T>
    void io(std::vector<T>& v)
    {
        uint64_t n = v.size();
        io(n);
        if (loading_) {
            need(n);   // at least a byte an element
            v.assign(static_cast<std::size_t>(n), T{});
        }
        for (T& e : v) io(e);
    }

    // A fixed-size array: the size is checked, not stored by the caller.
    template <typename T, std::size_t N>
    void io(std::array<T, N>& v)
    {
        uint64_t n = N;
        io(n);
        if (loading_ && n != N) fail("an array of " + std::to_string(n) + " where " + std::to_string(N) + " belong");
        for (T& e : v) io(e);
    }

    template <typename T, std::size_t N>
    void io(T (&v)[N])
    {
        for (T& e : v) io(e);
    }

    template <typename T>
    void io(std::deque<T>& v)
    {
        uint64_t n = v.size();
        io(n);
        if (loading_) {
            need(n);
            v.assign(static_cast<std::size_t>(n), T{});
        }
        for (T& e : v) io(e);
    }

    template <typename A, typename B>
    void io(std::pair<A, B>& p)
    {
        io(p.first);
        io(p.second);
    }

    template <typename K, typename V, typename C>
    void io(std::map<K, V, C>& m)
    {
        ioMap(m);
    }

    template <typename K, typename V, typename H, typename E>
    void io(std::unordered_map<K, V, H, E>& m)
    {
        // Written in key order, so a record does not depend on hashing.
        if (!loading_) {
            std::map<K, V> ordered(m.begin(), m.end());
            ioMap(ordered);
        } else {
            std::map<K, V> ordered;
            ioMap(ordered);
            m.clear();
            m.insert(ordered.begin(), ordered.end());
        }
    }

    template <typename K, typename C>
    void io(std::set<K, C>& s)
    {
        uint64_t n = s.size();
        io(n);
        if (loading_) {
            need(n);
            s.clear();
            for (uint64_t i = 0; i < n; ++i) {
                K k{};
                io(k);
                s.insert(k);
            }
        } else {
            for (K k : s) io(k);
        }
    }

    // A value that must be what this machine already has (a size, a model):
    // written, and on the way back compared.
    template <typename T>
    void expect(T value, const std::string& what)
    {
        T seen = value;
        io(seen);
        if (loading_ && seen != value)
            fail(what + " differs from this machine's (" + text(seen) + " saved, " + text(value) + " here)");
    }

    [[noreturn]] void fail(const std::string& what) const
    {
        throw std::runtime_error("microcode CSP checkpoint: " + what);
    }

private:
    template <typename T>
    static std::string text(T v)
    {
        if constexpr (std::is_enum_v<T>)
            return std::to_string(static_cast<long long>(v));
        else if constexpr (std::is_same_v<T, bool>)
            return v ? "yes" : "no";
        else
            return std::to_string(v);
    }

    template <typename M>
    void ioMap(M& m)
    {
        uint64_t n = m.size();
        io(n);
        if (loading_) {
            need(n);
            m.clear();
            for (uint64_t i = 0; i < n; ++i) {
                typename M::key_type k{};
                io(k);
                io(m[k]);
            }
        } else {
            for (auto& kv : m) {
                auto k = kv.first;
                io(k);
                io(kv.second);
            }
        }
    }

    void need(uint64_t n) const
    {
        if (n > bytes_.size() - at_) fail("the record ends early");
    }

    void raw(uint8_t* p, std::size_t n)
    {
        if (loading_) {
            need(n);
            std::memcpy(p, bytes_.data() + at_, n);
            at_ += n;
        } else {
            bytes_.insert(bytes_.end(), p, p + n);
        }
    }

    std::vector<uint8_t> bytes_;
    std::size_t at_ = 0;
    bool loading_ = false;
};

}  // namespace sim36::processors::microcode
