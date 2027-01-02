#include "Monitor/SimulatorSession.h"
#include <filesystem>
#include "Monitor/PanicDump.h"
#include "Monitor/MachineSnapshot.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>

#include <fmt/format.h>

#include "Configuration/ConfigError.h"
#include "Configuration/IplSourceTable.h"
#include "Configuration/SettingRules.h"
#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Host/SnusnuLink.h"
#include "Host/HostClock.h"
#include "Machine/ModelDetection.h"
#include "Monitor/CommandLine.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/MediaInspection.h"
#include "Monitor/SnapshotInspection.h"
#include "Storage/BlankMedia.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "Storage/FileNotFoundError.h"
#include "Storage/TapeBackendFactory.h"
#include "Storage/TapeManifest.h"
#include "Storage/Vtoc.h"

namespace sim36::monitor {

using configuration::EmulatorConfig;
using configuration::StationConfig;
using configuration::StationRoute;
using configuration::TapeConfig;
namespace settings = configuration::settings;

namespace {

void need(const std::vector<std::string>& a, std::size_t count, const std::string& usage)
{
    if (a.size() < count) throw MonitorError(usage);
}

bool eq(const std::string& a, const char* b) { return equalsIgnoreCase(a, b); }

std::string normal(const std::string& value)
{
    std::string s = toLower(value);
    for (char& c : s) if (c == '_') c = '-';
    return s;
}

// A decimal integer: optional sign and decimal digits over the whole string.
int parseInt(const std::string& value)
{
    std::string s = value;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::size_t i = 0;
    if (!s.empty() && (s[0] == '+' || s[0] == '-')) i = 1;
    if (i == s.size()) throw MonitorError(fmt::format("'{}' is not a decimal number", value));
    for (std::size_t k = i; k < s.size(); ++k)
        if (!std::isdigit(static_cast<unsigned char>(s[k])))
            throw MonitorError(fmt::format("'{}' is not a decimal number", value));
    // Overflow past 32 bits is refused with its own message.
    long long n = 0;
    for (std::size_t k = i; k < s.size(); ++k) {
        n = n * 10 + (s[k] - '0');
        if (n > 21474836480LL) break;
    }
    if (s[0] == '-') n = -n;
    if (n > 2147483647LL || n < -2147483648LL)
        throw MonitorError(fmt::format("'{}' is outside the 32-bit integer range", value));
    return static_cast<int>(n);
}

int parseHex(const std::string& value)
{
    std::string s = value;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    if (s.empty()) throw MonitorError(fmt::format("'{}' is not a hexadecimal number", value));
    for (char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            throw MonitorError(fmt::format("'{}' is not a hexadecimal number", value));
    if (s.size() > 8) throw MonitorError(fmt::format("'{}' is outside the 32-bit integer range", value));
    unsigned long v = std::strtoul(s.c_str(), nullptr, 16);
    if (v > 0x7FFFFFFFUL) throw MonitorError(fmt::format("'{}' is outside the 32-bit integer range", value));
    return static_cast<int>(v);
}

bool parseBool(const std::string& value)
{
    if (eq(value, "on") || eq(value, "yes") || eq(value, "true") || value == "1") return true;
    if (eq(value, "off") || eq(value, "no") || eq(value, "false") || value == "0") return false;
    throw MonitorError("boolean value is on or off");
}

bool parseMode(const std::string& value)
{
    if (eq(value, "ro") || eq(value, "readonly")) return true;
    if (eq(value, "rw") || eq(value, "writable")) return false;
    throw MonitorError("medium mode is ro, rw, or (disk0 only) overlay");
}

void parseStationId(const std::string& id, int& port, int& address)
{
    // -1 is out of range, so it gives the words of the rule.
    auto fail = []() { throw MonitorError(settings::stationIdRefusal(-1, -1)); };
    std::size_t dot = id.find('.');
    if (dot == std::string::npos || id.find('.', dot + 1) != std::string::npos) fail();
    auto tryParse = [](const std::string& s, int& out) {
        if (s.empty()) return false;
        std::size_t i = (s[0] == '+' || s[0] == '-') ? 1 : 0;
        if (i == s.size()) return false;
        for (std::size_t k = i; k < s.size(); ++k)
            if (!std::isdigit(static_cast<unsigned char>(s[k]))) return false;
        long long n = std::strtoll(s.c_str(), nullptr, 10);
        if (n > 2147483647LL || n < -2147483648LL) return false;
        out = static_cast<int>(n);
        return true;
    };
    if (!tryParse(id.substr(0, dot), port) || !tryParse(id.substr(dot + 1), address) ||
        !settings::isStationId(port, address))
        fail();
}

void setListen(StationConfig& s, const std::string& value)
{
    if (eq(value, "off")) s.listenPort = 0;
    else if (!settings::parseEndpoint(value, 0, s.listenHost, s.listenPort))
        throw MonitorError(settings::stationListenRefusal({}, 0));
}

// Throw a rule's refusal, if there is one.
void refuse(const std::string& refusal, const std::string& prefix = {})
{
    if (!refusal.empty()) throw MonitorError(prefix + refusal);
}

std::string fullPath(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(path, ec);
    if (ec) return path;
    return p.lexically_normal().string();
}

std::string fileName(const std::string& path)
{
    return std::filesystem::path(path).filename().string();
}

// A startup file whose first meaningful line begins with '[' is a legacy INI
// definition; everything else is a monitor command file.
bool looksLikeLegacyConfig(const std::string& path)
{
    std::ifstream in(path);
    if (!in) throw storage::FileNotFoundError::forPath(path);
    std::string raw;
    while (std::getline(in, raw)) {
        std::size_t b = 0;
        while (b < raw.size() && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
        if (b == raw.size() || raw[b] == '#' || raw[b] == ';') continue;
        return raw[b] == '[';
    }
    return false;
}

}  // namespace

SimulatorSession::SimulatorSession() = default;

std::unique_ptr<SimulatorSession> SimulatorSession::open(const std::string& file, bool guiTerminals)
{
    if (!file.empty() && looksLikeLegacyConfig(file))
        return std::make_unique<SimulatorSession>(EmulatorConfig::load(file), guiTerminals);
    auto session = std::make_unique<SimulatorSession>();
    session->setGuiTerminals(guiTerminals);
    if (!file.empty()) session->executeFile(file, false);
    session->activateConfiguredServices();
    return session;
}

std::unique_ptr<SimulatorSession> SimulatorSession::open(const std::string& file, bool guiTerminals,
                                                         std::exception_ptr& stopped)
{
    if (!file.empty() && looksLikeLegacyConfig(file)) return open(file, guiTerminals);
    auto session = std::make_unique<SimulatorSession>();
    session->setGuiTerminals(guiTerminals);
    try {
        if (!file.empty()) session->executeFile(file, false);
    } catch (const std::exception&) {
        stopped = std::current_exception();
    }
    session->activateConfiguredServices();
    return session;
}

SimulatorSession::SimulatorSession(EmulatorConfig definition, bool guiTerminals)
    : definition_(std::move(definition))
{
    setGuiTerminals(guiTerminals);
    definition_.applyDefaultStationsIfNoneDeclared();
    if (!definition_.volumePath.empty()) reportVolume(definition_.volumePath);
    activated_ = true;
    reconcileListeners();
    reconcileAccess();
    reconcileTwx1();
    publishView();
}

SimulatorSession::~SimulatorSession()
{
    localTerminals_.reclaim();
    if (multiplexer_) multiplexer_->reclaim();
    multiplexer_.reset();
    if (machine_) releaseMachine();
    disposeStationBackends();
}

void SimulatorSession::activateConfiguredServices()
{
    // A command file that declares any stations defines the whole station
    // set.  If it declares none, expose the built-in seven-station controller
    // before listeners and pre-IPL configuration views are activated.
    definition_.applyDefaultStationsIfNoneDeclared();
    activated_ = true;
    reconcileListeners();
    reconcileAccess();
    reconcileTwx1();
    publishView();
    reportGuiFallback(false);
    publishView();
}

bool SimulatorSession::inputRedirected() const { return !host::OperatorIo::current().interactive(); }

void SimulatorSession::executeFile(const std::string& path, bool echo)
{
    const std::string resolved = resolvePath(path);
    const std::string key = fullPath(resolved);
    std::ifstream in(key);
    if (!in) throw storage::FileNotFoundError::forPath(key);
    if (!activeFiles_.insert(key).second) throw MonitorError("recursive command file: " + key);
    sourceDirectories_.push_back(std::filesystem::path(key).parent_path());
    try {
        int lineNo = 0;
        std::string line;
        while (std::getline(in, line)) {
            ++lineNo;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (host::OperatorIo::current().cancellation().cancelled())
                throw host::Cancelled(fmt::format("{}:{}: cancelled", key, lineNo));
            if (echo) host::print("{}{}\n", kPrompt, CommandRegistry::redactCommandLine(line));
            try {
                execute(line);
            } catch (const CommandFileError&) {
                throw;
            } catch (const host::Cancelled& e) {
                throw host::Cancelled(fmt::format("{}:{}: {}", key, lineNo, e.what()));
            } catch (const host::TaskError& e) {
                throw CommandFileError(key, lineNo, e.what(), e.failure());
            } catch (const std::exception& e) {
                throw CommandFileError(key, lineNo, e.what());
            }
            if (quitRequested_) break;
        }
    } catch (...) {
        sourceDirectories_.pop_back();
        activeFiles_.erase(key);
        throw;
    }
    sourceDirectories_.pop_back();
    activeFiles_.erase(key);
    reportGuiFallback(!activeFiles_.empty());
}

void SimulatorSession::execute(const std::string& line)
{
    executeTokens(CommandLine::tokenize(line));
}

void SimulatorSession::executeTokens(std::vector<std::string> a)
{
    if (a.empty()) return;
    a = CommandRegistry::canonicalize(std::move(a));
    // With a guest thread owning the machine, every command that touches
    // machine state runs on that thread at its next safe boundary, so a
    // live `send console` sees exactly what a scripted one sees.  Host
    // control verbs (`stop`, `wait`, `quit`, ...) stay on the monitor
    // thread.
    if (monitor_ && monitor_->shouldMarshal() && !CommandRegistry::isHostControl(a)) {
        const Args copy = a;
        monitor_->runOnGuestThread([this, &copy] { executeAndPublish(copy); });
        return;
    }
    executeAndPublish(a);
}

void SimulatorSession::executeAndPublish(const Args& a)
{
    try {
        executeTokensCore(a);
    } catch (...) {
        // A refused command may have changed part of what it names.
        publishView();
        throw;
    }
    publishView();
}

// A guest thread owns the machine, and this is not that thread.
bool SimulatorSession::guestOwnsMachine() const { return monitor_ && monitor_->shouldMarshal(); }

void SimulatorSession::executeTokensCore(const Args& a)
{
    if (a.empty()) return;
    const std::string verb = toLower(a[0]);
    const Command* command = CommandRegistry::find(verb);
    if (command == nullptr) throw MonitorError(CommandRegistry::unknownCommandMessage(a));

    if (verb == "quit") { quitRequested_ = true; return; }
    if (verb == "panic") { panic(a); return; }
    if (verb == "help") { CommandRegistry::printHelp(); return; }
    if (verb == "do") {
        need(a, 2, "do <command-file>");
        executeFile(a[1], true);
        return;
    }
    if (verb == "reset" && a.size() > 1 && eq(a[1], "station")) { resetStation(a); return; }
    if (verb == "reset") { resetMachine(a); return; }
    if (verb == "disconnect") { disconnect(a); return; }
    const std::string object = a.size() > 1 ? toLower(a[1]) : "";
    if (object == "snapshot" && (verb == "show" || verb == "dump" || verb == "save" || verb == "load" || verb == "extract")) {
        snapshot(a);
        return;
    }
    if (verb == "fetch" || (object == "firmware" && (verb == "show" || verb == "load" || verb == "extract"))) {
        firmwareCommand(a);
        return;
    }
    if (verb == "show" && (a.size() < 2 || !CommandRegistry::isShowTarget(a[1])))
        throw MonitorError(a.size() < 2
            ? std::string("show what? config|devices|status|disk0|cpu|... - 'help' lists them")
            : "unknown show target '" + a[1] + "'");
    if (verb == "show" && a.size() > 1 && eq(a[1], "devices")) {
        if (a.size() != 2) throw MonitorError("show devices");
        host::print("{}", ConfigurationRenderer::renderDevices(definition_));
        return;
    }
    if (verb == "show" && a.size() > 1 && eq(a[1], "config")) {
        if (a.size() != 2) throw MonitorError("show config");
        host::print("{}", ConfigurationRenderer::renderHuman(definition_, machineConstructed()));
        return;
    }
    if (verb == "show" && a.size() > 1 && eq(a[1], "machine")) {
        if (a.size() != 2) throw MonitorError("show machine");
        host::print("{}", ConfigurationRenderer::renderMachine(definition_));
        return;
    }
    const bool storage = object == "main" || object == "cs" || object.rfind("cs:", 0) == 0;
    if (verb == "save" && !storage) {
        if (object != "config")
            throw MonitorError("save config stdout|<file> [--force] | save snapshot <file> | save main|cs[:c0] <file>");
        saveConfig(a);
        return;
    }
    if (verb == "load" && !storage && object != "member") {
        // `load <library> <member>` named no object.
        if (a.size() == 3) throw MonitorError(fmt::format("load {}: use 'load member <library> <member>'", a[1]));
        throw MonitorError("load snapshot|firmware|main|cs[:c0]|member ...");
    }
    if (verb == "extract" && object != "diskette0" && object != "lib")
        throw MonitorError("extract snapshot|diskette0|lib|firmware ...");
    if (verb == "show" && a.size() > 1 && eq(a[1], "status")) {
        if (a.size() != 2) throw MonitorError("show status");
        showStatus();
        return;
    }
    if (verb == "show" && a.size() > 1 && eq(a[1], "terminal")) {
        if (a.size() != 2) throw MonitorError("show terminal");
        showTerminals();
        return;
    }
    if (verb == "get") {
        if (a.size() == 2 && eq(a[1], "terminal")) getTerminalConfiguration();
        else throw MonitorError(a.size() < 2
            ? std::string("get what? terminal")
            : "unknown get target '" + a[1] + "'; use 'get terminal'");
        return;
    }
    if (verb == "set" && a.size() > 1 && eq(a[1], "autoinstall")) {
        setAutoinstall(a);
        return;
    }
    if (verb == "set" && a.size() > 1 && eq(a[1], "firmware")) {
        setFirmware(a);
        return;
    }
    if (verb == "set" && a.size() > 1 &&
        !(object == "tape0" && a.size() > 2 && eq(a[2], "wrap")) &&
        (eq(a[1], "machine") || eq(a[1], "disk0") || eq(a[1], "diskette0") ||
         eq(a[1], "tape0") || eq(a[1], "station") || eq(a[1], "terminal") ||
         CommandRegistry::commLineNumber(a[1]) != 0)) {
        setDefinition(a);
        return;
    }
    if (verb == "remove" && a.size() > 1 && eq(a[1], "station")) { removeStation(a); return; }
    if ((verb == "attach" || verb == "detach") && !(verb == "attach" && object == "tu")) { media(a); return; }
    if (verb == "create") { createMedia(a); return; }
    if (verb == "autoinstall") { autoinstall(a); return; }
    if (verb == "savf") { saveFileCommand(a); return; }
    if (verb == "trace" && !machineConstructed()) {
        if (object == "workstation" || object == "wscontract")
            throw MonitorError(fmt::format("'trace {}' requires a constructed machine; use 'ipl pause' first", object));
        if (a.size() == 1) {
            host::print("trace is {}\n", traceFlagsToString(startingTrace()));
        } else {
            std::string joined;
            for (std::size_t i = 1; i < a.size(); ++i) {
                if (i != 1) joined += ",";
                joined += a[i];
            }
            try {
                pendingTrace_ = eq(a[1], "off") ? TraceNone : parseTraceFlags(joined);
            } catch (const std::invalid_argument& e) {
                throw MonitorError(e.what());
            }
            // Listener and multiplexer sessions live outside Machine and may
            // already exist before IPL.  Keep their tracers in step with the
            // pending machine trace so transport negotiation can be captured
            // while diagnosing clients that never reach a workstation.
            traceChosen_ = true;
            listenerTrace_.flags.store(pendingTrace_);
            multiplexerTrace_.flags.store(pendingTrace_);
            host::print("trace = {} (applies at next IPL)\n", traceFlagsToString(pendingTrace_));
        }
        return;
    }
    if (verb == "show" && object == "stations" && !machineConstructed()) { showConfigurableStations(); return; }

    if (verb == "export" && a.size() == 3 && eq(a[1], "diskette0")) {
        // An existing file is replaced only on confirmation, as `create`
        // replaces an image.
        const std::string out = resolvePath(a[2]);
        std::error_code ec;
        if (std::filesystem::exists(out, ec)) {
            if (!confirm(out + " exists and will be replaced. Continue?",
                         "export diskette0: " + out + " exists; use --yes to replace it")) {
                host::print("export cancelled\n");
                return;
            }
            Args confirmed = a;
            confirmed.push_back("--yes");
            executeTokensCore(confirmed);
            return;
        }
    }

    // Media inspection reads the attached images without a machine.
    if (!machineConstructed() && media::inspectAttached(definition_, resolveRuntimePaths(a))) return;
    if (verb == "ipl") {
        const std::string source = std::exchange(iplSource_, std::nullopt).value_or(definition_.iplSourceName);
        if (!machineConstructed()) constructMachineFrom(source);
        else if (!guestOwnsMachine()) machine_->config.iplSourceName = source;
    }
    if (!machineConstructed()) {
        if (verb == "show") {
            if (a.size() > 1 && CommandRegistry::isMachineShowTarget(a[1]))
                throw MonitorError("'show " + a[1] +
                                   "' requires a constructed machine; use 'ipl' or 'ipl pause' first");
            throw MonitorError(a.size() < 2
                ? std::string("show what? config|status|terminal (guest-state views require IPL)")
                : "unknown show target '" + a[1] + "'; use 'show status', "
                  "'show terminal', or 'show config'");
        }
        if (verb == "set") {
            std::string target = a.size() > 1 ? toLower(a[1]) : "";
            for (const char* r : {"iar", "xr1", "xr2", "arr", "psr", "pxr1", "pxr2",
                                  "pdir", "piar", "wr4", "wr5", "wr6", "wr7", "csp", "panel", "tape0", "wsconfig",
                                  "wsaid", "wsoc", "wsuser"})
                if (target == r || (std::string(r) == "csp" && target.rfind("csp:", 0) == 0))
                    throw MonitorError("'set " + target + "' requires a constructed machine; use 'ipl pause' first");
            throw MonitorError(a.size() < 2 ? std::string("set what? machine|station|terminal|line<n>")
                : "unknown set target '" + a[1] + "'; use machine, station, terminal, or line1..line8");
        }
        if (command->lifecycle == Lifecycle::Machine)
            throw MonitorError("'" + a[0] + "' requires a constructed machine; use 'ipl' or 'ipl pause' first");
        if (verb == "save" || verb == "load" || verb == "attach")
            throw MonitorError(fmt::format("'{} {}' requires a constructed machine; use 'ipl' or 'ipl pause' first", verb, object));
        throw MonitorError("command '" + a[0] + "' is incomplete or unavailable before IPL - try help");
    }

    monitor_->executeTokens(resolveRuntimePaths(a));
}

std::vector<std::string> SimulatorSession::resolveRuntimePaths(const Args& a) const
{
    std::vector<std::string> b = a;
    const std::string v = toLower(b[0]);
    // `cs` or `cs:<selector>` names control storage.
    auto controlStorage = [&](const std::string& t) { return eq(t, "cs") || toLower(t).rfind("cs:", 0) == 0; };
    if ((v == "load" || v == "save") && b.size() > 2 && (eq(b[1], "main") || controlStorage(b[1])))
        b[2] = resolvePath(b[2]);
    else if (v == "set" && b.size() > 3 && (eq(b[1], "csp") || toLower(b[1]).rfind("csp:", 0) == 0) &&
             eq(b[2], "symbols") && !eq(b[3], "off"))
        b[3] = resolvePath(b[3]);
    else if (v == "export" && b.size() > 2) b[2] = resolvePath(b[2]);
    else if (v == "extract" && b.size() > 3 && eq(b[1], "diskette0")) b[3] = resolvePath(b[3]);
    else if (v == "extract" && b.size() > 4 && eq(b[1], "lib")) b[4] = resolvePath(b[4]);
    else if (v == "test" && b.size() > 2) b[2] = resolvePath(b[2]);
    else if (v == "write" && b.size() > 2 && !b[2].empty() && b[2][0] == '@') b[2] = "@" + resolvePath(b[2].substr(1));
    return b;
}

void SimulatorSession::constructMachine(bool detectModel)
{
    if (machine_) throw MonitorError("machine is already constructed");
    // A configuration that declares no stations gets the default
    // seven-station controller; declaring any station opts out entirely.
    definition_.applyDefaultStationsIfNoneDeclared();
    reportGuiFallback(false);
    try {
        definition_.validate("machine definition");
    } catch (const configuration::ConfigError& e) {
        throw MonitorError(e.what());
    }
    reconcileListeners();
    if (detectModel && !definition_.modelExplicit()) {
        // No model was set: choose one from the media attached now.
        const machine::ModelDetection d = machine::detectMachineModel(definition_);
        definition_.model = d.model;
        definition_.modelOrigin = d.origin;
        definition_.modelEvidence = d.evidence;
        // A storage size the detected model was not sold with stops the IPL
        // rather than being changed behind the operator's back.
        try {
            definition_.validateStorage("machine definition");
        } catch (const configuration::ConfigError& e) {
            throw MonitorError(std::string(e.what()) + "; set the model or the storage");
        }
    }
    std::unique_ptr<machine::Machine> candidate;
    try {
        machine::Machine::TwinaxCables cables{};
        for (std::size_t bus = 0; bus < twx1_.size(); bus++) cables[bus] = twx1_[bus].get();
        candidate = std::make_unique<machine::Machine>(definition_, &stationBackends_, cables);
    } catch (const storage::FileNotFoundError&) {
        for (auto& kv : stationBackends_) kv.second->bindMachine(&listenerTrace_, [this] { signalConstructedMachine(); });
        throw;
    } catch (const std::runtime_error& e) {
        for (auto& kv : stationBackends_) kv.second->bindMachine(&listenerTrace_, [this] { signalConstructedMachine(); });
        throw MonitorError(e.what());
    }
    pendingTrace_ = startingTrace();
    listenerTrace_.flags.store(pendingTrace_);
    multiplexerTrace_.flags.store(pendingTrace_);
    candidate->trace.flags.store(pendingTrace_);
    candidate->readVtocs();
    candidate->setGuiTerminals(guiTerminals_);
    machine_ = std::move(candidate);
    {
        std::lock_guard<std::mutex> lock(signalGate_);
        signalTarget_ = machine_.get();
    }
    monitor_ = std::make_unique<MonitorCli>(*machine_);
    monitor_->setRestsWhenIdle(installing_ == 0);
    if (panelService_) monitor_->turnPanelSwitch(*panelService_);
    bindStatusMonitor(monitor_.get());
    publishView();
    for (auto& kv : stationBackends_) kv.second->resetForMachine();
    // Put every client the multiplexer already placed into this new
    // machine's backends, before anything is IPLed: a client that selected
    // W3 while the machine was stopped must BE on W3 when the guest looks,
    // without reconnecting.
    if (multiplexer_) multiplexer_->rebind();
    // A display that was switched off is on again with a new machine.
    for (const std::string& id : localTerminals_.stations()) localTerminals_.renew(id);
    localTerminals_.rebind(machine_->guiStations());
    machine_->startListeners();
}

uint32_t SimulatorSession::startingTrace() const
{
    if (traceChosen_) return pendingTrace_;
    return definition_.cspKind() == configuration::CspKind::Virtual ? TraceNone : TraceSrc;
}

void SimulatorSession::installing(int change)
{
    installing_ += change;
    if (monitor_) monitor_->setRestsWhenIdle(installing_ == 0);
}

void SimulatorSession::constructMachineFrom(const std::string& iplSource)
{
    struct Restore {
        std::string& name;
        std::string was;
        ~Restore() { name = was; }
    };
    const Restore restore{definition_.iplSourceName, std::exchange(definition_.iplSourceName, iplSource)};
    constructMachine();
}

void SimulatorSession::releaseMachine()
{
    if (!machine_) return;
    monitor_->stopExecutionForTeardown();
    if (const auto panel = monitor_->panelState(); panel && panelService_) panelService_ = panel->key != "normal";
    media::warnUnsaved(machine_->media().diskette.medium());
    const uint32_t set = machine_->trace.flags.load();
    if (set != pendingTrace_) traceChosen_ = true;
    pendingTrace_ = set;
    // An open print job ends with the machine that printed it.
    for (auto& kv : stationBackends_)
        if (auto* printer = dynamic_cast<host::PrinterBackend*>(kv.second.get())) printer->endMachineJob();
    // The session that ran on this machine has ended: attached displays are
    // cleared and locked, and keys typed on them are not carried into the
    // next machine.
    for (auto& kv : stationBackends_)
        if (auto* ws = dynamic_cast<host::WorkstationBackend*>(kv.second.get())) ws->endSession("machine released");
    if (multiplexer_) multiplexer_->reclaim();
    localTerminals_.reclaim();
    // Unbind BEFORE the machine goes: a backend bound to the machine's
    // tracer and doorbell would otherwise reach a destroyed machine from a
    // socket thread.  bindMachine and the doorbell gate both wait for a call
    // already in flight.
    for (auto& kv : stationBackends_) kv.second->bindMachine(&listenerTrace_, [this] { signalConstructedMachine(); });
    {
        std::lock_guard<std::mutex> lock(signalGate_);
        signalTarget_ = nullptr;
    }
    bindStatusMonitor(nullptr);
    monitor_.reset();
    machine_.reset();
    publishView();
}

void SimulatorSession::panelPowerOn(bool service)
{
    if (monitor_ && monitor_->executionActive()) return;   // it is on already
    if (!service) {
        if (!machineConstructed()) constructMachineFrom("disk");
        monitor_->panelToNormal();
        iplSource_ = "disk";
        executeTokens({"ipl"});
        return;
    }
    if (!machineConstructed()) constructMachine();
    monitor_->panelPowerOn();
    publishView();
}

void SimulatorSession::panelLoad(int function)
{
    using configuration::IplSourceTable;
    const std::string& set = definition_.iplSourceName;
    iplSource_ = function != 2 ? "disk" : IplSourceTable::requestsReload(set) ? set : "diskette";
    executeTokens({"ipl"});
}

void SimulatorSession::resetMachine(const Args& a)
{
    if (a.size() > 2 || (a.size() == 2 && !eq(a[1], "--yes")))
        throw MonitorError("reset [--yes] | reset station <port.address>");
    if (!machineConstructed()) {
        host::print("reset complete; machine stopped and configuration editable\n");
        return;
    }
    const bool running = monitor_ && monitor_->executionActive();
    if (running && a.size() == 1 &&
        !confirm("reset discards the running machine. Continue?",
                 "reset would discard a running emulation; use 'reset --yes' in non-interactive input")) {
        host::print("reset cancelled\n");
        return;
    }
    releaseMachine();
    host::print("reset complete; machine stopped and configuration editable\n");
}

void SimulatorSession::setDefinition(const Args& a)
{
    if (eq(a[1], "machine")) setMachine(a);
    else if (eq(a[1], "station")) setStation(a);
    else if (eq(a[1], "terminal")) setTerminal(a);
    else if (CommandRegistry::commLineNumber(a[1]) != 0) setLine(a);
    else setDevice(a);
}

void SimulatorSession::setTerminal(const Args& a)
{
    if (a.size() >= 3 && eq(a[2], "gui")) setTerminalGui(a);
    else if (a.size() >= 3 && eq(a[2], "multiplex")) setMultiplex(a);
    else if (a.size() >= 3 && eq(a[2], "twx1")) setTwx1(a);
    else
        throw MonitorError("set terminal gui on|off|default | set terminal multiplex on|off|listen <host>:<port> | "
                           "set terminal twx1 <bus> listen <host>:<port>|off");
}

void SimulatorSession::dropStorageTheModelLacks()
{
    if (const int dropped = definition_.dropStorageTheModelLacks())
        host::print("main storage {}K is not a {} size; using its largest, {}K\n", dropped, definition_.model,
                   definition_.maxMainStorageKb());
}

void SimulatorSession::setMachine(const Args& a)
{
    need(a, 4, "set machine <property> <value>");
    const std::string key = normal(a[2]);
    if (key == "listener-auto-signon" && machine_) {
        // The one property a constructed machine takes.
        definition_.listenerAutoSignOn = parseBool(a[3]);
        machine_->config.listenerAutoSignOn = definition_.listenerAutoSignOn;
        host::print("listener-auto-signon {}; applies to the next listener bind\n",
                   definition_.listenerAutoSignOn ? "on" : "off");
        return;
    }
    requireConfigurable();
    if (key == "model") {
        if (eq(a[3], "auto")) {
            // Back to detection: the next IPL chooses from the media.
            definition_.chooseModelAutomatically();
            return;
        }
        if (!configuration::ModelTable::isKnown(a[3])) {
            throw MonitorError("unknown model '" + a[3] + "'; known models are " +
                               settings::joinChoices(configuration::ModelTable::known(), ", ") + ", or auto");
        }
        definition_.chooseModel(a[3]);
        // A chosen storage size is kept only when the new model was sold with it.
        dropStorageTheModelLacks();
    } else if (key == "storage") {
        setStorage(a[3]);
    } else if (key == "csp-type") {
        refuse(settings::cspTypeRefusal(a[3]));
        definition_.selectCspType(a[3]);
        dropStorageTheModelLacks();
    } else if (key == "csp-attachments") {
        refuse(settings::cspAttachmentsRefusal(a[3]));
        EmulatorConfig::parseCspAttachments(a[3], definition_.cspAttachments);
    } else if (key == "task-work-area" || key == "task-work-area-sectors") definition_.taskWorkAreaSectors = parseInt(a[3]);
    else if (key == "host-model") definition_.hostModel = a[3];
    else if (key == "host-processor-model") definition_.hostProcessorModel = a[3];
    else if (key == "host-processor-feature") definition_.hostProcessorFeature = parseHex(a[3]);
    else if (key == "ipl-type") {
        refuse(settings::iplTypeRefusal(a[3]));
        configuration::IplSourceTable::tryNormalizeType(a[3], definition_.iplType);
    } else if (key == "ipl-source") {
        refuse(settings::iplSourceRefusal(a[3]));
        definition_.iplSourceName = normal(a[3]);
    } else if (key == "ipl-option") {
        const int option = parseHex(a[3]);
        refuse(settings::iplOptionRefusal(option));
        definition_.iplOption = option;
    } else if (key == "load-source") {
        throw MonitorError("'set machine load-source' has been removed; use 'set machine ipl-source disk|diskette|tape'");
    } else if (key == "listener-auto-signon") definition_.listenerAutoSignOn = parseBool(a[3]);
    else if (key == "security")
        throw MonitorError("'set machine security' has been removed; 'security on' is now 'set machine listener-auto-signon off'");
    else if (key == "signon-use-router") definition_.consoleSignOnUseRouter = parseBool(a[3]);
    else if (key == "signon-statement") definition_.consoleSignOnStatement = parseBool(a[3]);
    else if (key == "signon-request") definition_.consoleSignOnRequest = parseBool(a[3]);
    else if (key == "signon-router-key") definition_.consoleSignOnRouterKey = parseHex(a[3]);
    else if (key == "ws-interactive") definition_.wsInteractive = parseBool(a[3]);
    else throw MonitorError("unknown machine property '" + a[2] + "'");
}

// set machine storage <n>K | default.  The size must be one the model was
// sold with; `default` presents the model's largest.
void SimulatorSession::setStorage(const std::string& value)
{
    if (eq(value, "default")) {
        definition_.mainStorageKb = 0;
        host::print("main storage {}K, the model's largest; applies at next IPL\n", definition_.installedStorageKb());
        return;
    }
    std::string digits = value;
    if (!digits.empty() && (digits.back() == 'K' || digits.back() == 'k')) digits.pop_back();
    int kb = 0;
    try {
        kb = parseInt(digits);
    } catch (const MonitorError&) {
        throw MonitorError("main storage is a size in K, such as 1024K, or 'default'");
    }
    refuse(settings::storageRefusal(definition_.model, kb));
    definition_.mainStorageKb = kb;
    host::print("main storage {}K; applies at next IPL\n", kb);
}

void SimulatorSession::setDevice(const Args& a)
{
    need(a, 3, "set disk0 <overlay|readonly|writable> | "
               "set <diskette0|tape0> <readonly|writable> | set tape0 wrap on|off");
    bool ro;
    bool overlay = false;
    if (eq(a[2], "overlay") || eq(a[2], "cow") || eq(a[2], "snapshot")) { overlay = true; ro = true; }
    else if (eq(a[2], "readonly") || eq(a[2], "ro")) ro = true;
    else if (eq(a[2], "writable") || eq(a[2], "rw")) ro = false;
    else throw MonitorError("device mode is readonly or writable (disk0 also accepts overlay)");

    if (eq(a[1], "disk0")) {
        requireConfigurable();
        definition_.volumeReadOnly = ro;
        definition_.volumeOverlay = overlay;
    } else if (eq(a[1], "diskette0")) {
        // The write-protect tab of the next diskette inserted: like a real
        // tab it cannot be moved while the diskette is in the drive, so the
        // one inserted now keeps its mode until it is ejected.
        definition_.disketteReadOnly = ro;
        disketteTab_ = ro;
        if (machine_) machine_->config.disketteReadOnly = ro;
    } else {
        if (!definition_.tape) definition_.tape = std::make_unique<TapeConfig>();
        definition_.tape->readOnly = ro;
        tapeTab_ = ro;
    }
}

void SimulatorSession::setStation(const Args& a)
{
    // `set station default` replaces the whole station set with the
    // built-in seven-station controller.  `save config` starts its station
    // lines with it, so that the lines after it say only what differs.
    if (a.size() == 3 && eq(a[2], "default")) {
        requireConfigurable();
        if (multiplexer_)
            for (const StationConfig& s : definition_.stations)
                if (s.isPrinter()) multiplexer_->disconnectStation(s.id());
        definition_.stations = EmulatorConfig::defaultStations();
        reconcileListeners();
        reconcileAccess();
        return;
    }
    need(a, 5, "set station <port.address> <role|device-code|access|listen|output|paper|signon-at-ipl|render|invite-read> <value> | "
               "set station default");
    // How the running machine drives a display, not part of its definition.
    if (eq(a[3], "render") || eq(a[3], "invite-read")) {
        if (!machine_)
            throw MonitorError(fmt::format("'set station {} {}' requires a constructed machine; use 'ipl pause' first",
                                           a[2], toLower(a[3])));
        monitor_->executeTokens(a);
        return;
    }
    requireConfigurable();
    StationConfig& s = findOrCreateStation(a[2]);
    const std::string key = normal(a[3]);
    if (key == "role") {
        refuse(settings::stationRoleRefusal(a[4]));
        s.changeRole(a[4]);
    } else if (key == "device-code") { s.deviceCode = a[4]; s.deviceCodeGiven = true; }
    else if (key == "access") {
        if (s.isPrinter()) refuse(settings::stationAccessRefusal(s, configuration::StationAccess::Gui));
        configuration::StationAccess access;
        if (!configuration::parseStationAccess(a[4], access))
            throw MonitorError("station access is gui, multiplex, listener, or default");
        refuse(settings::stationAccessRefusal(s, access));
        s.access = access;
        guiFallbackDue_ = true;
    }
    else if (key == "listen") {
        if (s.isPrinter() && s.printerOutput != "tn5250")
            throw MonitorError("printer " + s.id() + " uses " + s.printerOutput +
                               " output; set its output to tn5250 before assigning a listener");
        setListen(s, a[4]);
    }
    else if (key == "output") {
        if (!s.isPrinter()) throw MonitorError("station " + s.id() + " is not a printer");
        const std::string mode = normal(a[4]);
        if (mode == "pdfout") {
            std::string searched;
            if (settings::pdfFontMissing(searched))
                throw MonitorError("pdfout needs fonts/IBMPlexMono-Regular.ttf, not found (looked in " + searched + ")");
        }
        const settings::PrinterOutput* output = settings::findPrinterOutput(mode);
        if (output == nullptr) throw MonitorError("printer output is " + settings::printerOutputForms());
        if (output->takesPath())
            need(a, 6, "set station <port.address> output <" + settings::pathOutputUsage() + "> <path>");
        s.changeOutput(mode, output->takesPath() ? resolvePath(a[5]) : std::string());
    }
    else if (key == "paper") {
        if (!s.isPrinter()) throw MonitorError("station " + s.id() + " is not a printer");
        const std::string paper = normal(a[4]);
        if (!settings::isPrinterPaper(paper))
            throw MonitorError("printer paper is " + settings::joinChoices(settings::printerPapers()));
        s.printerPaper = paper;
    }
    else if (key == "signon-at-ipl") s.signOnAtIpl = parseBool(a[4]);
    else throw MonitorError("station property is role, device-code, access, listen, output, paper, or signon-at-ipl");
    if (multiplexer_ && s.isPrinter()) multiplexer_->disconnectStation(s.id());
    reconcileListeners();
    reconcileAccess();
    reportGuiFallback(!activeFiles_.empty());
}

// set line<n> sdlc|none, and the line's snusnu host side.  A line is
// hardware the power-on UDT describes, so it can change only while the
// definition is editable.
void SimulatorSession::setLine(const Args& a)
{
    const std::string usage =
        "set line<n> sdlc|none | set line<n> snusnu on|<url>|off | "
        "set line<n> snusnu-token env:NAME|file:PATH|none | "
        "set line<n> snusnu-ca-file <path>|default | set line<n> snusnu-cp NETID.CP|CP|none | "
        "set line<n> snusnu-partner NETID.NAME|none|default   (n = 1..8)";
    const int number = CommandRegistry::commLineNumber(a[1]);
    need(a, 3, usage);
    const std::string id = "line" + std::to_string(number);
    if (a.size() == 3) {
        requireConfigurable();
        if (eq(a[2], "none")) {
            if (definition_.removeCommLine(number))
                host::print("{} removed; applies at next IPL\n", id);
            else
                host::print("{} was not defined\n", id);
            return;
        }
        refuse(settings::lineProtocolRefusal(a[2]));
        configuration::CommLineConfig& line = definition_.findOrCreateCommLine(number);
        line.protocol = normal(a[2]);
        host::print("{} {} - 2609 CMN{:02d}, EIA-232/V.24, {}; applies at next IPL\n", id, line.protocol, number,
                   line.snusnu ? "carried by snusnu " + line.effectiveUrl() : std::string("nothing connected"));
        return;
    }
    if (a.size() != 4) throw MonitorError(usage);
    requireConfigurable();
    const std::string key = normal(a[2]);
    const std::string& value = a[3];
    if (key == "snusnu" && (eq(value, "off") || eq(value, "none"))) {
        if (configuration::CommLineConfig* line = definition_.findCommLine(number)) {
            line->snusnu = false;
            host::print("{}: snusnu link removed; the line stays, with nothing connected\n", id);
        } else {
            host::print("{} is not defined\n", id);
        }
        return;
    }
    // `on` (or `default`) attaches the line to the public concentrator;
    // any other snusnu-* setting attaches it too, with that default URL.
    const bool defaultUrl = key == "snusnu" && (eq(value, "on") || eq(value, "default"));
    if (key == "snusnu" && !defaultUrl) {
        refuse(host::validateSnusnuUrl(value), id + ": ");
    }
    if (key != "snusnu" && key != "snusnu-token" && key != "snusnu-ca-file" && key != "snusnu-cp" &&
        key != "snusnu-partner")
        throw MonitorError(usage);
    configuration::CommLineConfig& line = definition_.findOrCreateCommLine(number);
    line.snusnu = true;
    if (key == "snusnu") {
        line.snusnuUrl = defaultUrl ? std::string() : value;
    } else if (key == "snusnu-token") {
        if (eq(value, "none")) {
            line.snusnuTokenSource.clear();
            line.snusnuToken.reset();
        } else if (value.rfind("env:", 0) == 0) {
            const std::string name = value.substr(4);
            refuse(settings::tokenSourceRefusal(value), id + ": ");
            line.snusnuTokenSource = value;
            line.snusnuToken.reset();
            if (std::getenv(name.c_str()) == nullptr)
                host::print("{}: warning: environment variable {} is not set now; it is read when the line is enabled\n",
                           id, name);
        } else if (value.rfind("file:", 0) == 0) {
            refuse(settings::tokenSourceRefusal(value), id + ": ");
            line.snusnuTokenSource = "file:" + fullPath(resolvePath(value.substr(5)));
            line.snusnuToken.reset();
            if (!std::filesystem::is_regular_file(line.snusnuTokenSource.substr(5)))
                host::print("{}: warning: {} does not exist now; it is read when the line is enabled\n", id,
                           line.snusnuTokenSource.substr(5));
        } else {
            // A credential typed here stays in memory only: it is never shown,
            // saved, put in a snapshot or a panic dump, or kept in the command
            // history.
            line.snusnuTokenSource.clear();
            line.snusnuToken = std::make_shared<const configuration::Secret>(value);
            host::print("{}: router credential kept in memory, not saved; env:NAME or file:PATH survive 'save config'\n", id);
        }
    } else if (key == "snusnu-ca-file") {
        if (eq(value, "default") || eq(value, "none")) {
            line.snusnuCaFile.clear();
        } else {
            const std::string path = fullPath(resolvePath(value));
            refuse(settings::caFileRefusal(path), id + ": ");
            line.snusnuCaFile = path;
        }
    } else if (key == "snusnu-cp" || key == "snusnu-partner") {
        std::string& field = key == "snusnu-cp" ? line.snusnuLocalCp : line.snusnuPartner;
        if (key == "snusnu-cp" && eq(value, "none")) field.clear();
        else refuse(settings::snaNameRefusal(key, value, field), id + ": ");
    } else {
        throw MonitorError(usage);
    }
}

void SimulatorSession::setTwx1(const Args& a)
{
    requireConfigurable();
    const std::string usage = "set terminal twx1 <bus> listen <host>:<port>|off";
    need(a, 5, usage);
    if (a[3].size() != 1 || a[3][0] < '0' || a[3][0] >= '0' + EmulatorConfig::kTwinaxBuses)
        throw MonitorError(fmt::format("twx1: bus must be 0-{}", EmulatorConfig::kTwinaxBuses - 1));
    configuration::Twx1Config next;
    if (eq(a[4], "listen")) {
        need(a, 6, usage);
        if (!settings::parseEndpoint(a[5], 1, next.host, next.port))
            throw MonitorError(settings::twx1ListenRefusal({}, 0));
    } else if (!eq(a[4], "off")) {
        throw MonitorError(usage);
    }
    definition_.twx1[static_cast<std::size_t>(a[3][0] - '0')] = next;
    reconcileTwx1();
    // The bus's own stations stop listening, or start again.
    reconcileListeners();
    reconcileAccess();
}

void SimulatorSession::closeMovedTwx1()
{
    for (std::size_t bus = 0; bus < twx1_.size(); bus++) {
        const configuration::Twx1Config& want = definition_.twx1[bus];
        if (twx1_[bus] && (!want.enabled() || twx1_[bus]->endpoint() != want.endpoint())) twx1_[bus].reset();
    }
}

void SimulatorSession::reconcileTwx1()
{
    // What moves or goes is closed first, so an endpoint can change buses.
    closeMovedTwx1();
    for (std::size_t bus = 0; bus < twx1_.size(); bus++) {
        const configuration::Twx1Config& want = definition_.twx1[bus];
        if (!want.enabled() || twx1_[bus]) continue;
        auto fresh = std::make_unique<host::Twx1Listener>(static_cast<int>(bus), want.host, want.port, &listenerTrace_);
        try {
            fresh->listen();
        } catch (const std::runtime_error& e) {
            listenerFailed(configuration::ConfigField::twx1(static_cast<int>(bus)), e.what());
            continue;
        }
        twx1_[bus] = std::move(fresh);
        host::print("twx1 {}: listening on {}\n", bus, want.endpoint());
    }
}

void SimulatorSession::setMultiplex(const Args& a)
{
    requireConfigurable();
    const std::string prefix = "set " + a[1] + " multiplex";
    need(a, 4, prefix + " on|off | " + prefix + " listen <host>:<port>");
    if (eq(a[3], "listen")) {
        need(a, 5, prefix + " listen <host>:<port>");
        if (!settings::parseEndpoint(a[4], 1, definition_.multiplexHost, definition_.multiplexPort))
            throw MonitorError(prefix + " listen needs host:port");
        // Moving the listener while it is up is a rebind, not a toggle.
        if (multiplexer_) {
            multiplexer_->rebind(definition_.multiplexHost, definition_.multiplexPort);
            host::print("station multiplexer: now listening on {}\n", multiplexer_->endpoint());
        }
        return;
    }
    bool on = parseBool(a[3]);
    definition_.stationMultiplex = on;
    const bool needed = definition_.multiplexerNeeded(guiTerminals_);
    if (on && needed) {
        bool alreadyRunning = multiplexer_ != nullptr;
        startMultiplexer();
        if (alreadyRunning) reportMultiplexer();
        for (const StationConfig& s : definition_.stations)
            if (routeOf(s) == StationRoute::Multiplex && definition_.followsMultiplexSwitch(s) && !s.isConsole() &&
                s.listenPort != 0)
                host::print("station {}: per-station listener disabled; terminal multiplex is on\n", s.id());
    } else if (on) {
        host::print("terminal multiplex on; no station uses it until 'set terminal gui off'\n");
    } else if (!needed) {
        stopMultiplexer();
    } else if (multiplexer_) {
        host::print("terminal multiplex off; {} display stations still use {}\n", multiplexDisplayStations(),
                   multiplexer_->endpoint());
    }
    // Before activation a multiplexer that is not up yet is started then.
    multiplexerNeeded_ = needed && (activated_ || multiplexer_);
    reconcileListeners();
    reconcileAccess();
}

// set terminal gui on|off|default
void SimulatorSession::setTerminalGui(const Args& a)
{
    requireConfigurable();
    need(a, 4, "set terminal gui on|off|default");
    if (eq(a[3], "default")) definition_.terminalGui.reset();
    else definition_.terminalGui = parseBool(a[3]);
    guiFallbackDue_ = true;
    reconcileListeners();
    reconcileAccess();
    reportGuiFallback(!activeFiles_.empty());
}

void SimulatorSession::reconcileAccess()
{
    if (!machineConstructed() && multiplexer_)
        for (const StationConfig& s : definition_.stations)
            if (!s.isPrinter() && routeOf(s) != StationRoute::Multiplex && !multiplexer_->isFree(s.id()))
                multiplexer_->disconnectStation(s.id(), "is no longer on the multiplexer");
    // Until the whole definition is known, nothing is started for it.
    if (!activated_) return;
    const bool needed = definition_.multiplexerNeeded(guiTerminals_);
    if (needed && !multiplexerNeeded_) startMultiplexer();
    else if (!needed && multiplexerNeeded_) stopMultiplexer();
    multiplexerNeeded_ = needed;

    std::vector<std::string> tabs;
    for (const StationConfig& s : definition_.stations)
        if (routeOf(s) == StationRoute::Gui) tabs.push_back(s.id());
    localTerminals_.sync(tabs);
    if (machine_) localTerminals_.rebind(machine_->guiStations());
}

void SimulatorSession::reportGuiFallback(bool loading)
{
    if (!guiFallbackDue_ || !activated_ || loading) return;
    guiFallbackDue_ = false;
    // Without a multiplexer the failed bind has been reported instead.
    if (!multiplexer_ || !definition_.guiFallback(guiTerminals_)) return;
    host::print("warning: terminal gui: not available in this build; using the multiplexer on {}\n",
               multiplexer_->endpoint());
}

// The station `command` names, when it is one a client connects to.
const StationConfig& SimulatorSession::connectableStation(const std::string& id, const std::string& command)
{
    const StationConfig* s = findStation(id);
    if (s == nullptr) throw MonitorError("no station " + id);
    if (routeOf(*s) == StationRoute::Cable)
        throw MonitorError(fmt::format("{}: station {} is on a TWX1 bus; switch its terminal off instead", command, s->id()));
    if (routeOf(*s) == StationRoute::NotPlugged)
        throw MonitorError(fmt::format("{}: station {} is not plugged in", command, s->id()));
    return *s;
}

void SimulatorSession::disconnect(const Args& a)
{
    if (a.size() == 3 && eq(a[1], "station")) {
        disconnectStation(a);
        return;
    }
    if (a.size() != 3 || !eq(a[1], "client"))
        throw MonitorError("disconnect station <port.address> | disconnect client <address:port>");
    if (!multiplexer_ || !multiplexer_->disconnectMenuClient(a[2]))
        throw MonitorError(fmt::format("disconnect client: no client {} on the station menu", a[2]));
    host::print("client {}: disconnected\n", a[2]);
}

bool SimulatorSession::onTwinax(const StationConfig& s) const
{
    const auto* ws = machine_ ? machine_->findStation(s.id()) : nullptr;
    return ws != nullptr && machine_->twinaxDisplay(*ws) != nullptr;
}

void SimulatorSession::disconnectStation(const Args& a)
{
    const StationConfig& s = connectableStation(a[2], "disconnect station");
    if (routeOf(s) == StationRoute::Gui) {
        if (s.isConsole()) throw MonitorError("disconnect station: the console stays on in this program");
        if (!machine_ || !localTerminals_.switchOff(s.id()))
            throw MonitorError(fmt::format("disconnect station: station {} is not switched on", s.id()));
        if (onTwinax(s))
            host::print("station {}: terminal disconnected, the display stays on; 'reset station {}' connects it\n", s.id(),
                        s.id());
        else
            host::print("station {}: display switched off; 'reset station {}' switches it on\n", s.id(), s.id());
        return;
    }
    bool closed = multiplexer_ && multiplexer_->disconnectClient(s.id());
    if (auto it = stationBackends_.find(s.id()); !closed && it != stationBackends_.end())
        closed = it->second->disconnectClient();
    if (!closed) throw MonitorError(fmt::format("disconnect station: station {} has no client", s.id()));
    host::print("station {}: client disconnected\n", s.id());
}

void SimulatorSession::resetStation(const Args& a)
{
    if (a.size() != 3) throw MonitorError("reset station <port.address>");
    const StationConfig& s = connectableStation(a[2], "reset station");
    if (s.isPrinter()) throw MonitorError(fmt::format("reset station: station {} is a printer", s.id()));
    if (!machine_)
        throw MonitorError("'reset station' requires a constructed machine; use 'ipl' or 'ipl pause' first");
    auto it = stationBackends_.find(s.id());
    auto* display = it == stationBackends_.end() ? nullptr : dynamic_cast<host::WorkstationBackend*>(it->second.get());
    if (display == nullptr) throw MonitorError("no station " + s.id());
    if (s.isConsole()) {
        // The console is never off.
        if (!display->repaintConsole())
            throw MonitorError(fmt::format("reset station: station {} has no client", s.id()));
        host::print("station {}: console repainted\n", s.id());
        return;
    }
    if (routeOf(s) == StationRoute::Gui && localTerminals_.renew(s.id())) {
        localTerminals_.rebind(machine_->guiStations());
        if (onTwinax(s)) {
            host::print("station {}: terminal connected\n", s.id());
            return;
        }
        // One the guest has not seen go off yet goes off first.
        if (display->powerOffPending()) display->powerCycle();
        host::print("station {}: display switched on\n", s.id());
        return;
    }
    if (!display->powerCycle())
        throw MonitorError(fmt::format("reset station: station {} has no client", s.id()));
    if (onTwinax(s))
        host::print("station {}: display switched off and on; if signed on, reply to SYS-7300 on the console\n", s.id());
    else
        host::print("station {}: display switched off and on\n", s.id());
}

std::vector<host::TerminalSessionInfo> SimulatorSession::terminalSessions()
{
    using Info = host::TerminalSessionInfo;
    std::vector<Info> list = multiplexer_ ? multiplexer_->sessions() : std::vector<Info>();
    for (Info& info : localTerminals_.sessions(machine_ != nullptr)) list.push_back(std::move(info));
    for (const StationConfig& s : definition_.stations) {
        if (routeOf(s) != StationRoute::Listener) continue;
        auto it = stationBackends_.find(s.id());
        if (it == stationBackends_.end()) continue;
        if (std::optional<Info> info = it->second->clientInfo(s.id())) {
            if (!machine_ && info->state == Info::State::Attached) info->state = Info::State::Parked;
            list.push_back(std::move(*info));
        }
    }
    std::stable_sort(list.begin(), list.end(), [](const Info& x, const Info& y) {
        if (x.station.empty() != y.station.empty()) return y.station.empty();
        return x.station != y.station ? x.station < y.station : x.connectedSince < y.connectedSince;
    });
    return list;
}

std::optional<PanelState> SimulatorSession::panelState()
{
    std::optional<PanelState> state;
    if (monitor_) monitor_->runOnGuestThread([&] { state = monitor_->panelState(); });
    return state;
}

std::vector<TerminalListener> SimulatorSession::terminalListeners() const
{
    std::vector<TerminalListener> list;
    for (const StationConfig& s : definition_.stations) {
        if (routeOf(s) != StationRoute::Listener || s.listenPort == 0) continue;
        TerminalListener entry;
        entry.station = s.id();
        entry.endpoint = s.listenHost + ":" + std::to_string(s.listenPort);
        if (auto it = stationBackends_.find(s.id()); it != stationBackends_.end()) {
            entry.listening = it->second->listening();
            if (const auto client = it->second->clientInfo(s.id())) entry.client = client->peer;
        }
        list.push_back(std::move(entry));
    }
    std::stable_sort(list.begin(), list.end(),
                     [](const TerminalListener& x, const TerminalListener& y) { return x.station < y.station; });
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; bus++) {
        if (!definition_.twx1Bus(bus)) continue;
        TerminalListener entry;
        entry.twx1Bus = bus;
        entry.endpoint = definition_.twx1[static_cast<std::size_t>(bus)].endpoint();
        if (const auto& cable = twx1_[static_cast<std::size_t>(bus)]) {
            entry.listening = true;
            entry.client = cable->peer();
        }
        list.push_back(std::move(entry));
    }
    return list;
}

void SimulatorSession::showConfigurableStations()
{
    if (definition_.multiplexerNeeded(guiTerminals_))
        host::print("  station multiplexer on {}:{}\n",
                   definition_.multiplexHost, definition_.multiplexPort);
    for (const StationConfig& defined : definition_.stations) {
        const StationConfig s = served(defined);
        auto it = stationBackends_.find(s.id());
        host::StationBackend* backend = it == stationBackends_.end() ? nullptr : it->second.get();
        const StationRoute route = routeOf(s);
        bool multiplexed = !s.isConsole() && (route == StationRoute::Multiplex ||
                                              (route == StationRoute::Cable && definition_.stationMultiplex && !s.isPrinter()));
        bool attached = multiplexed && multiplexer_ ? !multiplexer_->isFree(s.id())
                                                    : backend != nullptr && backend->attached();
        std::string endpoint = s.isPrinter() && s.printerOutput == "console" ? "console output"
            : s.isPrinter() && settings::outputTakesPath(s.printerOutput)
                ? s.printerOutput + " " + s.printerOutputPath
            : route == StationRoute::NotPlugged ? "(not plugged in)"
            : route == StationRoute::Gui ? "GUI terminal"
            : multiplexed
            ? "mux " + definition_.multiplexHost + ":" + std::to_string(definition_.multiplexPort)
            : backend != nullptr && backend->listening() ? backend->endpoint() : "(no listener)";
        host::print("  {}  device {}  {:<20} {}{}\n", s.id(), s.deviceCode, endpoint,
                   attached || route == StationRoute::Gui ? "attached" : "idle", s.isConsole() ? "  (console)" : "");
    }
}

void SimulatorSession::showStatus()
{
    host::print("machine {}\n", !machine_ ? "configurable (not constructed)"
                                : monitor_ && monitor_->executionActive() ? "running" : "stopped");
}

void SimulatorSession::getTerminalConfiguration()
{
    if (definition_.terminalGui) host::print("terminal gui {}\n", *definition_.terminalGui ? "on" : "off");
    host::print("terminal multiplex {}\n", definition_.stationMultiplex ? "on" : "off");
    host::print("terminal multiplex listen {}:{}\n", definition_.multiplexHost, definition_.multiplexPort);
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; bus++)
        if (definition_.twx1Bus(bus))
            host::print("terminal twx1 {} listen {}\n", bus, definition_.twx1[static_cast<std::size_t>(bus)].endpoint());
    for (const StationConfig& s : definition_.stations) {
        std::string transport = s.isConsole() ? "operator"
            : s.isPrinter() && s.printerOutput == "console" ? "output console"
            : s.isPrinter() && settings::outputTakesPath(s.printerOutput)
                ? "output " + s.printerOutput + " " + s.printerOutputPath
            : s.listenPort == 0 ? "listen off"
            : "listen " + s.listenHost + ":" + std::to_string(s.listenPort) +
              (definition_.stationMultiplex && definition_.followsMultiplexSwitch(s) ? " (multiplex on)" : "");
        if (s.access != configuration::StationAccess::Default)
            transport += fmt::format(" access {}", configuration::stationAccessName(s.access));
        host::print("terminal {} {} {}\n", s.id(),
                   s.isConsole() ? "console" : s.isPrinter() ? "printer" : "display", transport);
    }
}

void SimulatorSession::showTerminals()
{
    showStatus();
    const StationRoute usual = definition_.defaultRoute(guiTerminals_);
    host::print("terminal transport {}\n", usual == StationRoute::Gui ? std::string("GUI terminals")
        : usual == StationRoute::Multiplex
        ? "multiplex " + definition_.multiplexHost + ":" + std::to_string(definition_.multiplexPort)
        : std::string("per-station listeners"));
    for (const auto& cable : twx1_) {
        if (!cable) continue;
        const std::string peer = cable->peer();
        host::print("  twx1 {}  {:<24} {}, {} messages, {} answers\n", cable->bus(), cable->endpoint(),
                   peer.empty() ? "listening" : "connected " + peer, cable->messages(), cable->answers());
    }
    for (const StationConfig& defined : definition_.stations) {
        const StationConfig s = served(defined);
        auto it = stationBackends_.find(s.id());
        host::StationBackend* backend = it == stationBackends_.end() ? nullptr : it->second.get();
        bool console = s.isConsole();
        const StationRoute route = routeOf(s);
        const bool multiplexed = route == StationRoute::Multiplex && !console;
        const bool gui = route == StationRoute::Gui;
        bool attached = multiplexed && multiplexer_ ? !multiplexer_->isFree(s.id())
                                                    : backend != nullptr && backend->attached();
        std::string endpoint = gui ? "GUI terminal"
            : console ? "operator console"
            : s.isPrinter() && s.printerOutput == "console" ? "console output"
            : s.isPrinter() && settings::outputTakesPath(s.printerOutput)
                ? s.printerOutput + " " + s.printerOutputPath
            : multiplexed ? definition_.multiplexHost + ":" + std::to_string(definition_.multiplexPort)
            : backend == nullptr || !backend->listening() ? "off" : backend->endpoint();
        std::string state = attached || gui
            ? (backend != nullptr && backend->attached() && !backend->ready() ? "attached, negotiating" : "attached")
            : multiplexed ? "available"
            : backend != nullptr && backend->listening() ? "listening" : "inactive";
        std::string type = backend != nullptr && !backend->terminalType().empty()
            ? "  " + backend->terminalType() : "";
        host::print("  {:<3} {:<7} {:<24} {}{}\n", s.id(),
                   console ? "console" : s.isPrinter() ? "printer" : "display", endpoint, state, type);
    }
    const std::vector<host::TerminalSessionInfo> sessions = terminalSessions();
    if (!sessions.empty()) host::print("sessions:\n");
    for (const host::TerminalSessionInfo& t : sessions) {
        const std::tm since = host::HostClock::local(std::chrono::system_clock::to_time_t(t.connectedSince));
        host::print("  {:<3} {:<11} {:<21} {:<11}  since {:02d}:{:02d}:{:02d}  in {} records {} bytes  out {} records {} bytes\n",
                   t.station.empty() ? "-" : t.station, host::TerminalSessionInfo::stateText(t.state), t.peer,
                   t.terminalType.empty() ? "-" : t.terminalType, since.tm_hour, since.tm_min, since.tm_sec,
                   t.traffic.recordsIn, t.traffic.bytesIn, t.traffic.recordsOut, t.traffic.bytesOut);
    }
}

StationConfig SimulatorSession::served(const StationConfig& s)
{
    StationConfig out = s;
    const std::string folder = host::OperatorIo::current().printFolder();
    if (s.isPrinter() && s.printerOutput == "console" && !folder.empty()) out.changeOutput("tray", folder);
    return out;
}

bool SimulatorSession::backendFits(const StationConfig& defined, host::StationBackend* backend) const
{
    const StationConfig s = served(defined);
    if (backend == nullptr) return false;
    const bool printer = s.isPrinter();
    if (backend->kind() != (printer ? host::StationKind::Printer : host::StationKind::Display) ||
        backend->endpoint() != s.listenHost + ":" + std::to_string(s.listenPort))
        return false;
    if (printer) {
        const auto* p = dynamic_cast<const host::PrinterBackend*>(backend);
        if (p == nullptr || p->output() != s.printerOutput || p->outputPath() != s.printerOutputPath ||
            p->paper() != s.printerPaper)
            return false;
    } else if (s.isConsole()) {
        return static_cast<host::WorkstationBackend*>(backend)->isConsoleAttachment();
    }
    return backend->listening() == definition_.stationListens(s, guiTerminals_);
}

void SimulatorSession::reconcileListeners()
{
    if (machineConstructed()) return;
    std::string bindFailure;
    std::set<std::string> wanted;
    for (const StationConfig& defined : definition_.stations) {
        const StationConfig s = served(defined);
        wanted.insert(s.id());
        bool printer = s.isPrinter();
        // 0.0 made a printer is refused at IPL; until then it gets a printer
        // backend, which has no console attachment.
        bool console = s.isConsole() && !printer;
        bool shouldListen = definition_.stationListens(s, guiTerminals_);
        auto it = stationBackends_.find(s.id());
        host::StationBackend* backend = it == stationBackends_.end() ? nullptr : it->second.get();
        if (backendFits(s, backend)) continue;
        if (backend != nullptr) closeStationBackend(s.id(), true);
        std::unique_ptr<host::StationBackend> fresh;
        if (printer)
            fresh = std::make_unique<host::PrinterBackend>(s.listenHost, s.listenPort, "printer " + s.id(),
                                                           &listenerTrace_, [this] { signalConstructedMachine(); },
                                                           s.printerOutput, s.printerOutputPath, s.printerPaper);
        else
            fresh = std::make_unique<host::WorkstationBackend>(s.listenHost, s.listenPort, "station " + s.id(),
                                                               &listenerTrace_, [this] { signalConstructedMachine(); });
        if (console) static_cast<host::WorkstationBackend*>(fresh.get())->attachConsole();
        else if (shouldListen) {
            try {
                fresh->listen();
            } catch (const std::runtime_error& e) {
                // Interactively the operator sees the warning and can move
                // the listener; a script would run on without the station
                // it configured, so there it is an error.
                if (applyWarnings_ != nullptr)
                    listenerFailed(configuration::ConfigField::station(s, "listen"), e.what());
                else if (bindFailureIsFatal() && bindFailure.empty()) bindFailure = e.what();
                else host::print("warning: {}\n", e.what());
            }
        }
        stationBackends_[s.id()] = std::move(fresh);
    }
    std::vector<std::string> gone;
    for (const auto& kv : stationBackends_)
        if (wanted.find(kv.first) == wanted.end()) gone.push_back(kv.first);
    for (const std::string& id : gone) closeStationBackend(id, false);
    if (!bindFailure.empty()) throw MonitorError(bindFailure);
}

void SimulatorSession::closeStationBackend(const std::string& id, bool defined)
{
    const auto it = stationBackends_.find(id);
    if (it == stationBackends_.end()) return;
    const auto* printer = dynamic_cast<const host::PrinterBackend*>(it->second.get());
    if (!defined && it->second->attached())
        host::print("warning: removed station {} has a connected client; it will be disconnected\n", id);
    else if (defined && it->second->attached() && (printer == nullptr || printer->networkOutput()))
        host::print("warning: station {} has a connected client; listener "
                   "reconfiguration will disconnect it\n", id);
    stationBackends_.erase(it);
}

void SimulatorSession::disposeStationBackends()
{
    {
        std::lock_guard<std::mutex> lock(viewGate_);
        view_.stations.clear();
    }
    stationBackends_.clear();
}

// The doorbell a listener rings: a machine, if one is latched, wakes its
// parked driver loop.
void SimulatorSession::signalConstructedMachine()
{
    // Rung from socket threads: machine_ itself is not safe to read there.
    std::lock_guard<std::mutex> lock(signalGate_);
    if (signalTarget_ != nullptr) signalTarget_->signalNativeEvent();
}

bool SimulatorSession::bindFailureIsFatal() const { return !sourceDirectories_.empty() || inputRedirected(); }

// ---- the view for other threads

std::string SimulatorSession::currentSettings() const
{
    try {
        configuration::EmulatorConfig settings = definition_;
        settings.diskettePath.clear();
        settings.disketteReadOnly = false;
        settings.tape.reset();
        return ConfigurationRenderer::renderReplay(settings);
    } catch (const std::invalid_argument&) {
        return {};
    }
}

void SimulatorSession::publishView()
{
    View next;
    next.stations = currentStations();
    SessionStatus& now = next.status;
    now.open = true;
    now.guiStations = localTerminals_.stations();
    now.constructed = machineConstructed();
    now.model = definition_.model;
    now.cspType = definition_.cspType;
    now.microcodeCsp = definition_.cspKind() != configuration::CspKind::Virtual;
    now.volume = definition_.volumePath;
    now.diskette = definition_.diskettePath;
    if (definition_.tape) now.tape = definition_.tape->path;
    now.settings = currentSettings();
    now.multiplexerEndpoint = multiplexerEndpoint();
    // The drives are the guest thread's while it runs; a command that changes
    // a medium runs, and publishes, on that thread.
    const bool media = !guestOwnsMachine();
    if (media) now.mediaLines = currentMediaLines();
    if (media && monitor_) {
        monitor_->notePower();
        monitor_->noteIpl();
    }
    std::lock_guard<std::mutex> lock(viewGate_);
    if (!media) now.mediaLines = std::move(view_.status.mediaLines);
    view_ = std::move(next);
}

void SimulatorSession::bindStatusMonitor(const MonitorCli* monitor)
{
    std::lock_guard<std::mutex> lock(viewGate_);
    statusMonitor_ = monitor;
}

SessionStatus SimulatorSession::status()
{
    std::lock_guard<std::mutex> lock(viewGate_);
    SessionStatus now = view_.status;
    now.running = statusMonitor_ != nullptr && statusMonitor_->executionActive();
    now.poweredOff = !now.running && statusMonitor_ != nullptr && statusMonitor_->poweredOff();
    now.iplComplete = statusMonitor_ != nullptr && statusMonitor_->iplComplete();
    now.src = statusMonitor_ != nullptr ? statusMonitor_->displayedSrc() : -1;
    if (statusMonitor_ != nullptr) {
        using Check = machine::MachineState::CheckStop;
        now.programCheck = statusMonitor_->checkStop() == Check::Program;
        now.processorCheck = statusMonitor_->checkStop() == Check::Processor;
        now.disketteRequests = statusMonitor_->disketteRequests();
    }
    return now;
}

std::vector<host::MultiplexStationView> SimulatorSession::multiplexStations()
{
    std::lock_guard<std::mutex> lock(viewGate_);
    std::vector<host::MultiplexStationView> now = view_.stations;
    // Who is attached changes without a command.
    for (host::MultiplexStationView& v : now)
        if (v.backend != nullptr)
            v.available = v.isConsole ? !static_cast<host::WorkstationBackend*>(v.backend)->consoleClientAttached()
                                      : !v.backend->attached();
    return now;
}

std::string SimulatorSession::machineStatusText() { return status().running ? "running" : "stopped"; }

std::vector<std::string> SimulatorSession::mediaLines() { return status().mediaLines; }

std::vector<host::MultiplexStationView> SimulatorSession::currentStations() const
{
    if (machine_) return machine_->multiplexStations();

    std::vector<const StationConfig*> ordered;
    for (const StationConfig& s : definition_.stations) ordered.push_back(&s);
    std::stable_sort(ordered.begin(), ordered.end(), [](const StationConfig* x, const StationConfig* y) {
        return x->port != y->port ? x->port < y->port : x->address < y->address;
    });
    std::vector<host::MultiplexStationView> view;
    for (const StationConfig* s : ordered) {
        if (routeOf(*s) != StationRoute::Multiplex) continue;
        host::MultiplexStationView v;
        v.id = s->id();
        v.isConsole = s->port == 0 && s->address == 0;
        // No machine, so no backend and nothing attached.  Whether a
        // multiplexer client is already parked here is the multiplexer's own
        // bookkeeping, which it applies itself.
        v.available = true;
        v.backend = nullptr;
        view.push_back(v);
    }
    return view;
}

std::vector<std::string> SimulatorSession::currentMediaLines() const
{
    if (machine_) return machine_->mediaLines();

    // Before IPL construction the definition is all there is, and it is
    // enough.  The image is measured off the file rather than guessed at,
    // and a path that does not exist says so instead of inventing a size.
    std::vector<std::string> lines;
    if (definition_.volumePath.empty())
        lines.push_back("Drive 1: none");
    else
        lines.push_back("Drive 1: " + mediaName(definition_.volumePath) + "  " + fileSize(definition_.volumePath) +
                        (definition_.volumeOverlay ? " overlay" : definition_.volumeReadOnly ? " readonly" : ""));
    if (!definition_.diskettePath.empty())
        lines.push_back("Diskette: " + mediaName(definition_.diskettePath) + "  " + disketteSize(definition_.diskettePath) +
                        (definition_.disketteReadOnly ? " readonly" : ""));
    if (definition_.tape && !definition_.tape->path.empty()) {
        std::string path = definition_.tape->path;
        while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.pop_back();
        lines.push_back("Tape: " + mediaName(path) + (definition_.tape->readOnly ? " readonly" : ""));
    }
    return lines;
}

std::string SimulatorSession::mediaName(const std::string& path)
{
    if (path.empty()) return "(none)";
    std::string trimmed = path;
    while (!trimmed.empty() && (trimmed.back() == '/' || trimmed.back() == '\\')) trimmed.pop_back();
    return std::filesystem::path(trimmed).filename().string();
}

std::string SimulatorSession::fileSize(const std::string& path)
{
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec) || ec) return "(not attached)";
    const auto b = static_cast<long long>(std::filesystem::file_size(path, ec));
    if (ec) return "(unreadable)";
    if (b >= 1024LL * 1024 * 1024) return std::to_string(b / (1024LL * 1024 * 1024)) + "G";
    if (b >= 1024LL * 1024) return std::to_string(b / (1024LL * 1024)) + "M";
    if (b >= 1024) return std::to_string(b / 1024) + "K";
    return std::to_string(b) + "B";
}

