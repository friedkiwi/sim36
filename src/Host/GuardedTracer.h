// A tracer pointer that host threads can use while another thread re-points
// it.  A station backend outlives the machine whose tracer it may be bound
// to, and its socket reader threads trace at any moment; re-pointing a bare
// pointer under them is a data race, and destroying the old tracer while a
// reader is half-way through a call is a use after free.
//
// `trace_->ws(...)` keeps working: operator-> returns an accessor that holds
// the lock until the end of the full expression, so set() waits for every
// call already in flight before it returns, and the caller may then destroy
// the old tracer.  The mutex is recursive because a trace argument may
// itself trace.
#pragma once

#include <mutex>

#include "Monitor/Tracer.h"

namespace sim36::host {

class GuardedTracer {
public:
    class Access {
    public:
        Access(std::recursive_mutex& m, monitor::Tracer* t) : lock_(m), t_(t) {}
        monitor::Tracer* operator->() const { return t_; }

    private:
        std::unique_lock<std::recursive_mutex> lock_;
        monitor::Tracer* t_;
    };

    explicit GuardedTracer(monitor::Tracer* t = nullptr) : t_(t) {}
    GuardedTracer(const GuardedTracer&) = delete;
    GuardedTracer& operator=(const GuardedTracer&) = delete;

    Access operator->() const { return Access(mutex_, t_); }

    // Re-point.  Returns once no thread is still inside a call through the
    // previous tracer.
    void set(monitor::Tracer* t)
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        t_ = t;
    }
    GuardedTracer& operator=(monitor::Tracer* t)
    {
        set(t);
        return *this;
    }
    monitor::Tracer* get() const
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        return t_;
    }

private:
    mutable std::recursive_mutex mutex_;
    monitor::Tracer* t_;
};

}  // namespace sim36::host
