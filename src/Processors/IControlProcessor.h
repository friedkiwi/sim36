// The control processor as the machine sees it: the duties every kind of
// control processor has, whether it serves SSP's supervisor calls natively
// or interprets real CSP microcode.  It owns the main storage processor,
// brings itself up, performs the main storage IPL and terminates.
//
// What the MSP asks of it while executing is a separate, narrower contract
// (MspServiceHost), and what only a virtual control storage provides (the
// transient area, the SVC table) stays in IControlStorageProcessor.
#pragma once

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

    // The native Advanced/36 model, when this is it, else null.  Monitor
    // commands, checkpoints and the native run loop reach past the
    // architected interface into that model's own state; they ask here
    // rather than cast, so a control processor of another kind is refused
    // by name instead of being misread.
    virtual controlstorage::As36ControlStorageProcessor* nativeModel() { return nullptr; }
};

}  // namespace sim36::processors