std::string SimulatorSession::disketteSize(const std::string& path)
{
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec) || ec) return "(not attached)";
    const long long bytes = storage::DisketteBackend::imageBytes(path);
    return bytes < 0 ? "(unreadable)" : storage::DisketteBackend::sizeText(bytes);
}

std::string SimulatorSession::multiplexerEndpoint() const
{
    return multiplexer_ ? multiplexer_->endpoint() : std::string();
}

void SimulatorSession::startMultiplexer()
{
    if (multiplexer_) return;
    publishView();
    auto mux = std::make_unique<host::StationMultiplexer>(definition_.multiplexHost,
                                                          definition_.multiplexPort, &multiplexerTrace_, this);
    // A port that is already taken is not fatal: the session comes up
    // without the multiplexer and `set terminal multiplex on` retries later.
    try {
        mux->listen();
    } catch (const std::runtime_error& e) {
        listenerFailed(configuration::ConfigField::multiplex(), e.what());
        return;
    }
    multiplexer_ = std::move(mux);
    publishView();
    reportMultiplexer();
}

int SimulatorSession::multiplexDisplayStations() const
{
    int n = 0;
    for (const StationConfig& s : definition_.stations)
        if (!s.isConsole() && routeOf(s) == StationRoute::Multiplex) ++n;
    return n;
}

