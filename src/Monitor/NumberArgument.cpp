#include "Monitor/NumberArgument.h"

#include <cctype>

#include <fmt/format.h>

#include "Monitor/SimulatorSession.h"

namespace sim36::monitor {

long long parseHexArgument(const std::string& text, const std::string& what, long long max)
{
    auto refuse = [&]() {
        return MonitorError(fmt::format("{} '{}' is not a hexadecimal number from 0 to {:X}", what, text, max));
    };
    std::string h = text;
    if (h.size() >= 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h = h.substr(2);
    if (h.empty()) throw refuse();
    long long v = 0;
    for (char c : h) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) throw refuse();
        const int d = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                                                                   : std::tolower(static_cast<unsigned char>(c)) - 'a' + 10;
        if (v > max / 16 || v * 16 > max - d) throw refuse();   // checked before the accumulator can overflow
        v = v * 16 + d;
    }
    return v;
}

long long parseDecimalArgument(const std::string& text, const std::string& what, long long min, long long max)
{
    auto refuse = [&]() {
        return MonitorError(fmt::format("{} '{}' is not a decimal number from {} to {}", what, text, min, max));
    };
    std::size_t i = (!text.empty() && (text[0] == '+' || text[0] == '-')) ? 1 : 0;
    if (i == text.size()) throw refuse();
    const bool negative = text[0] == '-';
    long long magnitude = 0;
    // The bound on the magnitude keeps the accumulator from overflowing.  A
    // minus sign on a range with no negative values admits only zero.
    const long long limit = negative ? (min >= 0 ? 0 : -(min + 1) + 1) : (max < 0 ? 0 : max);
    for (std::size_t k = i; k < text.size(); ++k) {
        if (!std::isdigit(static_cast<unsigned char>(text[k]))) throw refuse();
        const int d = text[k] - '0';
        if (magnitude > limit / 10 || magnitude * 10 > limit - d) throw refuse();
        magnitude = magnitude * 10 + d;
    }
    const long long v = negative ? -magnitude : magnitude;
    if (v < min || v > max) throw refuse();
    return v;
}

}  // namespace sim36::monitor
