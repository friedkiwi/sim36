// Whether a microcode machine has nothing to do (docs/hardware-csp.md
// section 22).  Its processors always run a loop; what shows that they wait
// is that run after run only does that.
//
// A job has such times too: SSP waits some seconds for a timer or for the
// operator's next key.  Those pass at full speed.  Only after a longer one is
// the machine idle, and may be held to real time.
#pragma once

#include <cstdint>

namespace sim36::machine {

// All times are guest time in tenths of a nanosecond.
class IdleWatch {
public:
    static constexpr uint64_t kSecond = 10'000'000'000;
    // The longest wait seen inside a job step was 11 seconds.
    static constexpr uint64_t kAfterWork = 30 * kSecond;
    // What came from outside (a key, a command) has shown its effect by then.
    static constexpr uint64_t kAfterEvent = kSecond;

    // The CSP's own housekeeping, some milliseconds every 15 seconds, fills no
    // more runs than this within a second.
    static constexpr int kChores = 3;

    explicit IdleWatch(uint64_t now) : worked_(now), event_(now) {}

    // The guest has run up to `now`; `waited`: it did nothing else.
    void ran(bool waited, uint64_t now)
    {
        if (!waited || now < worked_) worked_ = now;   // time starts again at a power-on
        if (now < event_) event_ = now;
    }
    // The same, but the CSP was busy by itself: work only if it goes on.
    void chore(uint64_t now)
    {
        if (now < chore_ || now - chore_ > kSecond) {
            chore_ = now;
            chores_ = 0;
        }
        ran(++chores_ <= kChores, now);
    }
    void event(uint64_t now) { event_ = now; }
    bool idle(uint64_t now) const { return now - worked_ >= kAfterWork && now - event_ >= kAfterEvent; }

private:
    uint64_t worked_;
    uint64_t event_;
    uint64_t chore_ = 0;   // the first of the chores counted
    int chores_ = 0;
};

}  // namespace sim36::machine