void SimulatorSession::reportMultiplexer()
{
    host::print("terminal multiplex listening on {}; {} display stations available\n",
               multiplexer_->endpoint(), multiplexDisplayStations());
}

void SimulatorSession::stopMultiplexer()
{
    if (!multiplexer_) return;
    multiplexer_->reclaim();
    multiplexer_.reset();
    host::print("terminal multiplex off; connected terminals disconnected\n");
}

void SimulatorSession::removeStation(const Args& a)
{
    need(a, 3, "remove station <port.address>");
    requireConfigurable();
    StationConfig* s = findStation(a[2]);
    if (s == nullptr) throw MonitorError("no station " + a[2]);
    for (auto it = definition_.stations.begin(); it != definition_.stations.end(); ++it) {
        if (&*it == s) { definition_.stations.erase(it); break; }
    }
    reconcileListeners();
    reconcileAccess();
}

void SimulatorSession::media(const Args& a)
{
    need(a, 2, "attach|detach <disk0|diskette0|tape0> [path] [ro|rw]");
    bool attach = eq(a[0], "attach");
    const std::string target = toLower(a[1]);
    if (target == "disk0") {
        requireConfigurable();
        if (attach) {
            need(a, 3, "attach disk0 <image> [ro|rw|overlay]");
            std::string path = resolvePath(a[2]);
            bool overlay = false;
            bool readOnly = false;
            if (a.size() > 3) {
                // `overlay` accepts writes and holds them in memory, so the
                // guest sees a writable disk while the image is never touched.
                overlay = eq(a[3], "overlay") || eq(a[3], "cow") || eq(a[3], "snapshot");
                readOnly = overlay || parseMode(a[3]);
            }
            reportVolume(path);
            definition_.volumePath = path;
            definition_.volumeOverlay = overlay;
            definition_.volumeReadOnly = readOnly;
        } else {
            definition_.volumePath.clear();
        }
        return;
    }
    if (target == "diskette0") {
        if (attach) {
            need(a, 3, "attach diskette0 <image> [ro|rw]");
            std::string path = resolvePath(a[2]);
            const bool readOnly = a.size() > 3 ? parseMode(a[3]) : disketteTab_.value_or(false);
            // A refused image leaves the drive and the definition as they were.
            if (machine_) monitor_->executeTokens({"attach", target, path, readOnly ? "ro" : "rw"});
            definition_.disketteReadOnly = readOnly;
            definition_.diskettePath = path;
        } else {
            definition_.diskettePath.clear();
            if (machine_) monitor_->executeTokens({"detach", target});
        }
        return;
    }
    if (target == "tape0") {
        if (!definition_.tape) definition_.tape = std::make_unique<TapeConfig>();
        if (attach) {
            need(a, 3, "attach tape0 <path> [ro|rw|new]");
            std::string path = resolvePath(a[2]);
            bool readOnly = tapeTab_.value_or(false);
            if (a.size() > 3 && eq(a[3], "new")) {
                // `new` asks for a blank writable tape when the path does
                // not exist yet; without it a missing path is refused.
                std::string why;
                if (!storage::openTapeBackend(path, false, why, true)) throw MonitorError(why);
                readOnly = false;
            } else if (a.size() > 3) {
                readOnly = parseMode(a[3]);
            }
            if (machine_) monitor_->executeTokens({"attach", target, path, readOnly ? "ro" : "rw"});
            definition_.tape->readOnly = readOnly;
            definition_.tape->path = path;
        } else {
            definition_.tape->path.clear();
            if (machine_) monitor_->executeTokens({"detach", target});
        }
        return;
    }
    throw MonitorError("unknown device '" + a[1] + "'");
}

