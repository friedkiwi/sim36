#include "Machine/Machine.h"

#include "Machine/TwinaxDisplayHost.h"
#include "Storage/TapeBackendFactory.h"
#include "Storage/DisketteBackend.h"
#include "Configuration/ConfigError.h"
#include "Configuration/ModelTable.h"
#include "Devices/SdlcLineStation.h"
#include "Host/OperatorIo.h"
#include "Host/SnusnuLink.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <thread>

#include <fmt/format.h>

namespace sim36::machine {

using configuration::CspKind;
using configuration::EmulatorConfig;

namespace {

std::string sizeText(long long bytes)
{
    if (bytes >= 1024LL * 1024 * 1024) return std::to_string(bytes / (1024LL * 1024 * 1024)) + "G";
    if (bytes >= 1024LL * 1024) return std::to_string(bytes / (1024LL * 1024)) + "M";
    if (bytes >= 1024) return std::to_string(bytes / 1024) + "K";
    return std::to_string(bytes) + "B";
}

// `readonly` is ReadOnly ALONE: overlay accepts writes and holds them.
const char* modeSuffix(storage::VolumeMode mode)
{
    if (mode == storage::VolumeMode::ReadOnly) return " readonly";
    if (mode == storage::VolumeMode::Overlay) return " overlay";
    return "";
}

bool equalsIgnoreCaseRole(const std::string& a, const char* b)
{
    std::string x = a, y = b;
    for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return x == y;
}

std::string bareName(std::string s)
{
    while (!s.empty() && s[0] == '#') s.erase(s.begin());
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

// A TWX1 cable as the microcode CSP's adapter has it: each message waits for
// its time on the host's clock, and is in `trace ws`.
class Machine::PacedCable final : public host::TwinaxCable {
public:
    PacedCable(Machine& machine, host::TwinaxCable& cable, int bus) : machine_(machine), cable_(cable), bus_(bus) {}
    bool connected() const override { return cable_.connected(); }
    void lineTime(uint64_t now) override
    {
        if (connected()) machine_.holdTwinaxLine(now, cable_);
    }
    std::vector<host::TwinaxFrame> exchange(const std::vector<host::TwinaxFrame>& message) override
    {
        const std::vector<host::TwinaxFrame> answer = cable_.exchange(message);
        if (machine_.trace.on(monitor::TraceWs) && !message.empty()) {
            std::vector<uint8_t> sent;
            for (const host::TwinaxFrame& f : message) sent.push_back(f.data);
            machine_.trace.ws("twinax {} {}: {}", bus_, message.front().address,
                              processors::microcode::TwinaxDisplayStation::messageText(sent, answer));
        }
        return answer;
    }

private:
    Machine& machine_;
    host::TwinaxCable& cable_;
    int bus_;
};

void Machine::holdTwinaxLine(uint64_t guest, const host::TwinaxCable& cable)
{
    if (twinaxStop_ == nullptr) return;
    using Clock = RealTimePacer::Clock;
    // In short steps: a stop, or a client that hangs up, ends the wait.
    constexpr std::chrono::nanoseconds kStep = std::chrono::milliseconds(20);
    const Clock::time_point now = Clock::now();
    const Clock::time_point due = now + std::chrono::duration_cast<Clock::duration>(twinaxPacer_.lead(guest, now));
    for (;;) {
        const std::chrono::nanoseconds left = due - Clock::now();
        if (left <= std::chrono::nanoseconds::zero() || twinaxStop_->load() || !cable.connected()) return;
        std::this_thread::sleep_for(std::min(left, kStep));
    }
}

void Machine::paceTwinaxLines(const std::atomic<bool>* stop)
{
    twinaxStop_ = stop;
    twinaxPacer_.reset();
}

void Machine::watchTwinaxClients(uint64_t guest)
{
    if (!twinaxClientConnected()) twinaxPacer_.reset();
    else if (!twinaxPacer_.started()) twinaxPacer_.lead(guest, RealTimePacer::Clock::now());
}

Machine::Machine(const EmulatorConfig& cfg, const SessionBackends* sessionBackends, const TwinaxCables& cables)
    : config(cfg),
      // How much backing sits behind installed storage is the control
      // processor kind's to say.
      state(cfg.installedStorageKb() * 1024,
            configuration::backingStorageBytes(cfg.cspKind(), cfg.installedStorageKb() * 1024))
{
    state.attachSrcTracer(&trace);
    media_ = std::make_unique<devices::MediaSet>(std::make_unique<storage::DiskBackend>(
        cfg.volumePath, cfg.volumeOverlay ? storage::VolumeMode::Overlay
                        : cfg.volumeReadOnly ? storage::VolumeMode::ReadOnly : storage::VolumeMode::ReadWrite));
    devices_ = std::make_unique<devices::DeviceSet>(state, *media_, trace);
    // An Advanced/36 learns of a diskette change from its host; a System/36
    // from its own diskette attachment.
    devices_->diskette.setChangeDetection(cfg.machineModel().hostedM36
                                              ? devices::VirtualDiskette::ChangeDetection::HostStamp
                                              : devices::VirtualDiskette::ChangeDetection::ReadyLatch);

    // A diskette in the drive at power-on, if the definition names an image.
    // The geometry is NOT configured, it is read off the medium, so this
    // either works or says exactly which check failed.
    if (!cfg.diskettePath.empty()) {
        std::string why;
        auto d = storage::DisketteBackend::open(cfg.diskettePath, cfg.disketteReadOnly, why);
        if (!d) throw configuration::ConfigError(cfg.diskettePath, 0, "cannot be used as a diskette: " + why);
        media_->diskette.insert(std::move(d));
    }
    // A tape in the drive at power-on, if a tape device declared a path:
    // the container is opened and mounted here, and bad media is a
    // configuration error the operator should see, not a silent empty drive.
    if (cfg.tape && !cfg.tape->path.empty()) {
        std::string why;
        auto t = storage::openTapeBackend(cfg.tape->path, cfg.tape->readOnly, why);
        if (!t) throw configuration::ConfigError(cfg.tape->path, 0, "cannot be used as a tape: " + why);
        if (!t->mountNote().empty()) host::print("tape0: {}\n", t->mountNote());
        media_->tape.load(std::move(t));
    }

    if (!configuration::CspTypeTable::supportsModel(cfg.cspType, cfg.model))
        throw std::runtime_error(fmt::format(
            "CSP type {} does not support machine model {}", cfg.cspType, cfg.model));
    // The control processor is built by kind.  The microcode CSP owns its
    // MSP and meets the devices through its own attachments, not the
    // native device set.
    switch (cfg.cspKind()) {
    case CspKind::Virtual:
        csp_ = std::make_unique<processors::controlstorage::As36ControlStorageProcessor>(state, config, *devices_,
                                                                                          media_->disk(), trace);
        break;
    case CspKind::Microcode:
        csp_ = std::make_unique<processors::microcode::MicrocodeControlProcessor>(state, config, trace, media_.get());
        break;
    }
    if (!csp_) throw std::logic_error("unknown control processor kind");
    // The task description and the active-member resolvers come from the
    // control processor; one that has none leaves them unset.
    processors::IControlProcessor::DiagnosticDescribers describers = csp_->diagnosticDescribers();
    state.stateDescriber = std::move(describers.srcState);
    state.checkStateDescriber = std::move(describers.checkState);
    msp().memberResolver = std::move(describers.activeMember);
    msp().memberNameResolver = std::move(describers.activeMemberName);

    // The session normally supplies persistent host backends so listeners
    // and clients can exist before and across machine lifetimes; a direct
    // machine user gets machine-owned backends.  The guest-facing station
    // model above that seam is owned by this machine.
    auto signal = [this] { signalNativeEvent(); };

    // The communications lines: each configured line, with nothing connected
    // or carried by a snusnu link.  A link connects when the guest enables
    // the line.  Operator messages (line opened, link up and down, refusals)
    // are always printed; the link's own log is the snusnu trace category.
    {
        std::vector<int> lineNumbers;
        for (const auto& l : cfg.commLines) lineNumbers.push_back(l.line);
        devices::CommLines& comm = devices_->comm;
        comm.configure(lineNumbers);
        comm.setAdapter(configuration::ModelTable::hasMlca(cfg.model) ? devices::CommLines::Adapter::Mlca
                                                                       : devices::CommLines::Adapter::Iop);
        comm.setOperatorSink([this](const std::string& text) { trace.line("comm", "{}", text); });
        for (const auto& l : cfg.commLines) {
            if (!l.snusnu) continue;
            const auto makeLink = [this, l] {
                auto link = std::make_unique<host::SnusnuLink>(host::snusnuSettingsFor(l, SIM36_VERSION));
                link->setLogSink([this](const std::string& text) { trace.snusnu("{}", text); });
                link->setFrameSink([this](const std::string& text) { trace.snusnuFrame("{}", text); });
                return link;
            };
            auto* microcode = dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(csp_.get());
            if (microcode == nullptr) {
                comm.attachBackend(l.line, makeLink(), signal);
                continue;
            }
            // IBM's own microcode drives the line card, so the link is the
            // station at the far end of its line.
            if (l.line != configuration::CommLineConfig::kDefaultLine) continue;
            microcode->setLineFarEnd([this, makeLink, line = l.line]() -> std::unique_ptr<devices::SdlcFarEnd> {
                auto station = std::make_unique<devices::SdlcLineStation>(makeLink());
                station->setTrace([this, line](const std::string& text) { trace.comm("line {}: {}", line, text); });
                auto log = std::make_shared<devices::OperatorLog>();
                log->setSink([this](const std::string& text) { trace.line("comm", "{}", text); });
                station->setAnnounce([this, log, line](const std::string& state, const std::string& text) {
                    log->report(state, fmt::format("line{}: {}", line, text), this->state.clock.machineNanoseconds());
                });
                return station;
            });
        }
    }

    std::vector<host::PrinterBackend*> sessionPrinters;
    const auto onOurTwinax = [&cfg](int port) { return cfg.cspKind() == CspKind::Virtual && cfg.twx1Bus(port); };
    for (const auto& s : cfg.stations) {
        if (onOurTwinax(s.port)) continue;
        // The slot's type is fixed here, once, and it reaches both ends: the
        // six-byte configuration record `82` reports, and the listener that
        // decides which 5250 client it will serve.
        if (s.isPrinter()) {
            // A machine-owned backend stays in `owned` until the media set
            // takes it, so a throw before then cannot leak it.
            std::unique_ptr<host::PrinterBackend> owned;
            host::PrinterBackend* pb = nullptr;
            if (sessionBackends != nullptr) {
                auto it = sessionBackends->find(s.id());
                if (it == sessionBackends->end())
                    throw std::runtime_error("station " + s.id() + " has no session listener");
                pb = dynamic_cast<host::PrinterBackend*>(it->second.get());
            } else {
                owned = std::make_unique<host::PrinterBackend>(s.listenHost, s.listenPort, "printer " + s.id(), &trace,
                                                               signal, s.printerOutput, s.printerOutputPath,
                                                               s.printerPaper);
                pb = owned.get();
            }
            if (pb == nullptr) throw std::runtime_error("station " + s.id() + " listener type does not match printer role");
            // Bound to this machine only once construction can no longer
            // fail (below): a throw after binding would leave a session-owned
            // listener pointing at a machine that never finished existing.
            if (sessionBackends != nullptr) sessionPrinters.push_back(pb);
            else pb->bindMachine(&trace, signal);
            auto p = std::make_unique<devices::VirtualPrinter>(s, *pb, trace);
            if (owned) media_->attachPrinter(s, std::move(owned));
            else media_->attachPrinter(s, *pb);
            devices_->addPrinter(*p);
            printers_.push_back(std::move(p));
        } else {
            std::unique_ptr<host::WorkstationBackend> owned;
            host::WorkstationBackend* backend = nullptr;
            if (sessionBackends != nullptr) {
                auto it = sessionBackends->find(s.id());
                if (it == sessionBackends->end())
                    throw std::runtime_error("station " + s.id() + " has no session listener");
                backend = dynamic_cast<host::WorkstationBackend*>(it->second.get());
            } else {
                owned = std::make_unique<host::WorkstationBackend>(s.listenHost, s.listenPort, "station " + s.id(),
                                                                   &trace, signal);
                backend = owned.get();
            }
            if (backend == nullptr)
                throw std::runtime_error("station " + s.id() + " listener type does not match display role");
            // A display backend keeps the chassis' listener trace: only the
            // printer backend is rebound to the machine's tracer, so a display
            // session's record traces stay silent under `trace ws`.
            // Work-station address 0.0 is the console on every 5250 machine:
            // it has to be a terminal, and it has to be present for the IPL
            // to complete.  So `role console` attaches to this emulator's
            // operator interface instead of opening a listener: present from
            // power-on and never racing six telnet sessions for acquisition.
            if (equalsIgnoreCaseRole(s.role, "console")) backend->attachConsole();
            auto ws = std::make_unique<devices::VirtualWorkstation>(s, *backend, trace);
            if (owned) media_->attachDisplay(s, std::move(owned));
            else media_->attachDisplay(s, *backend);
            devices_->addStation(*ws);
            stations_.push_back(std::move(ws));
        }
    }
    for (host::PrinterBackend* pb : sessionPrinters) pb->bindMachine(&trace, signal);
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; bus++)
        if (onOurTwinax(bus)) addTwinaxBus(bus, cables[static_cast<std::size_t>(bus)]);

    // The buses that are TWX1 cables.
    for (std::size_t bus = 0; bus < cables.size(); bus++)
        if (cfg.twx1Bus(static_cast<int>(bus)) && cables[bus] != nullptr)
            twinaxCables_.push_back(std::make_unique<PacedCable>(*this, *cables[bus], static_cast<int>(bus)));

    if (auto* microcode = dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(csp_.get()))
        plugTwinaxStations(*microcode, cables);
}

// On the microcode CSP every configured station is a twinax station that the
// work station controller's own code drives; what it shows reaches the same
// host end as on the native CSP, through its host.  On this CSP nothing calls
// the native station models' SVC side.
void Machine::plugTwinaxStations(processors::microcode::MicrocodeControlProcessor& microcode, const TwinaxCables& cables)
{
    std::size_t next = 0;
    for (std::size_t bus = 0; bus < cables.size(); bus++)
        if (config.twx1Bus(static_cast<int>(bus)) && cables[bus] != nullptr) {
            host::TwinaxCable* cable = twinaxCables_[next++].get();
            if (config.portScanned(static_cast<int>(bus))) microcode.twinaxCabling().plugCable(static_cast<int>(bus), cable);
        }
    for (int bus = 0; bus < configuration::EmulatorConfig::kTwinaxBuses; bus++)
        if (config.twx1Bus(bus) && !config.portScanned(bus))
            host::print("twx1 {}: not plugged in; the work station controller serves ports 0 to {}\n", bus,
                       configuration::EmulatorConfig::kMicrocodeStationPorts - 1);
    for (const auto& s : config.stations)
        if (!config.twx1Bus(s.port) && !config.portScanned(s.port))
            host::print("station {}: not plugged in; the work station controller serves ports 0 to {}\n", s.id(),
                       configuration::EmulatorConfig::kMicrocodeStationPorts - 1);
    // A bus given to TWX1 has no station of ours, the console included.
    for (auto& ws : stations_)
        if (config.servesPort(ws->port())) plugTwinaxDisplay(microcode, *ws);
    for (auto& p : printers_)
        if (config.servesPort(p->port())) plugTwinaxPrinter(microcode, *p);
}

void Machine::plugTwinaxDisplay(processors::microcode::MicrocodeControlProcessor& microcode, devices::VirtualWorkstation& ws)
{
    using Station = processors::microcode::TwinaxDisplayStation;
    const int port = ws.port();
    const int address = ws.address();
    auto station = std::make_unique<Station>(static_cast<uint8_t>(address));
    auto host = std::make_unique<TwinaxDisplayHost>(*station, ws.backend());
    host->setCablePosition(static_cast<uint8_t>(port << 4 | address));
    // A reset builds the bus couplers anew: look the first one up each time.
    host->setControllerStorage([&microcode](uint16_t at) -> uint16_t {
        const auto& couplers = microcode.busCouplers();
        return couplers.empty() ? uint16_t{0} : couplers.front()->controller().controlStore().word(at);
    });
    // `trace ws`: each message the controller sends the station.
    station->setMessageLog([this] { return trace.on(monitor::TraceWs); },
                           [this, &microcode, port, address](const std::vector<uint8_t>& sent,
                                                             const std::vector<processors::microcode::TwinaxFrame>& answer) {
                               trace.ws("twinax {} {}: {} [{}]", port, address, Station::messageText(sent, answer),
                                        microcode.state().instructions);
                           });
    microcode.twinaxCabling().plug(port, address, station.get());
    twinaxDisplays_.push_back({&ws, std::move(station), std::move(host)});
}

const Machine::TwinaxDisplay* Machine::twinaxDisplay(const devices::VirtualWorkstation& ws) const
{
    for (const TwinaxDisplay& d : twinaxDisplays_)
        if (d.workstation == &ws) return &d;
    return nullptr;
}

const Machine::TwinaxDisplay* Machine::twinaxConsoleDisplay() const
{
    for (const TwinaxDisplay& d : twinaxDisplays_)
        if (d.workstation->isConsole() && d.workstation->backend().isConsoleAttachment()) return &d;
    return nullptr;
}

processors::microcode::TwinaxDisplayStation* Machine::twinaxConsole() const
{
    const TwinaxDisplay* d = twinaxConsoleDisplay();
    return d != nullptr ? d->station.get() : nullptr;
}

TwinaxDisplayHost* Machine::twinaxConsoleHost() const
{
    const TwinaxDisplay* d = twinaxConsoleDisplay();
    return d != nullptr ? d->host.get() : nullptr;
}

// A printer is on the cable and switched on whatever its output, so the
// controller finds it.
void Machine::plugTwinaxPrinter(processors::microcode::MicrocodeControlProcessor& microcode, devices::VirtualPrinter& printer)
{
    using Station = processors::microcode::TwinaxPrinterStation;
    const int port = printer.port();
    const int address = printer.address();
    auto host = std::make_unique<TwinaxPrinterHost>(printer, TwinaxPrinterHost::deviceIdFor(printer.deviceCode()));
    Station& station = host->station();
    station.setMessageLog([this] { return trace.on(monitor::TraceWs); },
                          [this, &microcode, port, address](const std::vector<uint8_t>& sent,
                                                            const std::vector<processors::microcode::TwinaxFrame>& answer) {
                              trace.ws("twinax {} {}: {} [{}]", port, address, Station::messageText(sent, answer),
                                       microcode.state().instructions);
                          });
    microcode.twinaxCabling().plug(port, address, &station);
    twinaxPrinters_.push_back(std::move(host));
}

const TwinaxPrinterHost* Machine::twinaxPrinter(const devices::VirtualPrinter& printer) const
{
    for (const auto& host : twinaxPrinters_)
        if (&host->printer() == &printer) return host.get();
    return nullptr;
}

// A TWX1 bus on the native control storage model: any of its addresses may
// have a display or a printer, whatever the definition declares.
void Machine::addTwinaxBus(int bus, host::TwinaxCable* cable)
{
    std::array<devices::TwinaxController::Address, devices::TwinaxController::kAddresses> addresses;
    for (int a = 0; a < devices::TwinaxController::kAddresses; a++) {
        configuration::StationConfig s;
        s.port = bus;
        s.address = a;
        if (bus == 0 && a == 0) s.role = "console";
        bool declared = false;
        for (const auto& given : config.stations) {
            if (given.port != bus || given.address != a) continue;
            s = given;
            declared = true;
        }
        // The display model at an address declared a printer is still a display.
        const bool printerDeclared = s.isPrinter();
        if (printerDeclared) s.role = "display";
        // The station model's host end, which nothing here connects to.
        auto idle = std::make_unique<host::WorkstationBackend>("127.0.0.1", 0, "station " + s.id(), &trace, [] {});
        auto display = std::make_unique<devices::TwinaxWorkstation>(s, declared, *idle, trace, [this] { signalNativeEvent(); });
        media_->attachDisplay(s, std::move(idle));
        auto printer = std::make_unique<devices::TwinaxPrinter>(s.id(), trace);
        devices_->addCableAddress(*display, *printer, printerDeclared);
        addresses[static_cast<std::size_t>(a)] = {display.get(), printer.get()};
        twinaxAddresses_.push_back({display.get(), std::move(printer)});
        stations_.push_back(std::move(display));
    }
    if (cable != nullptr)
        twinaxControllers_.push_back(std::make_unique<devices::TwinaxController>(*cable, bus, addresses, trace));
}

Machine::~Machine()
{
    // The controllers' threads use the station models and the doorbell.
    twinaxControllers_.clear();
    // The station models go first, then the backends the machine created
    // for them, displays before printers.  All of it happens before the
    // native-event doorbell is destroyed (it is declared first, so it goes
    // last): a backend's host threads ring that doorbell until the backend
    // is gone.  A session-owned backend is merely let go.
    if (auto* microcode = dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(csp_.get()))
        microcode->twinaxCabling() = {};
    twinaxDisplays_.clear();
    twinaxPrinters_.clear();
    stations_.clear();
    printers_.clear();
    twinaxAddresses_.clear();
    media_->releaseStationBackends();
}

bool Machine::twinaxClientConnected() const
{
    return std::any_of(twinaxCables_.begin(), twinaxCables_.end(), [](const auto& c) { return c->connected(); });
}

bool Machine::runsInRealTime() const
{
    const auto* microcode = dynamic_cast<const processors::microcode::MicrocodeControlProcessor*>(csp_.get());
    const processors::microcode::LineCard* card = microcode != nullptr ? microcode->lineCard() : nullptr;
    return card != nullptr && card->line() != nullptr && card->line()->live();
}

processors::controlstorage::As36ControlStorageProcessor& Machine::nativeControlStorage()
{
    if (auto* native = csp_->nativeModel()) return *native;
    throw std::runtime_error(fmt::format(
        "this needs the native control storage model; the {} CSP ({}) does not have it",
        csp_->modelName(), configuration::cspKindName(csp_->kind())));
}

devices::VirtualWorkstation* Machine::findStation(const std::string& id)
{
    for (auto& s : stations_)
        if (s->id() == id) return s.get();
    return nullptr;
}

devices::VirtualPrinter* Machine::findPrinter(const std::string& id)
{
    for (auto& p : printers_)
        if (p->id() == id) return p.get();
    return nullptr;
}

void Machine::startListeners()
{
    for (auto& c : twinaxControllers_) c->start();
    // The multiplexer and the GUI's terminals are owned by the monitor
    // chassis and outlive the machine, so a client can attach before power-on
    // and still be present when the guest IPLs.  What belongs to the machine
    // is only this: a station one of them serves does NOT open its own
    // listener, and one that `terminal multiplex` took it from says so rather
    // than quietly not existing.  A bus given to TWX1 has no stations of
    // ours, so nothing on it listens either way.
    for (auto& s : stations_) {
        const configuration::StationRoute route = config.routeOf(s->configuration(), guiTerminals_);
        if (route == configuration::StationRoute::Listener)
            s->start();
        else if (route == configuration::StationRoute::Multiplex && config.followsMultiplexSwitch(s->configuration()) &&
                 !s->isConsole() && s->backend().port() != 0)
            host::print("station {}: per-station listener disabled; terminal multiplex is on\n", s->id());
    }
    // Printers are untouched: a different 5250 family with different record
    // framing, and multiplexed printer attachment is not implemented.
    for (auto& p : printers_)
        if (config.servesPort(p->port())) p->start();
}

std::vector<host::MultiplexStationView> Machine::multiplexStations()
{
    return stationViews(configuration::StationRoute::Multiplex);
}

std::vector<host::MultiplexStationView> Machine::guiStations() { return stationViews(configuration::StationRoute::Gui); }

std::vector<host::MultiplexStationView> Machine::stationViews(configuration::StationRoute route)
{
    std::vector<devices::VirtualWorkstation*> ordered;
    for (auto& s : stations_) ordered.push_back(s.get());
    std::stable_sort(ordered.begin(), ordered.end(), [](const devices::VirtualWorkstation* x, const devices::VirtualWorkstation* y) {
        return x->port() != y->port() ? x->port() < y->port() : x->address() < y->address();
    });
    std::vector<host::MultiplexStationView> view;
    for (auto* s : ordered) {
        if (config.routeOf(s->configuration(), guiTerminals_) != route) continue;
        host::MultiplexStationView v;
        v.id = s->id();
        v.isConsole = s->isConsole();
        v.available = s->isConsole() ? !s->backend().consoleClientAttached() : !s->backend().attached();
        v.backend = &s->backend();
        view.push_back(v);
    }
    return view;
}

void Machine::signalNativeEvent()
{
    {
        std::lock_guard<std::mutex> lock(nativeEventGate_);
        nativeEventSet_ = true;
        hostWork_.raise();
    }
    nativeEvent_.notify_one();
}

bool Machine::waitForNativeEvent(int milliseconds)
{
    std::unique_lock<std::mutex> lock(nativeEventGate_);
    if (milliseconds < 0) {
        nativeEvent_.wait(lock, [this] { return nativeEventSet_; });
    } else if (!nativeEvent_.wait_for(lock, std::chrono::milliseconds(milliseconds), [this] { return nativeEventSet_; })) {
        return false;
    }
    // Auto-reset: one wait consumes one signal.
    nativeEventSet_ = false;
    return true;
}

bool Machine::nativeEventPending()
{
    std::lock_guard<std::mutex> lock(nativeEventGate_);
    return nativeEventSet_;
}

void Machine::readVtocs()
{
    systemVtoc_ = storage::Vtoc::readSystem(media_->disk());
    userVtoc_ = storage::Vtoc::readUser(media_->disk());
    vtocsRead_ = true;
}

const storage::VtocEntry* Machine::find(const std::string& name) const
{
    const std::string want = bareName(name);
    for (const auto& l : systemVtoc_)
        if (bareName(l.name) == want) return &l;
    for (const auto& l : userVtoc_)
        if (bareName(l.name) == want) return &l;
    return nullptr;
}

std::vector<std::string> Machine::mediaLines() const
{
    std::vector<std::string> lines;
    const storage::DiskBackend& disk = media_->disk();
    lines.push_back("Drive 1: " + std::filesystem::path(disk.path()).filename().string() + "  " +
                    sizeText(disk.sectorCount() * storage::DiskBackend::kSectorBytes) + modeSuffix(disk.mode()));
    if (const storage::DisketteBackend* diskette = media_->diskette.medium())
        lines.push_back("Diskette: " + std::filesystem::path(diskette->path()).filename().string() + "  " +
                        storage::DisketteBackend::sizeText(diskette->geometry().totalBytes()) + (diskette->readOnly() ? " readonly" : ""));
    if (const storage::ITapeBackend* tape = media_->tape.medium()) {
        std::string path = tape->path();
        while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.pop_back();
        lines.push_back("Tape: " + std::filesystem::path(path).filename().string() + "  " + tape->volumeId() +
                        (tape->readOnly() ? " readonly" : ""));
    }
    return lines;
}

void Machine::endDisplaySessions(const std::string& why)
{
    for (auto& s : stations_)
        s->endSession(why);
}

void Machine::reset()
{
    // An IPL ends whatever session the attached displays were showing.
    endDisplaySessions("IPL");
    // That cleared the screens; a twinax display's host paints the whole
    // station screen again at the next poll.
    for (TwinaxDisplay& d : twinaxDisplays_) d.host->forgetShown();
    // Then the processors' own power-on sequence, whose order is the control
    // processor's.
    csp_->powerOnReset([this] { scheduler.clear(); });
    hostWork_.raise();
}

}  // namespace sim36::machine

namespace sim36::machine {

bool Machine::restorePrinters(const monitor::MachineSnapshot::RuntimeState& s, std::string& failure)
{
    for (const auto& saved : s.printers) {
        devices::VirtualPrinter* printer = findPrinter(saved.id);
        if (printer == nullptr) {
            failure = "checkpoint printer " + saved.id + " is absent";
            return false;
        }
        printer->restoreCheckpoint(saved.pubAddress, saved.outputStreams, saved.outputBytes,
                                   saved.hasLastOutput ? &saved.lastOutput : nullptr);
        host::PrinterBackend::HostState host;
        host.console.cells = saved.carriageCells;
        host.console.column = saved.carriageColumn;
        host.console.line = saved.carriageLine;
        host.console.ideographic = saved.carriageIdeographic;
        host.console.pending = saved.carriagePending;
        host.job = saved.job;
        host.printed = saved.printed;
        printer->backend().restoreHostState(host);
    }
    return true;
}

bool Machine::restoreCheckpoint(const monitor::MachineSnapshot::RuntimeState& s, std::string& failure)
{
    // A microcode CSP machine's record goes back whole into its control
    // processor, which powers on first (docs/hardware-csp.md section 10).
    auto* microcode = dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(csp_.get());
    if (s.microcode != (microcode != nullptr)) {
        failure = fmt::format("the checkpoint is a {} machine's, and this machine's control storage processor is {}",
                              s.microcode ? "microcode CSP" : "native control storage model", csp_->modelName());
        return false;
    }
    if (microcode != nullptr) {
        scheduler.clear();
        try {
            microcode->restoreCheckpoint(s.microcodeRecord);
        } catch (const std::exception& e) {
            failure = e.what();
            return false;
        }
        return restorePrinters(s, failure);
    }
    if (s.main.size() != static_cast<std::size_t>(state.backingBytes())) {
        failure = "checkpoint main-storage size does not match its machine definition";
        return false;
    }
    // A checkpoint carries the native model's own state; only that model
    // can take it back.
    auto* native = csp_->nativeModel();
    if (native == nullptr) {
        failure = fmt::format("checkpoint restore needs the native control storage model; this machine has the {} CSP",
                              csp_->modelName());
        return false;
    }
    scheduler.clear();
    if (!native->restoreCheckpointMemory(s.main, s.currentTaskBlock, s.currentRequestBlock, failure)) return false;

    for (std::size_t i = 0; i < 128 && i < s.atr.size(); i++) state.atr[i] = s.atr[i];
    state.cycles = s.cycles;
    state.restoreM36Src(s.m36Src);
    MspRegisters& r = state.msp;
    r.iar = s.iar;
    r.arr = s.arr;
    r.xr1 = s.xr1;
    r.xr2 = s.xr2;
    for (int i = 0; i < 8; i++) r.wr[i] = s.wr[i];
    r.loadPsr(s.psr);
    r.pactDir = s.pactDir;
    r.pactXr1 = s.pactXr1;
    r.pactXr2 = s.pactXr2;
    r.pactIar = s.pactIar;
    r.pactReg = s.pactReg;
    r.pactAtr = s.pactAtr;
    r.pactCsp = s.pactCsp;
    r.setPmr(s.pmr);
    r.cmr = s.cmr;
    msp().restoreCheckpoint(s.stopped, s.stopReason, s.instructions, s.atPreemptionPoint);
    scheduler.restoreClock(s.schedulerNow);
    // Machine time continues from the save, so the native timers the
    // control storage restores below keep their remaining intervals, and
    // the guest's time of day continues from its saved epoch.
    state.clock.restore(s.clock);
    if (!native->restoreCheckpoint(s.csp, failure)) return false;
    if (!devices_->restorePendingCheckpoint(s.devices, failure)) return false;

    for (const auto& saved : s.stations) {
        devices::VirtualWorkstation* ws = findStation(saved.id);
        if (ws == nullptr) {
            failure = "checkpoint station " + saved.id + " is absent";
            return false;
        }
        ws->restoreCheckpoint(saved.tubAddress, static_cast<devices::WorkstationOutputMode>(saved.outputMode),
                              static_cast<devices::PutWithInviteReadMode>(saved.inviteReadMode), saved.inviteOutstanding,
                              saved.activeReadMode, saved.outputStreams, saved.outputBytes, saved.inputRecords,
                              saved.hasLastOutput ? &saved.lastOutput : nullptr);
        ws->deviceDisplay().restoreState(saved.deviceDisplay);
        // After the read is re-armed above: the console's image then goes to
        // a client with the keyboard state the guest left it in.
        if (saved.hasConsole && ws->backend().isConsoleAttachment()) ws->backend().restoreConsoleCheckpoint(saved.console);
        ws->repaintFromImage();
    }
    if (!restorePrinters(s, failure)) return false;

    if (s.hasTapePosition) {
        storage::ITapeBackend* tape = media_->tape.medium();
        if (tape == nullptr) {
            failure = "cannot restore checkpoint tape position: no tape is mounted";
            return false;
        }
        std::string tapeFailure;
        if (!storage::restoreTapePosition(*tape, s.tapePosition, tapeFailure)) {
            failure = "cannot restore checkpoint tape position: " + tapeFailure;
            return false;
        }
    }
    // What the terminals hold is not the checkpoint's: look at them afresh.
    hostWork_.raise();
    failure.clear();
    return true;
}

}  // namespace sim36::machine
