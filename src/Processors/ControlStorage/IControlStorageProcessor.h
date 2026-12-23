// The architected seam between the MSP and whatever provides control storage
// services.  IBM shipped one SSP across the 5360, 5362 and 5364 and then
// reimplemented the same interface natively for the Advanced/36, so this
// boundary is real rather than imposed.  It is expressed as state and
// transitions rather than a bag of per-SVC methods.
#pragma once

#include <cstdint>
#include <string>

#include "Processors/IControlProcessor.h"
#include "Processors/MspServiceHost.h"

namespace sim36::processors { class MainStorageProcessor; }

namespace sim36::processors::controlstorage {

// Control storage transient scheduling.  The ID space is 0x00-0x40.  The
// area must be modelled even though a native implementation never loads
// anything into it: SSP can observe it through SVC 50's queueing and SVC 18.
class ITransientArea {
public:
    virtual ~ITransientArea() = default;
    virtual bool busy() const = 0;
    virtual int queueDepth() const = 0;
    // SVC 50.  If the area is not busy the transient runs; if it is, the
    // request is queued.  False when a transient that ran did not complete:
    // there is no body for it, its table entry is the error stub, or its body
    // refused the request.  The machine must stop then, because the caller
    // would read its own parameter block back as if the transient had
    // answered (SA21-9436 3-142).
    virtual bool schedule(uint8_t transientId, uint8_t inline2, uint8_t inline3, int xr1, int xr2,
                          int taskBlock, int requestBlock) = 0;
    // SVC 18, Set Transient Area Not Busy.  Runs the next queued request, if
    // any, and answers as schedule does for it.
    virtual bool setNotBusy() = 0;
};

// The virtual control storage contract: a control processor that serves
// SSP's supervisor calls itself, rather than running CSP microcode that does.
// It is both a control processor to the machine and the MSP's service host,
// and adds what only a virtual control storage has: the SVC table and the
// transient area.
class IControlStorageProcessor : public IControlProcessor, public MspServiceHost {
public:
    ~IControlStorageProcessor() override = default;

    // Both bases name the model; one answer serves both.
    std::string modelName() const override = 0;

    // A control processor that serves SVCs itself is a virtual CSP by
    // definition.
    configuration::CspKind kind() const override { return configuration::CspKind::Virtual; }

    // Is this R-byte dispatched at all?
    virtual bool isImplemented(uint8_t rByte) const = 0;

    virtual ITransientArea& transients() = 0;
};

}  // namespace sim36::processors::controlstorage