bool SimulatorSession::confirm(const std::string& question, const std::string& refusal) const
{
    if (!sourceDirectories_.empty() || inputRedirected()) throw MonitorError(refusal);
    return host::OperatorIo::current().confirm(question);
}

// create disk0 <image> <size> [--yes]
// create diskette0 <image> <type> [sector-bytes] [--yes]
// create tape0 <path> <volid> [owner] [--yes]
//
// Writes a blank image (for a tape, one VOL1 label and two tape marks) and
// attaches it as `attach` would.  The definition records the attachment only,
// so `save config` writes an `attach` line.
void SimulatorSession::createMedia(const Args& a)
{
    const char* usage = "create disk0 <image> <size> [--yes] | create diskette0 <image> 8|5.25|2D|1 [sector-bytes] [--yes] | "
                        "create tape0 <path> <volid> [owner] [--yes]";
    Args words;
    bool yes = false;
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (eq(a[i], "--yes")) yes = true;
        else words.push_back(a[i]);
    }
    if (words.empty()) throw MonitorError(usage);
    const std::string target = toLower(words[0]);
    if (target == "floppy0" || target == "floppy")
        throw MonitorError("unknown device '" + words[0] + "'; the diskette drive is diskette0");
    const bool tape = target == "tape0";
    const bool disk = target == "disk0";
    if (!disk && !tape && target != "diskette0") throw MonitorError("unknown device '" + words[0] + "'");

    long long diskBytes = 0;
    storage::BlankMedia::DisketteFormat format;
    try {
        if (tape) {
            if (words.size() < 3 || words.size() > 4) throw MonitorError("create tape0 <path> <volid> [owner] [--yes]");
        } else if (disk) {
            if (words.size() != 3) throw MonitorError("create disk0 <image> <size> [--yes]   (size: 20M, 30M, 60M, 120M, 200M, ...)");
            diskBytes = storage::BlankMedia::parseDiskBytes(words[2]);
        } else {
            if (words.size() < 3 || words.size() > 4)
                throw MonitorError("create diskette0 <image> 8|5.25|2D|1 [128|256|512|1024] [--yes]");
            format = storage::BlankMedia::parseDisketteType(words[2], words.size() > 3 ? words[3] : "");
        }
    } catch (const std::invalid_argument& e) {
        throw MonitorError(e.what());
    }
    // The fixed disk is part of the machine definition, which is fixed once
    // the machine exists: fail before asking anything.
    if (disk) requireConfigurable();

    const std::string path = resolvePath(words[1]);
    std::error_code ec;
    // A tape may be a folder; an empty one holds nothing to lose.
    const bool folder = std::filesystem::is_directory(path, ec);
    if (folder && !tape) throw MonitorError(path + " is a folder");
    const bool exists = folder ? !std::filesystem::is_empty(path, ec) : std::filesystem::exists(path, ec);

    // What is in the slot now.  A guest can unload its tape, so a constructed
    // machine is asked; on the guest thread when it owns the machine.
    std::string occupant = disk   ? definition_.volumePath
                           : tape ? (definition_.tape ? definition_.tape->path : std::string())
                                  : definition_.diskettePath;
    if (!disk && machine_) {
        auto look = [this, &occupant, tape] {
            if (tape) {
                const auto* medium = machine_->media().tape.medium();
                occupant = medium != nullptr ? medium->path() : std::string();
            } else {
                const auto* medium = machine_->media().diskette.medium();
                occupant = medium != nullptr ? medium->path() : std::string();
            }
        };
        if (monitor_->shouldMarshal()) monitor_->runOnGuestThread(look);
        else look();
    }

    std::vector<std::string> consequences;
    if (exists) consequences.push_back(path + " exists and will be overwritten");
    if (!occupant.empty())
        consequences.push_back(target + " holds " + occupant + ", which will be " +
                               (disk ? "detached" : "ejected"));
    if (!consequences.empty() && !yes) {
        std::string what;
        for (std::size_t i = 0; i < consequences.size(); ++i) what += (i ? "; " : "") + consequences[i];
        if (!confirm(what + ". Continue?",
                     what + ": not done; use 'create ... --yes' to confirm from a command file or piped input")) {
            host::print("create cancelled\n");
            return;
        }
    }

    // Nobody else may have the image open: replacing it under another
    // emulator would pull the medium out from under its guest.
    if (!occupant.empty()) executeTokens({"detach", target});
    std::string why;
    if (exists && !folder && storage::BlankMedia::inUse(path, why))
        throw MonitorError(path + " is attached by another emulator (" + why + "); it was not overwritten" +
                           (occupant.empty() ? std::string() : "; " + target + " is now empty"));

    if (tape) {
        const std::string owner = words.size() > 3 ? words[3] : "S36REFEMU";
        if (!storage::initializeTape(path, words[2], owner, why)) throw MonitorError("create tape0: " + path + ": " + why);
        host::print("initialised tape {}: volume {}, owner {}\n", path,
                   storage::TapeLabel::normaliseVolumeId(words[2]), owner);
        executeTokens({"attach", target, path, "rw"});
        return;
    }

    try {
        if (disk) storage::BlankMedia::writeDisk(path, diskBytes, exists);
        else storage::BlankMedia::writeDiskette(path, format, exists);
    } catch (const std::runtime_error& e) {
        throw MonitorError(e.what());
    }
    host::print("created {}: {}\n", path,
               disk ? "blank fixed disk, " + storage::BlankMedia::describeDisk(diskBytes)
                    : "blank initialized diskette, " + format.describe());
    executeTokens({"attach", target, path});
}

