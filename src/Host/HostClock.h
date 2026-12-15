// Calendar conversions of the host clock.  The C library's re-entrant forms
// are spelled differently on each host (gmtime_r/localtime_r on POSIX,
// gmtime_s/localtime_s on Windows); this is the one place that knows.
#pragma once

#include <ctime>

namespace sim36::host {

class HostClock {
public:
    // The broken-down UTC time of `t`.
    static std::tm utc(std::time_t t);
    // The broken-down time of `t` in the host's local time zone.
    static std::tm local(std::time_t t);
};

}  // namespace sim36::host
