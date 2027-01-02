// "Something happened outside the guest": the flag the run loop looks at
// between guest instructions, in place of every queue it stands for.
//
// A producer, on any thread, first makes its event visible (a latch, a queue
// entry) and then raises the flag.  The guest thread takes the flag and then
// looks at the queues.  An event published while it looks raises the flag
// again, so the next look finds what this one missed.
#pragma once

#include <atomic>

namespace sim36::machine {

class HostWorkFlag {
public:
    void raise() { pending_.store(true, std::memory_order_release); }
    bool pending() const { return pending_.load(std::memory_order_acquire); }
    // Guest thread: clear it, before looking.  Whether it was raised.
    bool take() { return pending_.exchange(false, std::memory_order_acq_rel); }

private:
    // A new machine has not been looked at.
    std::atomic<bool> pending_{true};
};

}  // namespace sim36::machine