void SimulatorSession::reportVolume(const std::string& path)
{
    std::unique_ptr<storage::DiskBackend> disk;
    try {
        disk = std::make_unique<storage::DiskBackend>(path, storage::VolumeMode::ReadOnly);
    } catch (const storage::FileNotFoundError&) {
        throw;
    } catch (const std::runtime_error& e) {
        throw MonitorError(e.what());
    }
    auto system = storage::Vtoc::readSystem(*disk);
    auto user = storage::Vtoc::readUser(*disk);
    host::print("volume {}: {} sectors, {} system and {} user VTOC entries\n",
               fileName(path), disk->sectorCount(), system.size(), user.size());
}

namespace {

std::string replayText(const EmulatorConfig& definition)
{
    try {
        return ConfigurationRenderer::renderReplay(definition);
    } catch (const std::invalid_argument& e) {
        throw MonitorError(e.what());
    }
}

}  // namespace

void SimulatorSession::saveConfig(const Args& a)
{
    if (a.size() < 3 || a.size() > 4 || !eq(a[1], "config") || (a.size() == 4 && !eq(a[3], "--force")))
        throw MonitorError("save config stdout|<file> [--force]");

    if (eq(a[2], "stdout")) {
        if (a.size() != 3) throw MonitorError("save config stdout");
        host::print("{}", replayText(definition_));
        return;
    }

    const std::string path = fullPath(resolvePath(a[2]));
    const bool force = a.size() == 4;
    // A command file must never consume its next command as an overwrite
    // response.  Scripts opt in explicitly with --force.
    if (std::filesystem::exists(path) && !force &&
        !confirm(path + " exists. Overwrite?",
                 path + " exists; use --force to overwrite from non-interactive input")) {
        host::print("save config cancelled\n");
        return;
    }
    writeConfig(path);
}

