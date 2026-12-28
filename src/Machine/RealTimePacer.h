// Holds guest time to the host's clock while something outside the machine
// runs in real time, as a terminal on a TWX1 cable does.  A guest that falls
// behind is not run faster to catch up: it goes on from where it is.
#pragma once

#include <chrono>
#include <cstdint>

namespace sim36::machine {

class RealTimePacer {
public:
    using Clock = std::chrono::steady_clock;
    // How far behind the guest may fall and still be held to the same start.
    static constexpr std::chrono::milliseconds kLag{20};

    // Forget the start: the next `lead` is a new one.
    void reset() { started_ = false; }

    // How far the guest is ahead of the host, zero when it is not: the time
    // to wait before it runs on.  `guest` is in tenths of a nanosecond.
    std::chrono::nanoseconds lead(uint64_t guest, Clock::time_point now)
    {
        if (started_ && guest >= guestStart_) {
            const auto ran = std::chrono::nanoseconds((guest - guestStart_) / 10);
            const auto passed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - hostStart_);
            if (ran > passed) return ran - passed;
            if (passed - ran <= kLag) return std::chrono::nanoseconds::zero();
        }
        started_ = true;
        guestStart_ = guest;
        hostStart_ = now;
        return std::chrono::nanoseconds::zero();
    }

private:
    bool started_ = false;
    uint64_t guestStart_ = 0;
    Clock::time_point hostStart_;
};

}  // namespace sim36::machine
