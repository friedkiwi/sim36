// What the main storage processor asks of its control processor while it is
// executing: exactly the calls the MSP makes from inside step(), and nothing
// else.  The MSP is handed this, not the whole control processor, so it
// cannot come to depend on machine-level duties (the IPL, the run loop) or on
// anything a particular control processor happens to model.
//
// The native Advanced/36 model answers each call synchronously: an SVC is a
// function call and returns serviced or refused.  A control processor that
// interprets real CSP microcode will answer the same calls differently: stop
// the MSP, latch its state and raise the level 5 interrupt, so that the
// microcode services the request and restarts the MSP when it is done.
#pragma once

#include <cstdint>
#include <string>

namespace sim36::processors::controlstorage {

// How an SVC is dispatched.  39 of the 60 documented SVCs are overlapped,
// so out-of-order completion is the common case.
enum class DispatchClass {
    Immediate,   // serviced at once; the whole MSP stops until it completes
    Overlapped,  // only the issuing task waits; completion out of order is legal
    Delayed,     // queued as an action control element
};

// An SVC as the MSP presents it: F4 Q R [0-3 inline bytes].
struct SvcRequest {
    uint8_t r = 0;
    uint8_t q = 0;
    uint8_t inline1 = 0, inline2 = 0, inline3 = 0;
    DispatchClass dispatch = DispatchClass::Immediate;
    // Issuing MSP instruction and resolved member, when the request came
    // from an actual SVC instruction.
    uint16_t sourceIar = 0;
    std::string sourceMember;
    // Guest address the request block lives at, for handlers that walk it.
    int requestBlock = 0;
    int taskBlock = 0;
};

}  // namespace sim36::processors::controlstorage

namespace sim36::processors {

// What became of an MSP event once the control processor has seen it.
//   Resume       the control processor dealt with it inside the call and the
//                MSP runs on (the native model's "serviced").
//   Level5Pending the MSP has stopped itself with the cause latched and a
//                level 5 request raised; the control processor will restart
//                it.  Only meaningful with the MSP's hardware surfaces on.
//   MachineStop  the machine cannot continue (the native model's "refused").
enum class MspEventOutcome { Resume, Level5Pending, MachineStop };

// Why the MSP stopped itself, with its hardware surfaces on.  The first four
// set SB2 80 (an instruction the MSP does not perform; F4, FC and F5
// included) or SB2 02 (a storage exception); the others set SB2 20 or no
// SB2 bit (research spec 03 SB2, I-03).
enum class MspStopCause : uint8_t {
    None,
    SupervisorCall,        // F4 or FC
    ExtendedControlStore,  // F5
    InvalidInstruction,    // any other op code the MSP does not perform
    StorageException,      // protected or invalid ATR; PMR or PACT load when not privileged
    AddressCompare,        // MS address compare stop (SB2 20)
    SoftStop,              // SB1 04
    StepStop,              // run control 08
    Reset,                 // the CSP's MSP reset (MPLF E,8)
    RegisterParity,        // an index register byte with bad parity (hardware mode)
    RegisterDataParity,    // a stored register byte with bad parity (hardware mode)
};

// Both causes are the same check to the main storage processor: the
// instruction is suppressed and level 5 is raised (SA21-9436 1-30, 3-34).
enum class StorageExceptionCause { ProtectedPage, UnprivilegedOperation };

class MspServiceHost {
public:
    virtual ~MspServiceHost() = default;

    // The control processor's model name, which the MSP's stop reasons
    // carry so a refusal says whose refusal it was.
    virtual std::string modelName() const = 0;

    // Classify without executing, so the scheduler can sequence first.
    virtual controlstorage::DispatchClass classify(uint8_t rByte) const = 0;
    // Execute a supervisor call.  False if the call was rejected.
    virtual bool svc(controlstorage::SvcRequest& req) = 0;
    // Why the last svc() returned false, or empty.  A refused call stops the
    // machine, and the R-byte alone is not the reason.
    virtual std::string lastRefusal() const = 0;
    // Whether servicing this SVC records SvcRequest::sourceMember outside the
    // trace.  Resolving the member is costly, so the MSP resolves it for
    // every SVC only while tracing and otherwise only where this says so.
    virtual bool recordsSourceMember(uint8_t /*rByte*/) const { return false; }

    // The MSP raised a storage exception, a level 5 interrupt to the control
    // processor.  For ProtectedPage `logical` is the protected address; for
    // UnprivilegedOperation it is the refused instruction's own.  True if a
    // task was dispatched and the MSP should keep running, false if the
    // machine must stop.
    virtual bool raiseStorageProtection(uint16_t logical, bool forWrite,
                                        StorageExceptionCause cause = StorageExceptionCause::ProtectedPage) = 0;

    // The native MSP interpreter returns to control storage for every
    // unassigned opcode.  On the Advanced/36 rb+0x30 bit 0 decides whether
    // that escape is a program check; when clear it is a deliberate burst
    // boundary and execution resumes after the one-byte opcode fetch.
    // Consume the bit when it requests a check, as the A/36 dispatcher does.
    virtual bool consumeInvalidOpcodeCheck(uint16_t resumeIar) = 0;

    // F5 transfers the saved MSP state to the emulated-control-storage
    // language assists. It uses the same interpreter escape as an SVC, but
    // Q/R select FORTRAN or BASIC rather than an SVC handler.
    virtual bool extendedControlStore(uint8_t q, uint8_t r, uint16_t sourceIar) = 0;

    // ---- the same events with three outcomes ----------------------------
    // The MSP calls these, never the bool forms above directly.  By default
    // each maps its bool form to Resume or MachineStop, so a control
    // processor that answers synchronously (the native model) keeps its
    // exact behaviour without overriding anything.  A control processor that
    // drives the MSP's hardware surfaces (MspHardwareControl) returns
    // Level5Pending: by then the MSP has stopped itself and latched the
    // cause, as the hardware does (research spec 03 I-01, I-03).
    virtual MspEventOutcome onSupervisorCall(controlstorage::SvcRequest& req)
    {
        return svc(req) ? MspEventOutcome::Resume : MspEventOutcome::MachineStop;
    }
    virtual MspEventOutcome onStorageException(uint16_t logical, bool forWrite,
                                               StorageExceptionCause cause = StorageExceptionCause::ProtectedPage)
    {
        return raiseStorageProtection(logical, forWrite, cause) ? MspEventOutcome::Resume : MspEventOutcome::MachineStop;
    }
    // Resume is the native model's burst exit (execution goes on at
    // resumeIar); MachineStop is its program check.
    virtual MspEventOutcome onInvalidInstruction(uint16_t resumeIar)
    {
        return consumeInvalidOpcodeCheck(resumeIar) ? MspEventOutcome::MachineStop : MspEventOutcome::Resume;
    }
    virtual MspEventOutcome onExtendedControlStore(uint8_t q, uint8_t r, uint16_t sourceIar)
    {
        return extendedControlStore(q, r, sourceIar) ? MspEventOutcome::Resume : MspEventOutcome::MachineStop;
    }
    // Stops only the hardware surfaces produce: an MS address compare, a
    // soft stop and a step stop.  The native model never sees them.
    virtual MspEventOutcome onHardwareStop(MspStopCause /*cause*/) { return MspEventOutcome::Level5Pending; }
};

}  // namespace sim36::processors