void SimulatorSession::writeConfig(const std::string& path)
{
    const std::string replay = replayText(definition_);
    std::filesystem::path directory = std::filesystem::path(path).parent_path();
    if (directory.empty()) directory = std::filesystem::current_path();
    if (!std::filesystem::is_directory(directory))
        throw MonitorError("folder \"" + directory.string() + "\" does not exist (for \"" + path + "\")");
    std::filesystem::path temporary = directory /
        ("." + std::filesystem::path(path).filename().string() + "." + host::HostFile::randomHex(32) + ".tmp");
    {
        std::ofstream out(temporary, std::ios::binary);
        if (!out) throw MonitorError("cannot write " + temporary.string());
        out << replay;
    }
    std::error_code ec;
    host::HostFile::replace(temporary, path, ec);
    if (ec) {
        std::filesystem::remove(temporary);
        throw MonitorError("cannot replace " + path + ": " + ec.message());
    }
    saved_.push_back({path, currentSettings()});
    host::print("configuration saved to {}\n", path);
}

bool SimulatorSession::checkFile(const std::string& path)
{
    std::set<std::string> active;
    std::function<bool(const std::string&)> check = [&](const std::string& file) -> bool {
        const std::string key = fullPath(file);
        std::ifstream in(key);
        if (!in) {
            host::print("{}: not found\n", file);
            return false;
        }
        if (!active.insert(key).second) {
            host::print("{}: recursive command file\n", file);
            return false;
        }
        const std::filesystem::path dir = std::filesystem::path(key).parent_path();
        bool ok = true;
        int lineNo = 0;
        std::string line;
        while (std::getline(in, line)) {
            ++lineNo;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::vector<std::string> a;
            try {
                a = CommandLine::tokenize(line);
            } catch (const std::exception& e) {
                host::print("{}:{}: {}\n", key, lineNo, e.what());
                ok = false;
                continue;
            }
            if (a.empty()) continue;
            if (CommandRegistry::find(a[0]) == nullptr) {
                host::print("{}:{}: {}\n", key, lineNo, CommandRegistry::unknownCommandMessage(a));
                ok = false;
                continue;
            }
            if (equalsIgnoreCase(a[0], "do") && a.size() > 1) {
                std::filesystem::path inc(a[1]);
                if (!inc.is_absolute()) inc = dir / inc;
                if (!check(inc.lexically_normal().string())) ok = false;
            }
        }
        active.erase(key);
        return ok;
    };
    return check(path);
}

