#include "Processors/ControlStorage/TransientArea.h"

#include <utility>

#include <fmt/format.h>

namespace sim36::processors::controlstorage {

bool TransientArea::schedule(uint8_t id, uint8_t p2, uint8_t p3, int xr1, int xr2, int taskBlock, int requestBlock)
{
    failure_.clear();
    // Identifiers above 40 are error 55.  The error itself is not modelled,
    // so the call cannot be reported as serviced.
    if (id > kMaxId)
        return fail(fmt::format("transient {:02X}: above {:02X}, which is error 55; the error is not modelled", id, kMaxId));
    Request r{id, p2, p3, xr1, xr2, taskBlock, requestBlock};
    if (busy_) {
        queue_.push_back(r);
        trace_.csp("transient {:02X} queued (depth {})", id, queue_.size());
        return true;
    }
    return run(r);
}

bool TransientArea::fail(std::string reason)
{
    failure_ = std::move(reason);
    return false;
}

bool TransientArea::run(const Request& r)
{
    busy_ = true;
    if (isErrorStub(r.id)) {
        busy_ = false;
        return fail(fmt::format("transient {:02X}: its table entry is the error stub on this model; the error the stub "
                                "raises is not modelled",
                                r.id));
    }
    trace_.csp("transient {:02X} ({})", r.id, name(r.id));
    // SA21-9436 3-142: "control is passed to the transient... Control is
    // returned to the caller after the transient has executed completely".
    // Tracing the identifier and returning is NOT that: the caller reads its
    // own parameter block back unchanged and uses whatever was already in it,
    // which is how MSIPL phase 2 once asked the disk for sector 12 649 471 -
    // the three bytes it read as a sector were the area identifier it had
    // just passed in.  So a transient with no body, or whose body refused,
    // stops the machine instead.
    if (!host_.runTransient(r.id, r.p2, r.p3, r.xr1, r.xr2, r.taskBlock, r.requestBlock)) {
        busy_ = false;
        if (!hasEmulatedBody(r.id))
            return fail(fmt::format("transient {:02X} ({}): no body here, inline {:02X} {:02X} - the caller's blocks at "
                                    "XR1 = {:06X}, XR2 = {:06X} would be read back UNCHANGED",
                                    r.id, name(r.id), r.p2, r.p3, r.xr1, r.xr2));
        return fail(fmt::format("transient {:02X} ({}): the body did not complete the request (inline {:02X} {:02X}, "
                                "XR1 = {:06X}, XR2 = {:06X})",
                                r.id, name(r.id), r.p2, r.p3, r.xr1, r.xr2));
    }
    // Control returns to the caller only after the transient has executed
    // completely (SA21-9436 3-142), so the area frees here for now.  A
    // transient that genuinely blocks would leave the area busy and call
    // setNotBusy later.
    return setNotBusy();
}

bool TransientArea::setNotBusy()
{
    busy_ = false;
    if (queue_.empty()) return true;
    Request r = queue_.front();
    queue_.pop_front();
    return run(r);
}

void TransientArea::reset()
{
    busy_ = false;
    queue_.clear();
    failure_.clear();
}

std::string TransientArea::name(uint8_t id)
{
    switch (id) {
    case 0x03: return "control-storage loader";
    case 0x04: return "diskette error recovery";
    case 0x08: return "work-station error transient";
    case 0x0A: return "interval timer";
    case 0x0E: return "set trace";
    case 0x0F: case 0x10: case 0x18: case 0x1F: case 0x23: case 0x29: case 0x2B: case 0x35:
        return "release only";
    case 0x15: return "printer/display error router";
    case 0x19: return "address-compare dump";
    case 0x1B: return "A/36 handler 1B";
    case 0x26: return "tape message handler";
    case 0x37: return "time of day";
    case 0x38: return "apply PTF";
    case 0x39: case 0x3A: return "change system value";
    case 0x3B: return "common-area utility";
    case 0x3C: return "available main storage";
    case 0x3D: return "SVC wait table";
    // The host-transfer parameter-list service, selected on SVC inline
    // parameter 2: 01 retrieves, 02 ends, anything else is error 79.  It is
    // not a sign-on prompt and has no disk member.  SSP guards the call with
    // "am I a hosted M36?" by testing guest 08E0 against 0x80, which the IPL
    // sets for this personality.
    case 0x3E: return "TFRM36 plist: retrieve or end";
    case 0x3F: return "device inquiry";
    case 0x40: return "run OS/400";
    default: return "I/O error stop";
    }
}

}  // namespace sim36::processors::controlstorage
