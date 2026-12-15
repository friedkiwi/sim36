// The guest clock: one source for every time the guest can read.
//
// Two quantities are kept apart.  Machine time is the time the machine has
// been powered: the host's monotonic clock since this object started, plus
// the machine time a checkpoint carried.  It never jumps and it is what the
// native timers count in.  The guest's time of day is machine time plus an
// epoch offset; setting the guest's date or time moves the epoch alone, so
// a timer armed before the change keeps its remaining interval.  The epoch
// starts at the host's local wall clock (emulator policy) and is carried by
// a checkpoint, so a restored machine resumes the date and time it had.
//
// Time of day is a count of nanoseconds since 1970-01-01 00:00:00 on the
// guest's own calendar: it has no time zone, it is broken down as is.
#pragma once

#include <functional>

namespace sim36::machine {

class GuestClock {
public:
    // A broken-down time of day on the guest's calendar.
    struct Civil {
        int year = 1970, month = 1, day = 1;   // month 1..12, day 1..31
        int hour = 0, minute = 0, second = 0, millisecond = 0;
    };

    // What a checkpoint carries: the machine time at the save and the
    // epoch in force.
    struct Checkpoint {
        long long machineNanoseconds = 0;
        long long epochNanoseconds = 0;
    };

    // Nanosecond readings of the host: a monotonic clock with any origin,
    // and the local wall clock as nanoseconds since 1970 on the local
    // calendar.  Injectable so the arithmetic can be tested without time
    // passing.
    using Source = std::function<long long()>;

    GuestClock();
    GuestClock(Source monotonic, Source hostLocal);

    // Nanoseconds the machine has been running.
    long long machineNanoseconds() const;
    // The guest's time of day, nanoseconds since 1970 on its calendar.
    long long timeOfDayNanoseconds() const { return machineNanoseconds() + epoch_; }
    Civil timeOfDay() const { return toCivil(timeOfDayNanoseconds()); }
    long long epochNanoseconds() const { return epoch_; }

    // A guest set-date/time: the epoch moves so the time of day reads
    // `when` now; machine time, and with it every armed timer, is untouched.
    void setTimeOfDay(const Civil& when);

    Checkpoint capture() const;
    // Machine time continues from the checkpoint's; the epoch is the
    // checkpoint's, so the time of day continues from the saved one.
    void restore(const Checkpoint& saved);

    // Calendar arithmetic (proleptic Gregorian), exposed for the tests.
    static long long fromCivil(const Civil& c);
    static Civil toCivil(long long nanoseconds);

    // The host sources the default constructor uses.
    static long long hostMonotonicNanoseconds();
    static long long hostLocalNanoseconds();

private:
    Source monotonic_;
    Source hostLocal_;
    long long started_ = 0;   // monotonic reading at the start or restore
    long long base_ = 0;      // machine time at that reading
    long long epoch_ = 0;     // time of day minus machine time
};

}  // namespace sim36::machine