std::string SimulatorSession::resolvePath(const std::string& path) const
{
    if (std::filesystem::path(path).is_absolute() || sourceDirectories_.empty()) return path;
    return (sourceDirectories_.back() / path).lexically_normal().string();
}

StationConfig& SimulatorSession::findOrCreateStation(const std::string& id)
{
    StationConfig* s = findStation(id);
    if (s != nullptr) return *s;
    StationConfig fresh;
    parseStationId(id, fresh.port, fresh.address);
    definition_.stations.push_back(fresh);
    return definition_.stations.back();
}

StationConfig* SimulatorSession::findStation(const std::string& id)
{
    int port = 0, address = 0;
    parseStationId(id, port, address);
    return definition_.findStation(port, address);
}

void SimulatorSession::requireConfigurable() const
{
    if (machineConstructed())
        throw MonitorError("machine definition is latched by the current IPL; use 'reset' before changing it");
}

}  // namespace sim36::monitor

namespace sim36::monitor {

// Freeze first: an operator may need minutes to describe the fault, and
// the evidence must describe the instant panic was requested, not whatever
// state the guest reaches while the questions are open.
void SimulatorSession::panic(const Args& a)
{
    if (a.size() != 1) throw MonitorError("panic");
    const bool running = monitor_ && monitor_->executionActive();
    if (monitor_) monitor_->stopExecutionForTeardown();

    // Without a dump the session goes on as it was.
    const auto resume = [&] {
        if (running) monitor_->executeTokens({"start"});
    };
    const std::optional<host::FaultReport> report = host::OperatorIo::current().askFault();
    if (!report) {
        resume();
        return;
    }

    std::vector<host::StationBackend*> backends;
    for (auto& kv : stationBackends_) backends.push_back(kv.second.get());
    std::vector<const host::Twx1Listener*> cables;
    for (const auto& cable : twx1_)
        if (cable) cables.push_back(cable.get());
    try {
        const std::string path =
            PanicDump::create(panicAnswer(report->happened), panicAnswer(report->reproduction), definition_,
                              machine_.get(), pendingTrace_, backends, cables, report->file);
        host::print("panic dump created: {}\n", path);
    } catch (const std::exception&) {
        resume();
        throw;
    }
    quitRequested_ = true;
}

std::string SimulatorSession::panicAnswer(const std::string& answer)
{
    std::size_t b = answer.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "(not provided)";
    std::size_t e = answer.find_last_not_of(" \t\r\n");
    return answer.substr(b, e - b + 1);
}

// extract snapshot <checkpoint> <section> <out> [--yes]
//
// One media section written to a host file (a folder for a folder tape)
// straight from the checkpoint; nothing is restored and the machine, if
// any, is not touched.  An existing <out> is replaced only on confirmation,
// as `create` replaces an image.
void SimulatorSession::snapshotExtract(const Args& a)
{
    const char* usage = "extract snapshot <checkpoint> disk0|diskette0|tape0|tape0.file <out> [--yes]";
    Args words;
    bool yes = false;
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (eq(a[i], "--yes")) yes = true;
        else words.push_back(a[i]);
    }
    if (words.size() != 4) throw MonitorError(usage);
    const std::string section = toLower(words[2]);
    if (!MachineSnapshot::isMediaSection(section))
        throw MonitorError("extract snapshot: " + words[2] + " is not a media section; use disk0, diskette0, "
                           "tape0 or tape0.file");
    const std::string path = resolvePath(words[1]);
    const std::string out = resolvePath(words[3]);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) throw MonitorError("extract snapshot: there is no " + path);
    if (std::filesystem::exists(std::filesystem::symlink_status(out, ec)) && !yes) {
        const std::string what = out + " exists and will be replaced";
        if (!confirm(what + ". Continue?",
                     what + ": not done; use 'extract snapshot ... --yes' to confirm from a command file or piped input")) {
            host::print("extract snapshot cancelled\n");
            return;
        }
    }
    MachineSnapshot::Extracted x;
    try {
        x = MachineSnapshot::extractMedium(path, section, out, true);
    } catch (const std::runtime_error& e) {
        throw MonitorError(std::string("extract snapshot: ") + e.what());
    }
    if (x.folder)
        host::print("snapshot: extracted {} from {}: {} files, {} bytes, to folder {}\n", section, path, x.files,
                   x.bytes, std::filesystem::absolute(out).string());
    else if (!x.extension.empty())
        host::print("snapshot: extracted {} ({} image) from {}: {} bytes to {}\n", section, x.extension, path, x.bytes,
                   std::filesystem::absolute(out).string());
    else
        host::print("snapshot: extracted {} from {}: {} bytes to {}\n", section, path, x.bytes,
                   std::filesystem::absolute(out).string());
}

