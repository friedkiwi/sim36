#include "Machine/GuestClock.h"

#include <chrono>
#include <ctime>

namespace sim36::machine {

namespace {

constexpr long long kNanosecondsPerSecond = 1000000000LL;
constexpr long long kNanosecondsPerDay = 86400LL * kNanosecondsPerSecond;

long long floorDiv(long long a, long long b)
{
    long long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}

// Days since 1970-01-01 of a proleptic Gregorian date (H. Hinnant's
// days_from_civil).
long long daysFromCivil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2 ? 1 : 0;
    const long long era = floorDiv(y, 400);
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

void civilFromDays(long long z, long long& y, unsigned& m, unsigned& d)
{
    z += 719468;
    const long long era = floorDiv(z, 146097);
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<long long>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
}

}  // namespace

long long GuestClock::hostMonotonicNanoseconds()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

long long GuestClock::hostLocalNanoseconds()
{
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto seconds = time_point_cast<std::chrono::seconds>(now);
    long long sub = duration_cast<nanoseconds>(now - seconds).count();
    std::time_t t = system_clock::to_time_t(seconds);
    if (sub < 0) {
        sub += kNanosecondsPerSecond;
        t -= 1;
    }
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    Civil c;
    c.year = local.tm_year + 1900;
    c.month = local.tm_mon + 1;
    c.day = local.tm_mday;
    c.hour = local.tm_hour;
    c.minute = local.tm_min;
    c.second = local.tm_sec > 59 ? 59 : local.tm_sec;   // a leap second reads as :59
    return fromCivil(c) + sub;
}

GuestClock::GuestClock() : GuestClock(&GuestClock::hostMonotonicNanoseconds, &GuestClock::hostLocalNanoseconds) {}

GuestClock::GuestClock(Source monotonic, Source hostLocal)
    : monotonic_(std::move(monotonic)), hostLocal_(std::move(hostLocal))
{
    started_ = monotonic_();
    base_ = 0;
    epoch_ = hostLocal_() - machineNanoseconds();
}

long long GuestClock::machineNanoseconds() const { return base_ + (monotonic_() - started_); }

void GuestClock::setTimeOfDay(const Civil& when) { epoch_ = fromCivil(when) - machineNanoseconds(); }

GuestClock::Checkpoint GuestClock::capture() const
{
    Checkpoint c;
    c.machineNanoseconds = machineNanoseconds();
    c.epochNanoseconds = epoch_;
    return c;
}

void GuestClock::restore(const Checkpoint& saved)
{
    started_ = monotonic_();
    base_ = saved.machineNanoseconds;
    epoch_ = saved.epochNanoseconds;
}

long long GuestClock::fromCivil(const Civil& c)
{
    const long long days = daysFromCivil(c.year, static_cast<unsigned>(c.month), static_cast<unsigned>(c.day));
    const long long seconds = days * 86400LL + c.hour * 3600LL + c.minute * 60LL + c.second;
    return seconds * kNanosecondsPerSecond + c.millisecond * 1000000LL;
}

GuestClock::Civil GuestClock::toCivil(long long nanoseconds)
{
    const long long days = floorDiv(nanoseconds, kNanosecondsPerDay);
    long long inDay = nanoseconds - days * kNanosecondsPerDay;
    long long y;
    unsigned m, d;
    civilFromDays(days, y, m, d);
    Civil c;
    c.year = static_cast<int>(y);
    c.month = static_cast<int>(m);
    c.day = static_cast<int>(d);
    c.hour = static_cast<int>(inDay / (3600LL * kNanosecondsPerSecond));
    inDay %= 3600LL * kNanosecondsPerSecond;
    c.minute = static_cast<int>(inDay / (60LL * kNanosecondsPerSecond));
    inDay %= 60LL * kNanosecondsPerSecond;
    c.second = static_cast<int>(inDay / kNanosecondsPerSecond);
    c.millisecond = static_cast<int>((inDay % kNanosecondsPerSecond) / 1000000LL);
    return c;
}

}  // namespace sim36::machine
