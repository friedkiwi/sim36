// Numeric monitor arguments.  Every refusal names the argument and the range
// it accepts, in the form the INI loader uses:
//   <what> '<text>' is not a hexadecimal number from 0 to FFFF
//   <what> '<text>' is not a decimal number from 1 to 2147483647
#pragma once

#include <string>

namespace sim36::monitor {

// Hexadecimal with an optional 0x prefix, from 0 to `max`.  Throws
// MonitorError otherwise.
long long parseHexArgument(const std::string& text, const std::string& what, long long max = 0x7FFFFFFF);

// Decimal with an optional sign, from `min` to `max` (min > LLONG_MIN).
// Throws MonitorError otherwise.
long long parseDecimalArgument(const std::string& text, const std::string& what, long long min = -2147483648LL,
                               long long max = 2147483647LL);

// The int-sized forms most commands want.
inline int hexArgument(const std::string& text, const std::string& what, long long max = 0x7FFFFFFF)
{
    return static_cast<int>(parseHexArgument(text, what, max));
}
inline int intArgument(const std::string& text, const std::string& what, long long min = -2147483648LL,
                       long long max = 2147483647LL)
{
    return static_cast<int>(parseDecimalArgument(text, what, min, max));
}

}  // namespace sim36::monitor