void SimulatorSession::snapshot(const Args& a)
{
    need(a, 3, a[0] + " snapshot <checkpoint> ...");
    if (eq(a[0], "extract")) {
        snapshotExtract(a);
        return;
    }
    if (eq(a[0], "dump") || eq(a[0], "show")) {
        // Read from the file; the machine, if any, is not touched.
        Args b = a;
        b[2] = resolvePath(a[2]);
        host::print("{}", snapshotview::command(b));
        return;
    }
    if (a.size() != 3) throw MonitorError("save|load snapshot <checkpoint>");
    std::string path = resolvePath(a[2]);
    if (eq(a[0], "save")) {
        // The record is read from the monitor thread: the guest thread must
        // not be changing it underneath.
        if (monitor_ && monitor_->executionActive())
            throw MonitorError("save snapshot requires a stopped machine; 'stop' first");
        try {
            MachineSnapshot::save(path, definition_, machine_.get(), pendingTrace_);
        } catch (const std::runtime_error& e) {
            throw MonitorError(e.what());
        }
        host::print("snapshot: saved {} ({})\n", std::filesystem::absolute(path).string(),
                   machine_ ? "constructed" : "configurable");
        return;
    }

    MachineSnapshot::Loaded saved;
    try {
        saved = MachineSnapshot::load(path);
    } catch (const std::runtime_error& e) {
        throw MonitorError(e.what());
    }
    // The listeners are this session's, not the checkpoint's: the restored
    // machine comes up on the bindings the operator has now.
    MachineSnapshot::keepHostBindings(saved.config, definition_);
    // Restore into a trial machine first, with machine-owned station
    // backends that open nothing: a record that does not fit is refused
    // here, while the running machine, its listeners and its media are all
    // still intact.  Only then is the current machine released and the
    // checkpoint restored into the machine that replaces it.
    if (saved.powered) {
        std::string failure;
        bool fits = false;
        try {
            machine::Machine trial(saved.config);
            fits = trial.restoreCheckpoint(*saved.runtime, failure);
            // The open print jobs belong to the machine restored below.
            for (auto& printer : trial.printers()) printer->backend().dropJob();
        } catch (const std::exception& e) {
            failure = e.what();
        }
        if (!fits) {
            std::error_code ec;
            std::filesystem::remove_all(saved.mediaDirectory, ec);
            throw MonitorError("snapshot: " + failure + "; the current machine is unchanged");
        }
    }
    if (machine_) releaseMachine();
    if (multiplexer_) stopMultiplexer();
    multiplexerNeeded_ = false;
    disposeStationBackends();
    deleteSnapshotMedia();
    // The snapshot carries the machine's lines (hardware the guest has seen
    // in its UDT), but not their host side: a snusnu attachment is host
    // configuration, like a listener, and carries a credential.  Each line
    // the snapshot has keeps this session's snusnu settings for that line.
    std::vector<configuration::CommLineConfig> sessionLines = definition_.commLines;
    definition_ = saved.config;
    for (configuration::CommLineConfig& line : definition_.commLines)
        for (const configuration::CommLineConfig& own : sessionLines)
            if (own.line == line.line) {
                const std::string protocol = line.protocol;
                line = own;
                line.protocol = protocol;
            }
    pendingTrace_ = saved.trace;
    traceChosen_ = true;
    snapshotMediaDirectory_ = saved.mediaDirectory;
    if (!definition_.volumePath.empty()) reportVolume(definition_.volumePath);
    if (!saved.powered) {
        reconcileListeners();
        activated_ = true;
        reconcileAccess();
        host::print("snapshot: loaded configurable machine definition and media from {}\n",
                   std::filesystem::absolute(path).string());
        return;
    }
    try {
        reconcileListeners();
        activated_ = true;
        reconcileAccess();
        // The checkpoint's machine ran as the model it records.
        constructMachine(false);
        std::string failure;
        if (!machine_->restoreCheckpoint(*saved.runtime, failure)) throw MonitorError(failure);
        host::print("snapshot: restored constructed machine at IAR {:04X} after {} guest instructions\n",
                   machine_->state.msp.iar, machine_->msp().instructionsExecuted());
    } catch (...) {
        if (machine_) releaseMachine();
        throw;
    }
}

void SimulatorSession::deleteSnapshotMedia()
{
    if (snapshotMediaDirectory_.empty()) return;
    std::string owned = snapshotMediaDirectory_;
    snapshotMediaDirectory_.clear();
    std::error_code ec;
    if (std::filesystem::exists(owned, ec)) std::filesystem::remove_all(owned, ec);
}

}  // namespace sim36::monitor
