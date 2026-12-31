// The transient area, modelled as a resource with busy state and a queue
// even though a native implementation never loads microcode into it.  SSP
// can see the difference through SVC 50's queueing behaviour and SVC 18, so
// an implementation that dispatches transient IDs as plain calls diverges.
#pragma once

#include <cstdint>
#include <deque>
#include <string>

#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/IControlStorageProcessor.h"

namespace sim36::processors::controlstorage {

// What the area calls back on the control processor: supply the native body
// of a transient.  False when there is no body here or the body refused the
// request; either way the transient did not complete.
class TransientHost {
public:
    virtual ~TransientHost() = default;
    virtual bool runTransient(uint8_t id, uint8_t p2, uint8_t p3, int xr1, int xr2, int taskBlock,
                              int requestBlock) = 0;
};

class TransientArea : public ITransientArea {
public:
    TransientArea(TransientHost& host, monitor::Tracer& trace) : trace_(trace), host_(host) {}

    bool busy() const override { return busy_; }
    int queueDepth() const override { return static_cast<int>(queue_.size()); }

    // IDs above 0x40 raise error 55.
    static constexpr uint8_t kMaxId = 0x40;

    // The four IDs whose table entry is the error stub.
    static bool isErrorStub(uint8_t id) { return id == 0x1D || id == 0x1E || id == 0x31 || id == 0x36; }
    // The eight IDs whose table entry only releases the 32-byte action control
    // element and returns (the transient dispatcher's entry frees the
    // 32-byte element and does nothing else).  The call completes and leaves guest storage untouched.  SSP
    // R5 and 5.1 #MSTWA call 18 after a work-station configuration change;
    // 7.5's #MSTWA skips the same block when guest 08BD is 89.
    static bool isReleaseOnly(uint8_t id)
    {
        return id == 0x0F || id == 0x10 || id == 0x18 || id == 0x1F || id == 0x23 || id == 0x29 || id == 0x2B ||
               id == 0x35;
    }
    // Whether this emulator currently supplies the native body.
    static bool hasEmulatedBody(uint8_t id)
    {
        return isReleaseOnly(id) || id == 0x03 || id == 0x05 || id == 0x09 || id == 0x0A || id == 0x0E || id == 0x22 || id == 0x37 ||
               id == 0x3E || id == 0x3F;
    }

    bool schedule(uint8_t id, uint8_t p2, uint8_t p3, int xr1, int xr2, int taskBlock, int requestBlock) override;
    bool setNotBusy() override;

    // Why the last schedule or setNotBusy returned false.
    const std::string& lastFailure() const { return failure_; }

    // Discard native transient execution state before importing a stopped
    // main-storage image.  The queued requests are host objects, not part of
    // the guest image.
    void reset();

    // The transient's name; 0x0A is the timer, the one ID SA21-9436 happens to
    // name, and it agrees.
    static std::string name(uint8_t id);

private:
    struct Request {
        uint8_t id, p2, p3;
        int xr1, xr2, taskBlock, requestBlock;
    };

    bool run(const Request& r);
    bool fail(std::string reason);

    monitor::Tracer& trace_;
    TransientHost& host_;
    std::deque<Request> queue_;
    bool busy_ = false;
    std::string failure_;
};

}  // namespace sim36::processors::controlstorage
