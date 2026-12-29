// Holds guest time to the host's clock where the guest meets something that
// runs in real time, as the messages to a terminal on a TWX1 cable do.  A
// guest that falls behind is not run faster to catch up: it goes on from
// where it is.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace sim36::machine {

class RealTimePacer {
public:
    using Clock = std::chrono::steady_clock;
    // How far behind the guest may fall and still be held to the same start.
    static constexpr std::chrono::milliseconds kLag{20};
    // The most of a silence that is waited out.  A display that is not
    // polled resets after 2.8 s and then answers nothing for 9 s; after
    // that, more silence changes nothing.
    static constexpr std::chrono::seconds kSilence{15};

    // Forget the start: the next `lead` is a new one.
    void reset() { started_ = false; }
    bool started() const { return started_; }

    // How far the guest is ahead of the host, zero when it is not: the time
    // to wait before it goes on.  `guest` is in tenths of a nanosecond.
    std::chrono::nanoseconds lead(uint64_t guest, Clock::time_point now)
    {
        Clock::time_point due = now;
        bool restart = true;
        if (started_ && guest >= guestLast_) {
            if (std::chrono::nanoseconds((guest - guestLast_) / 10) > kSilence) {
                due = std::max(now, hostLast_ + kSilence);
            } else {
                const Clock::time_point at =
                    hostStart_ + std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds((guest - guestStart_) / 10));
                restart = now - at > kLag;
                due = std::max(now, at);
            }
        }
        if (restart) {
            guestStart_ = guest;
            hostStart_ = due;
        }
        started_ = true;
        guestLast_ = guest;
        hostLast_ = due;
        return due - now;
    }

private:
    bool started_ = false;
    uint64_t guestStart_ = 0;
    uint64_t guestLast_ = 0;
    Clock::time_point hostStart_;
    Clock::time_point hostLast_;
};

}  // namespace sim36::machine
