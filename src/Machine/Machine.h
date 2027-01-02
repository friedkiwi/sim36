// Everything wired together: one object the monitor can inspect.
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/MediaSet.h"
#include "Devices/TwinaxController.h"
#include "Devices/VirtualPrinter.h"
#include "Devices/VirtualWorkstation.h"
#include "Host/StationBackend.h"
#include "Host/StationMultiplexer.h"
#include "Host/TwinaxCable.h"
#include "Machine/HostWorkFlag.h"
#include "Machine/MachineState.h"
#include "Machine/RealTimePacer.h"
#include "Machine/Scheduler.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/IControlProcessor.h"
#include "Machine/TwinaxPrinterHost.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Storage/DiskBackend.h"
#include "Storage/Vtoc.h"
#include "Monitor/MachineSnapshot.h"

namespace sim36::monitor { class MachineSnapshot; }
namespace sim36::processors::microcode { class MicrocodeControlProcessor; }

namespace sim36::machine {

class TwinaxDisplayHost;

class Machine {
public:
    // Constructs the machine from a validated definition.  Throws
    // std::runtime_error (a host layer) when the volume cannot be opened or
    // the model needs a microcode control storage processor.  The session
    // normally supplies persistent host backends so listeners and clients
    // exist before and across machine lifetimes; without them the machine
    // owns its own.
    using SessionBackends = std::map<std::string, std::unique_ptr<host::StationBackend>>;
    // The cables of the buses that are TWX1 listeners, by bus; borrowed.  A
    // bus the definition gives to TWX1 without a cable here is silent.
    using TwinaxCables = std::array<host::TwinaxCable*, configuration::EmulatorConfig::kTwinaxBuses>;
    explicit Machine(const configuration::EmulatorConfig& cfg, const SessionBackends* sessionBackends = nullptr,
                     const TwinaxCables& cables = {});
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    // Mutable: `set machine listener-auto-signon` changes the running machine's policy.
    configuration::EmulatorConfig config;
    MachineState state;
    Scheduler scheduler;
    monitor::Tracer trace;

    storage::DiskBackend& diskBackend() { return media_->disk(); }
    // The media and host attachments every device layer drives, the fixed
    // disk volume and the backends the machine creates for its stations
    // included; the native control storage processor reaches them through
    // devices().
    devices::MediaSet& media() { return *media_; }
    devices::DeviceSet& devices() { return *devices_; }
    // The control processor, whatever its kind.
    processors::IControlProcessor& controlProcessor() { return *csp_; }
    // The virtual control storage contract (the transient area, direct SVC
    // service).  Only the native model provides it today, so this is checked
    // exactly as nativeControlStorage() is.
    processors::controlstorage::IControlStorageProcessor& controlStorage() { return nativeControlStorage(); }
    // The native model, for the monitor commands that reach past the
    // architected interface (the current request block, the ACE pool).
    // Checked: a machine whose control processor is of another kind throws
    // a runtime_error that says the native model is what was needed.
    processors::controlstorage::As36ControlStorageProcessor& nativeControlStorage();
    // The MSP is reached THROUGH the control processor that owns it; this
    // forwarder exists for the monitor's convenience.
    processors::MainStorageProcessor& msp() { return csp_->mainStorage(); }

    bool vtocsRead() const { return vtocsRead_; }
    const std::vector<storage::VtocEntry>& systemVtoc() const { return systemVtoc_; }
    const std::vector<storage::VtocEntry>& userVtoc() const { return userVtoc_; }
    void readVtocs();
    // Match ignoring case and any leading '#', which the system-area labels
    // do not store literally.
    const storage::VtocEntry* find(const std::string& name) const;

    std::vector<std::string> mediaLines() const;

    // The guest-facing station models, in configuration order.
    std::vector<std::unique_ptr<devices::VirtualWorkstation>>& stations() { return stations_; }
    std::vector<std::unique_ptr<devices::VirtualPrinter>>& printers() { return printers_; }
    devices::VirtualWorkstation* findStation(const std::string& id);
    devices::VirtualPrinter* findPrinter(const std::string& id);

    // Open the per-station listeners a machine-owned backend has; with the
    // multiplexer on, the per-station display listeners stay closed.
    void startListeners();
    // What the station multiplexer asks of a machine: every display station
    // it serves, in W order.
    std::vector<host::MultiplexStationView> multiplexStations();
    // The same for the program's own terminals.
    std::vector<host::MultiplexStationView> guiStations();
    // The program has GUI terminals.  Set before startListeners.
    void setGuiTerminals(bool has) { guiTerminals_ = has; }
    bool guiTerminals() const { return guiTerminals_; }

    // The native-event doorbell: socket and session threads ring it, and the
    // driver loop parked in its idle wait wakes to consume their latched
    // state on the guest thread.
    void signalNativeEvent();
    // False when the wait timed out; a negative count waits indefinitely.
    bool waitForNativeEvent(int milliseconds);
    // True when the doorbell has rung and the driver loop has not yet woken
    // to consume it: a parked guest is about to run.
    bool nativeEventPending();
    // The same doorbell as a running guest sees it: rung since the run loop
    // last took it.  Taken before the loop looks for host events; the parked
    // loop's wait does not take it.
    bool hostWorkPending() const { return hostWork_.pending(); }
    bool takeHostWork() { return hostWork_.take(); }

    // Power-on order, as IBM performs it: the control processor comes up
    // first (stage A), then performs the main storage IPL (stage B).  The
    // displays' sessions end first; the rest of the sequence is the control
    // processor's (IControlProcessor::powerOnReset).
    void reset();

