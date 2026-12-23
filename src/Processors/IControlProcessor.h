// The control processor as the machine sees it: the duties every kind of
// control processor has, whether it serves SSP's supervisor calls natively
// or interprets real CSP microcode.  It owns the main storage processor,
// brings itself up, performs the main storage IPL and terminates.
//
// What the MSP asks of it while executing is a separate, narrower contract
// (MspServiceHost), and what only a virtual control storage provides (the
// transient area, the SVC table) stays in IControlStorageProcessor.
#pragma once

#include <functional>
#include <string>

#include "Configuration/ModelTable.h"

namespace sim36::processors {

class MainStorageProcessor;
namespace controlstorage { class As36ControlStorageProcessor; }

class IControlProcessor {
public:
    virtual ~IControlProcessor() = default;

    virtual std::string modelName() const = 0;

    // Which kind of control processor this is.  The run loop and the monitor
    // decide by this, not by probing for a concrete class.
    virtual configuration::CspKind kind() const = 0;

    // The main storage processor this control processor owns.  The MSP
    // begins hardstopped and is started by the CSP; nothing but the CSP
    // should hold a reference to it.
    virtual MainStorageProcessor& mainStorage() = 0;

    // Stage A: get the control processor itself executing.  On real hardware
    // the microcode load; on a virtual CSP vacuous, but kept explicit.
    virtual void bringUpControlProcessor() = 0;

    // Stage B: the running control processor performs the main storage IPL:
    // guest low storage built, 4 KB of phase 1 at guest 0x1000 from sector
    // 8191, a task block at 0xF00, that task posted, the MSP running.  The
    // MSP is handed an untranslated machine.
    virtual void iplMainProcessor() = 0;

    virtual void controlStorageTerminate() = 0;

    // The machine's power-on reset of the processors, once the displays'
    // sessions have ended.  `clearScheduledEvents` drops the machine's
    // pending scheduler events.  The default is the order a virtual CSP has
    // always used: the MSP reset, the scheduler cleared, stage A, stage B.
    // A control processor whose microcode owns its reset sequence overrides
    // this and calls the scheduler hook where that sequence needs it.
    virtual void powerOnReset(const std::function<void()>& clearScheduledEvents);

    // ---- run control ----------------------------------------------------
    // What the monitor's `start`, `step` and `ipl` ask of any control
    // processor.

    // SSP has powered the system off and the control processor has turned
    // that into a stopped machine; only an IPL powers it on again.  A control
    // processor that cannot recognise that boundary never reports it.
    virtual bool powerOffRequested() const { return false; }

    // The MSP is stopped because the control processor parked it with no
    // task to run.  It then holds no runnable registers, so `start` and
    // `step` leave it stopped and the run loop resumes it when host work
    // dispatches a task.  By default a stopped MSP is simply restarted.
    virtual bool parkedIdle() const { return false; }

    // ---- diagnostic hooks -----------------------------------------------
    // What the machine installs for its traces, check reports and dumps,
    // and for the MSP's member-filtered breakpoints and traces.  A hook left
    // empty stays unset, and its users print their own "not available" text.
    struct DiagnosticDescribers {
        std::function<std::string()> srcState;          // the running task, for SRC traces and dumps
        std::function<std::string()> checkState;        // added to a processor check report
        std::function<std::string()> activeMember;      // the member at the MSP's IAR, described
        std::function<std::string()> activeMemberName;  // that member's name, or empty
    };
    virtual DiagnosticDescribers diagnosticDescribers() { return {}; }

    // The native Advanced/36 model, when this is it, else null.  Monitor
    // commands, checkpoints and the native run loop reach past the
    // architected interface into that model's own state; they ask here
    // rather than cast, so a control processor of another kind is refused
    // by name instead of being misread.
    virtual controlstorage::As36ControlStorageProcessor* nativeModel() { return nullptr; }
};

}  // namespace sim36::processors