    // The session every display was showing has ended (an IPL, or SSP
    // powering the system off): each display station, the console's mirror
    // included, is cleared with a Clear Unit, left keyboard-locked and has
    // its stale input discarded.  Connections stay open.  Printers are not
    // displays and are left alone.
    void endDisplaySessions(const std::string& why);

    // The displays as twinax stations, on a machine whose CSP is the
    // microcode CSP: the work station controller's own code drives each below
    // the twinax adapter, at the station's port and address, and its host
    // shows it through the station's host end.  None on the native CSP.
    struct TwinaxDisplay {
        devices::VirtualWorkstation* workstation;
        std::unique_ptr<processors::microcode::TwinaxDisplayStation> station;
        std::unique_ptr<TwinaxDisplayHost> host;
    };
    // The twinax side of a station, or nullptr.
    const TwinaxDisplay* twinaxDisplay(const devices::VirtualWorkstation& ws) const;
    // The console's: nullptr too with no station in `role console`.
    processors::microcode::TwinaxDisplayStation* twinaxConsole() const;
    TwinaxDisplayHost* twinaxConsoleHost() const;
    // A printer's twinax side, or nullptr: none on a TWX1 bus or on a port
    // the controller does not look at.
    const TwinaxPrinterHost* twinaxPrinter(const devices::VirtualPrinter& printer) const;
    // A TWX1 client is connected to one of the buses.
    bool twinaxClientConnected() const;
    // Guest time is held to real time: the 5362's line card has a link that
    // is up (SdlcLineStation::live).  Terminals pace their own messages.
    bool runsInRealTime() const;
    // From here on each message to a TWX1 client waits for its guest time on
    // the host's clock, or until `*stop`; nullptr: messages do not wait.
    // Only the microcode CSP's messages; the native model has its own thread.
    void paceTwinaxLines(const std::atomic<bool>* stop);
    // Guest time now: a client that has just connected gets as much real
    // time before its first message as after a silence.
    void watchTwinaxClients(uint64_t guest);
    // The addresses of the buses that SIM/36's own controller drives (a TWX1
    // bus on the native control storage model), and what is there.
    struct TwinaxAddress {
        devices::TwinaxWorkstation* display;
        std::unique_ptr<devices::TwinaxPrinter> printer;
    };
    const std::vector<TwinaxAddress>& twinaxAddresses() const { return twinaxAddresses_; }

    // Restore the volatile state a checkpoint carries into this freshly
    // constructed machine.  False with the reason when the record does not
    // fit this machine; nothing is restored piecemeal beyond that point.
    bool restoreCheckpoint(const monitor::MachineSnapshot::RuntimeState& s, std::string& failure);

private:
    // The doorbell is declared first so that it is destroyed last, also when
    // the constructor throws: a communications link's thread or a terminal
    // session may ring it until its owner below is gone.
    std::mutex nativeEventGate_;
    std::condition_variable nativeEvent_;
    bool nativeEventSet_ = false;
    HostWorkFlag hostWork_;

    // Owns the volume and any machine-created station backends.  Declared
    // before devices_, which borrows from it, so it is destroyed after; the
    // station backends are released earlier, by the destructor's body.
    std::unique_ptr<devices::MediaSet> media_;
    std::unique_ptr<devices::DeviceSet> devices_;
    std::unique_ptr<processors::IControlProcessor> csp_;
    std::vector<storage::VtocEntry> systemVtoc_, userVtoc_;
    bool vtocsRead_ = false;
    std::vector<host::MultiplexStationView> stationViews(configuration::StationRoute route);
    bool guiTerminals_ = false;
    std::vector<std::unique_ptr<devices::VirtualWorkstation>> stations_;
    std::vector<std::unique_ptr<devices::VirtualPrinter>> printers_;
    // The twinax displays and their hosts (microcode CSP only).  A host
    // borrows its station's backend, so the destructor's body lets them go
    // first; within one, the host goes before the station it watches.
    std::vector<TwinaxDisplay> twinaxDisplays_;
    const TwinaxDisplay* twinaxConsoleDisplay() const;
    void plugTwinaxStations(processors::microcode::MicrocodeControlProcessor& microcode, const TwinaxCables& cables);
    void plugTwinaxDisplay(processors::microcode::MicrocodeControlProcessor& microcode, devices::VirtualWorkstation& ws);
    // The twinax printers, which borrow from printers_.
    std::vector<std::unique_ptr<TwinaxPrinterHost>> twinaxPrinters_;
    void plugTwinaxPrinter(processors::microcode::MicrocodeControlProcessor& microcode, devices::VirtualPrinter& printer);
    // The printers' part of restoreCheckpoint.
    bool restorePrinters(const monitor::MachineSnapshot::RuntimeState& s, std::string& failure);
    // The TWX1 cables plugged into the controller, traced.
    class PacedCable;
    void holdTwinaxLine(uint64_t guest, const host::TwinaxCable& cable);
    std::vector<std::unique_ptr<host::TwinaxCable>> twinaxCables_;
    RealTimePacer twinaxPacer_;
    const std::atomic<bool>* twinaxStop_ = nullptr;
    void addTwinaxBus(int bus, host::TwinaxCable* cable);
    std::vector<TwinaxAddress> twinaxAddresses_;
    std::vector<std::unique_ptr<devices::TwinaxController>> twinaxControllers_;
};

}  // namespace sim36::machine
