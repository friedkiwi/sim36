#include "Configuration/EmulatorConfig.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <type_traits>

#include <fmt/format.h>

#include "Configuration/ConfigError.h"
#include "Configuration/IplSourceTable.h"
#include "Devices/DeviceCodes.h"
#include "Firmware/FirmwareTable.h"
#include "Host/PrinterPdf.h"
#include "Storage/FileNotFoundError.h"
#include "Monitor/CommandRegistry.h"

namespace sim36::configuration {

using monitor::equalsIgnoreCase;

namespace {

std::string trim(const std::string& s)
{
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

// A boolean value.  Anything else is refused rather than read as "no": a
// typo such as `volume_readonly = ture` must not silently select the
// opposite of what was meant.
bool parseBool(const std::string& v, const std::string& key, const std::string& path, int line)
{
    const std::string s = monitor::toLower(v);
    if (s == "yes" || s == "true" || s == "1" || s == "on") return true;
    if (s == "no" || s == "false" || s == "0" || s == "off") return false;
    throw ConfigError(path, line, fmt::format(
        "{} = '{}' is not a boolean; use yes/no, on/off, true/false or 1/0", key, v));
}

// A non-negative number inside [min, max], written in decimal (base 10) or in
// hexadecimal (base 16, with an optional 0x prefix).  Every digit must be
// one: no sign, no trailing text, and nothing that narrows silently later -
// a port of 70000 used to reach the socket layer and wrap to 4464.
unsigned long parseUnsigned(const std::string& value, unsigned long min, unsigned long max, const std::string& key,
                            int base, const std::string& path, int line)
{
    std::string digits = trim(value);
    if (base == 16 && digits.size() >= 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
        digits = digits.substr(2);
    bool ok = !digits.empty() && digits.size() <= 10;
    for (char ch : digits)
        if (base == 16 ? !std::isxdigit(static_cast<unsigned char>(ch)) : !std::isdigit(static_cast<unsigned char>(ch)))
            ok = false;
    const unsigned long long n = ok ? std::strtoull(digits.c_str(), nullptr, base) : 0;
    if (!ok || n < min || n > max) {
        if (base == 16)
            throw ConfigError(path, line, fmt::format(
                "{} = '{}' is not a hexadecimal number from {:X} to {:X}", key, value, min, max));
        throw ConfigError(path, line, fmt::format(
            "{} = '{}' is not a decimal number from {} to {}", key, value, min, max));
    }
    return static_cast<unsigned long>(n);
}

// host:port, with the port a TCP port number.  The host is the text before
// the last colon, so an IPv6 literal such as ::1:2300 keeps its own colons.
void parseEndpoint(const std::string& v, const std::string& key, std::string& host, int& port,
                   const std::string& path, int line)
{
    std::size_t colon = v.rfind(':');
    if (colon == std::string::npos || colon < 1)
        throw ConfigError(path, line, fmt::format("{} = '{}' needs host:port", key, v));
    host = v.substr(0, colon);
    port = static_cast<int>(parseUnsigned(v.substr(colon + 1), 1, 65535, key + " port", 10, path, line));
}

// Trailing '#' or ';' comments, but only when preceded by whitespace so a
// value may legitimately contain one.
std::string stripComment(const std::string& v)
{
    for (std::size_t i = 1; i < v.size(); ++i)
        if ((v[i] == '#' || v[i] == ';') && std::isspace(static_cast<unsigned char>(v[i - 1])))
            return v.substr(0, i);
    return v;
}

}  // namespace

bool StationConfig::isPrinter() const { return equalsIgnoreCase(role, "printer"); }

bool operator==(const StationConfig& a, const StationConfig& b)
{
    // deviceCodeGiven is left out: it only tells a printer's explicit code
    // from the PB its role implies, and deviceCode already says which.
    return a.port == b.port && a.address == b.address && a.role == b.role && a.deviceCode == b.deviceCode &&
           a.listenPort == b.listenPort &&
           a.listenHost == b.listenHost && a.printerOutput == b.printerOutput &&
           a.printerOutputPath == b.printerOutputPath && a.printerPaper == b.printerPaper &&
           a.signOnAtIpl == b.signOnAtIpl && a.access == b.access;
}

const char* stationAccessName(StationAccess access)
{
    switch (access) {
        case StationAccess::Gui: return "gui";
        case StationAccess::Multiplex: return "multiplex";
        case StationAccess::Listener: return "listener";
        case StationAccess::Default: break;
    }
    return "default";
}

bool parseStationAccess(const std::string& text, StationAccess& access)
{
    for (StationAccess a : {StationAccess::Default, StationAccess::Gui, StationAccess::Multiplex, StationAccess::Listener})
        if (equalsIgnoreCase(text, stationAccessName(a))) {
            access = a;
            return true;
        }
    return false;
}

namespace {

// GUI terminals where the program has them, else the multiplexer.
StationRoute guiRoute(bool guiTerminals) { return guiTerminals ? StationRoute::Gui : StationRoute::Multiplex; }

}  // namespace

StationRoute EmulatorConfig::defaultRoute(bool guiTerminals) const
{
    if (terminalGui.value_or(false)) return guiRoute(guiTerminals);
    if (!stationMultiplex) return StationRoute::Listener;
    // Nothing chosen: the program's own way.
    return terminalGui ? StationRoute::Multiplex : guiRoute(guiTerminals);
}

StationRoute EmulatorConfig::routeOf(const StationConfig& station, bool guiTerminals) const
{
    if (twx1Bus(station.port)) return StationRoute::Cable;
    if (station.isPrinter()) return StationRoute::Listener;
    switch (station.access) {
        case StationAccess::Gui: return guiRoute(guiTerminals);
        case StationAccess::Multiplex: return StationRoute::Multiplex;
        case StationAccess::Listener: return StationRoute::Listener;
        case StationAccess::Default: break;
    }
    return defaultRoute(guiTerminals);
}

bool EmulatorConfig::followsMultiplexSwitch(const StationConfig& station) const
{
    return !station.isPrinter() && station.access == StationAccess::Default && !terminalGui.value_or(false);
}

bool EmulatorConfig::multiplexerNeeded(bool guiTerminals) const
{
    // The default display transport runs even with no station to offer.
    if (defaultRoute(guiTerminals) == StationRoute::Multiplex) return true;
    for (const StationConfig& s : stations)
        if (routeOf(s, guiTerminals) == StationRoute::Multiplex) return true;
    return false;
}

bool EmulatorConfig::guiFallback(bool guiTerminals) const
{
    if (guiTerminals) return false;
    for (const StationConfig& s : stations) {
        if (s.isPrinter() || twx1Bus(s.port)) continue;
        if (s.access == StationAccess::Gui ||
            (s.access == StationAccess::Default && terminalGui.value_or(false)))
            return true;
    }
    return false;
}

const std::vector<std::string>& StationConfig::roles()
{
    static const std::vector<std::string> r = {"console", "display", "printer"};
    return r;
}

static_assert(std::is_nothrow_move_constructible_v<EmulatorConfig> &&
                  std::is_nothrow_move_assignable_v<EmulatorConfig>,
              "an EmulatorConfig move must hand the members over, not copy them");

const char* modelOriginName(ModelOrigin origin)
{
    switch (origin) {
    case ModelOrigin::Explicit: return "set machine model";
    case ModelOrigin::UnitDefinitionTable: return "disk: IBM unit definition table";
    case ModelOrigin::IplDiskette: return "IPL diskette";
    case ModelOrigin::EmulatorTable: return "disk: SIM/36 unit definition table";
    case ModelOrigin::Default: break;
    }
    return "default";
}

EmulatorConfig::EmulatorConfig(const EmulatorConfig& other) { *this = other; }

EmulatorConfig& EmulatorConfig::operator=(const EmulatorConfig& other)
{
    if (this == &other) return *this;
    volumePath = other.volumePath;
    volumeReadOnly = other.volumeReadOnly;
    volumeOverlay = other.volumeOverlay;
    diskettePath = other.diskettePath;
    disketteReadOnly = other.disketteReadOnly;
    autoinstallCache = other.autoinstallCache;
    firmwarePaths = other.firmwarePaths;
    taskWorkAreaSectors = other.taskWorkAreaSectors;
    hostModel = other.hostModel;
    hostProcessorFeature = other.hostProcessorFeature;
    hostProcessorModel = other.hostProcessorModel;
    iplType = other.iplType;
    listenerAutoSignOn = other.listenerAutoSignOn;
    consoleSignOnRouterKey = other.consoleSignOnRouterKey;
    consoleSignOnUseRouter = other.consoleSignOnUseRouter;
    consoleSignOnStatement = other.consoleSignOnStatement;
    consoleSignOnRequest = other.consoleSignOnRequest;
    wsInteractive = other.wsInteractive;
    stationMultiplex = other.stationMultiplex;
    terminalGui = other.terminalGui;
    multiplexHost = other.multiplexHost;
    multiplexPort = other.multiplexPort;
    twx1 = other.twx1;
    iplSourceName = other.iplSourceName;
    iplOption = other.iplOption;
    model = other.model;
    modelOrigin = other.modelOrigin;
    modelEvidence = other.modelEvidence;
    cspType = other.cspType;
    cspAttachments = other.cspAttachments;
    mainStorageKb = other.mainStorageKb;
    stations = other.stations;
    tape = other.tape ? std::make_unique<TapeConfig>(*other.tape) : nullptr;
    commLines = other.commLines;
    return *this;
}

bool EmulatorConfig::parseCspAttachments(const std::string& text, std::string& out)
{
    std::string t;
    for (char ch : text) t.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    if (t != "default" && t != "none" && t != "slca-e") return false;
    out = t;
    return true;
}

void EmulatorConfig::validateStorage(const std::string& path) const
{
    if (mainStorageKb == 0 || ModelTable::isStorageSize(model, mainStorageKb)) return;
    throw ConfigError(path, 0, fmt::format("model {} does not take {}K of main storage; it takes {}", model,
                                           mainStorageKb, ModelTable::storageSizesText(model)));
}

bool CommLineConfig::isProtocol(const std::string& value)
{
    return equalsIgnoreCase(value, "sdlc");
}

std::string CommLineConfig::describeToken() const
{
    if (!snusnuTokenSource.empty()) return snusnuTokenSource;
    if (snusnuToken && !snusnuToken->empty()) return "(entered, not shown)";
    return "(none)";
}

std::vector<CommLineConfig> CommLineConfig::defaults()
{
    CommLineConfig line;
    line.line = kDefaultLine;
    return {line};
}

CommLineConfig* EmulatorConfig::findCommLine(int line)
{
    for (CommLineConfig& l : commLines)
        if (l.line == line) return &l;
    return nullptr;
}

const CommLineConfig* EmulatorConfig::findCommLine(int line) const
{
    for (const CommLineConfig& l : commLines)
        if (l.line == line) return &l;
    return nullptr;
}

void EmulatorConfig::setCommLine(const CommLineConfig& line)
{
    removeCommLine(line.line);
    auto at = std::find_if(commLines.begin(), commLines.end(),
                           [&line](const CommLineConfig& l) { return l.line > line.line; });
    commLines.insert(at, line);
}

bool EmulatorConfig::removeCommLine(int line)
{
    auto at = std::find_if(commLines.begin(), commLines.end(),
                           [line](const CommLineConfig& l) { return l.line == line; });
    if (at == commLines.end()) return false;
    commLines.erase(at);
    return true;
}

void EmulatorConfig::applyModelHostDefaults()
{
    const MachineModel& m = machineModel();
    if (!m.hostedM36) return;
    hostModel = m.hostModel;
    hostProcessorFeature = m.hostProcessorFeature;
    hostProcessorModel = m.hostProcessorModel;
}

CommLineConfig& EmulatorConfig::findOrCreateCommLine(int line)
{
    if (CommLineConfig* l = findCommLine(line)) return *l;
    CommLineConfig l;
    l.line = line;
    setCommLine(l);
    return *findCommLine(line);
}

bool EmulatorConfig::loadsFromDiskette() const
{
    if (equalsIgnoreCase(iplSourceName, "disk")) return false;
    return (IplSourceTable::encode(iplSourceName, "unattend") & IplSourceTable::kSourceMask) == 0;
}

bool EmulatorConfig::loadsFromTape() const
{
    return (IplSourceTable::encode(iplSourceName, "unattend") & IplSourceTable::kSourceMask) != 0;
}
bool EmulatorConfig::iplRequestsReload() const { return IplSourceTable::requestsReload(iplSourceName); }
int EmulatorConfig::iplSource() const { return IplSourceTable::encode(iplSourceName, iplType); }

const StationConfig* EmulatorConfig::console() const
{
    for (const StationConfig& s : stations)
        if (s.isConsole()) return &s;
    return nullptr;
}

StationConfig* EmulatorConfig::findStation(int port, int address)
{
    for (StationConfig& s : stations)
        if (s.port == port && s.address == address) return &s;
    return nullptr;
}

const StationConfig* EmulatorConfig::findStation(int port, int address) const
{
    for (const StationConfig& s : stations)
        if (s.port == port && s.address == address) return &s;
    return nullptr;
}

std::vector<StationConfig> EmulatorConfig::defaultStations()
{
    std::vector<StationConfig> stations;
    StationConfig console;
    console.port = 0;
    console.address = 0;
    console.role = "console";
    stations.push_back(console);
    for (int address = 1; address <= 6; ++address) {
        StationConfig s;
        s.port = 0;
        s.address = address;
        if (address == 1) {
            s.role = "printer";
            s.deviceCode = "PB";
            s.printerOutput = "console";
        } else {
            s.role = "display";
            s.listenPort = 2300 + address;
        }
        stations.push_back(s);
    }
    return stations;
}

void EmulatorConfig::applyDefaultStationsIfNoneDeclared()
{
    if (stations.empty()) stations = defaultStations();
}

EmulatorConfig EmulatorConfig::load(const std::string& path)
{
    EmulatorConfig c;
    // A model names its host's defaults; explicit host_* keys win wherever
    // they appear in the file.
    bool modelGiven = false, hostGiven = false;
    std::string section;
    StationConfig* station = nullptr;
    TapeConfig* tape = nullptr;
    int lineNo = 0;
    bool sawIplSource = false;
    bool sawLegacyLoadSource = false;

    std::ifstream in(path);
    if (!in) throw storage::FileNotFoundError::forPath(path);
    std::string raw;
    while (std::getline(in, raw)) {
        ++lineNo;
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;

        if (line[0] == '[') {
            std::size_t b = 0, e = line.size();
            while (b < e && (line[b] == '[' || line[b] == ']')) ++b;
            while (e > b && (line[e - 1] == '[' || line[e - 1] == ']')) --e;
            section = trim(line.substr(b, e - b));
            station = nullptr;
            tape = nullptr;
            if (section.size() >= 7 && equalsIgnoreCase(section.substr(0, 7), "station")) {
                std::string spec = trim(section.substr(7));
                std::size_t dot = spec.find('.');
                if (dot == std::string::npos || spec.find('.', dot + 1) != std::string::npos)
                    throw ConfigError(path, lineNo, "station needs port.address");
                StationConfig s;
                // Range-checked below with the reason for each bound.
                s.port = static_cast<int>(parseUnsigned(spec.substr(0, dot), 0, 65535,
                                                        "[" + section + "] port", 10, path, lineNo));
                s.address = static_cast<int>(parseUnsigned(spec.substr(dot + 1), 0, 65535,
                                                           "[" + section + "] address", 10, path, lineNo));
                if (s.address < 0 || s.address > 6)
                    throw ConfigError(path, lineNo,
                        "address must be 0-6");
                // The port is three bits too, and the controller packs it as
                // ((port & 7) << 4).  Without this check a port of 8 silently
                // aliased onto port 0 and two stations collided on one unit.
                if (s.port < 0 || s.port > 7)
                    throw ConfigError(path, lineNo,
                        "port must be 0-7");
                c.stations.push_back(s);
                station = &c.stations.back();
            } else if (equalsIgnoreCase(section, "tape")) {
                // A single tape drive.  Re-declaring [tape] replaces the earlier one.
                c.tape = std::make_unique<TapeConfig>();
                tape = c.tape.get();
            }
            continue;
        }

        std::size_t eq = line.find('=');
        if (eq == std::string::npos) throw ConfigError(path, lineNo, "expected key = value");
        std::string k = monitor::toLower(trim(line.substr(0, eq)));
        std::string v = trim(stripComment(line.substr(eq + 1)));

        auto boolValue = [&]() { return parseBool(v, k, path, lineNo); };

        if (section == "machine") {
            if (k == "volume") c.volumePath = v;
            else if (k == "volume_readonly") c.volumeReadOnly = boolValue();
            else if (k == "volume_overlay") c.volumeOverlay = boolValue();
            else if (k == "diskette") c.diskettePath = v;
            else if (k == "diskette_readonly") c.disketteReadOnly = boolValue();
            else if (k == "diskette_media" || k == "diskette_format" || k == "diskette_geometry")
                throw ConfigError(path, lineNo, fmt::format(
                    "'{}' is not a key; remove it", k));
            // Direct area word 1124 is sixteen bits wide.
            else if (k == "task_work_area_sectors")
                c.taskWorkAreaSectors = static_cast<int>(parseUnsigned(v, 0, 0xFFFF, k, 10, path, lineNo));
            // Checked against the model once the whole file is read.
            else if (k == "main_storage_kb")
                c.mainStorageKb = static_cast<int>(parseUnsigned(v, 0, 16384, k, 10, path, lineNo));
            else if (k == "host_model") { c.hostModel = v; hostGiven = true; }
            else if (k == "host_processor_model") { c.hostProcessorModel = v; hostGiven = true; }
            else if (k == "host_processor_feature") {
                hostGiven = true;
                // HEX, because the field is packed BCD written into guest
                // 08E6/08E7: the guest sees the digits, so 2270 must land as
                // 22 70.
                c.hostProcessorFeature = static_cast<int>(parseUnsigned(v, 0, 0xFFFF, k, 16, path, lineNo));
            } else if (k == "host_machine_type")
                throw ConfigError(path, lineNo,
                    "'host_machine_type' is obsolete; use host_model, "
                    "host_processor_feature and host_processor_model");
            else if (k == "ipl_type") {
                std::string type;
                if (!IplSourceTable::tryNormalizeType(v, type))
                    throw ConfigError(path, lineNo, "ipl_type must be attend/attended or unattend/unattended");
                c.iplType = type;
            } else if (k == "ipl_source") {
                if (sawLegacyLoadSource && !equalsIgnoreCase(c.iplSourceName, v))
                    throw ConfigError(path, lineNo,
                        "ipl_source conflicts with obsolete load_source; use only ipl_source");
                c.iplSourceName = v;
                sawIplSource = true;
            }
            else if (k == "load_source") {
                if (!equalsIgnoreCase(v, "disk") && !equalsIgnoreCase(v, "diskette") &&
                    !equalsIgnoreCase(v, "tape"))
                    throw ConfigError(path, lineNo,
                        "obsolete load_source must be 'disk', 'diskette', or 'tape'; use ipl_source");
                if (sawIplSource && !equalsIgnoreCase(c.iplSourceName, v))
                    throw ConfigError(path, lineNo,
                        "obsolete load_source conflicts with ipl_source; remove load_source");
                c.iplSourceName = v;
                sawLegacyLoadSource = true;
            } else if (k == "listener_auto_signon") c.listenerAutoSignOn = boolValue();
            else if (k == "security")
                throw ConfigError(path, lineNo,
                    "'security' has been removed; 'security = on' is now 'listener_auto_signon = off'");
            else if (k == "signon_use_router") c.consoleSignOnUseRouter = boolValue();
            else if (k == "signon_statement") c.consoleSignOnStatement = boolValue();
            else if (k == "signon_request") c.consoleSignOnRequest = boolValue();
            else if (k == "ws_interactive") c.wsInteractive = boolValue();
            else if (k == "station_multiplex") c.stationMultiplex = boolValue();
            else if (k == "station_multiplex_listen")
                parseEndpoint(v, k, c.multiplexHost, c.multiplexPort, path, lineNo);
            // The routing key lands in a three-byte ACE field (writeAddr24).
            else if (k == "signon_router_key")
                c.consoleSignOnRouterKey = static_cast<int>(parseUnsigned(v, 0, 0xFFFFFF, k, 16, path, lineNo));
            else if (k == "model") {
                if (!ModelTable::isKnown(v)) {
                    std::string names;
                    for (const std::string& m : ModelTable::known()) {
                        if (!names.empty()) names += ", ";
                        names += m;
                    }
                    throw ConfigError(path, lineNo, fmt::format(
                        "unknown model '{}'; known models are {}", v, names));
                }
                c.model = ModelTable::canonicalName(v);
                c.modelOrigin = ModelOrigin::Explicit;
                modelGiven = true;
            } else if (k == "csp_type") {
                if (!CspTypeTable::isKnown(v)) {
                    std::string names;
                    for (const std::string& t : CspTypeTable::known()) {
                        if (!names.empty()) names += ", ";
                        names += t;
                    }
                    throw ConfigError(path, lineNo, fmt::format(
                        "unknown CSP type '{}'; known types are {}", v, names));
                }
                c.cspType = v;
            } else if (k == "csp_attachments") {
                if (!parseCspAttachments(v, c.cspAttachments))
                    throw ConfigError(path, lineNo, fmt::format(
                        "csp_attachments must be default, slca-e or none, not '{}'", v));
            } else if (k.rfind("csp_ros_", 0) == 0) {
                const firmware::RosImage* ros = firmware::findFirmwareItem(k.substr(8));
                if (ros == nullptr) {
                    std::string names;
                    for (const firmware::RosImage& r : firmware::rosImages()) names += " csp_ros_" + r.item;
                    throw ConfigError(path, lineNo, fmt::format(
                        "unknown key '{}'; the models with an IPL ROS file are:{}", k, names));
                }
                if (v.empty()) c.firmwarePaths.erase(ros->item);
                else c.firmwarePaths[ros->item] = v;
            } else if (k == "csp_model")
                throw ConfigError(path, lineNo,
                    "'csp_model' is obsolete; use 'model' and 'csp_type'");
            else throw ConfigError(path, lineNo, "unknown machine key '" + k + "'");
        } else if (tape != nullptr) {
            if (k == "folder" || k == "path") tape->path = v;
            else if (k == "readonly") tape->readOnly = boolValue();
            else throw ConfigError(path, lineNo, fmt::format(
                "unknown tape key '{}'; a [tape] section takes 'path' (or 'folder') and 'readonly'", k));
        } else if (station != nullptr) {
            if (k == "role") {
                bool known = false;
                for (const std::string& r : StationConfig::roles()) if (equalsIgnoreCase(r, v)) known = true;
                if (!known)
                    throw ConfigError(path, lineNo, fmt::format(
                        "unknown role '{}'; a slot is one of {}", v, "console, display, printer"));
                station->role = v;
            } else if (k == "device_code") { station->deviceCode = v; station->deviceCodeGiven = true; }
            else if (k == "signon_at_ipl") station->signOnAtIpl = boolValue();
            else if (k == "listen") parseEndpoint(v, k, station->listenHost, station->listenPort, path, lineNo);
            else if (k == "output") station->printerOutput = monitor::toLower(v);
            else if (k == "output_file") station->printerOutputPath = v;
            else if (k == "paper") station->printerPaper = monitor::toLower(v);
            else throw ConfigError(path, lineNo, "unknown station key '" + k + "'");
        }
    }

    if (modelGiven && !hostGiven) c.applyModelHostDefaults();
    c.validate(path);
    return c;
}

void EmulatorConfig::validate(const std::string& path)
{
    if (volumePath.empty()) throw ConfigError(path, 0, "[machine] volume is required");

    validateStorage(path);

    if (!CspTypeTable::supportsModel(cspType, model))
        throw ConfigError(path, 0, fmt::format(
            "CSP type {} does not support machine model {}", cspType, model));

    std::string type;
    if (!IplSourceTable::tryNormalizeType(iplType, type))
        throw ConfigError(path, 0, "IPL type must be attend/attended or unattend/unattended");
    iplType = type;

    // SC21-9052 page 2-16: "The system console must be placed at work
    // station address 0."  A machine with no console never finishes IPL.
    if (console() == nullptr)
        throw ConfigError(path, 0,
            "a console is required at station 0.0");

    for (const StationConfig& s : stations)
        if (s.isPrinter() && s.isConsole())
            throw ConfigError(path, 0,
                "station 0.0 cannot be a printer; it is the system console");

    for (StationConfig& s : stations) {
        if (!s.isPrinter()) continue;
        // There is one virtual printer implementation. PB is therefore its
        // device identity, implied by the role rather than an independent
        // model-selection knob. Keep accepting explicit PB in old files,
        // but do not claim to emulate another physical printer personality.
        if (s.deviceCodeGiven && monitor::toLower(s.deviceCode) != "pb")
            throw ConfigError(path, 0, fmt::format(
                "station {}: a printer's device_code must be PB, not {}",
                s.id(), s.deviceCode));
        s.deviceCode = "PB";
    }

    // Every station's device code has to be one SSP knows, because SSP
    // resolves it in a table of its own and a code that is not in it leaves
    // the station unmatched.
    for (const StationConfig& s : stations) {
        const bool validOutput = s.printerOutput == "tn5250" || s.printerOutput == "console" ||
                                 s.printerOutput == "file" || s.printerOutput == "txtout" ||
                                 s.printerOutput == "pdfout";
        if (!validOutput)
            throw ConfigError(path, 0, "station " + s.id() +
                " printer output must be tn5250, console, file, txtout, or pdfout");
        if (!s.isPrinter() && (s.printerOutput != "tn5250" || !s.printerOutputPath.empty()))
            throw ConfigError(path, 0, "station " + s.id() + " is not a printer but has printer output configured");
        const bool pathOutput = s.printerOutput == "file" || s.printerOutput == "txtout" ||
                                s.printerOutput == "pdfout";
        if (s.isPrinter() && pathOutput && s.printerOutputPath.empty())
            throw ConfigError(path, 0, "station " + s.id() + " " + s.printerOutput + " output needs a path");
        if (s.isPrinter() && s.printerOutput == "pdfout") {
            // Every PDF needs the bundled font; a missing one would fail
            // the first job, long after the configuration looked fine.
            std::string searched;
            if (host::findPrinterFont(searched).empty())
                throw ConfigError(path, 0, "station " + s.id() +
                    " pdfout output needs fonts/IBMPlexMono-Regular.ttf; not found in " + searched);
        }
        if (s.isPrinter() && !pathOutput && !s.printerOutputPath.empty())
            throw ConfigError(path, 0, "station " + s.id() + " has an output path but does not use a file output");
        if (s.isPrinter() && s.printerOutput != "tn5250" && s.listenPort != 0)
            throw ConfigError(path, 0, "station " + s.id() +
                " cannot have both a local printer output and a TN5250 listener");
        const bool validPaper = s.printerPaper == "green" || s.printerPaper == "blue" ||
                                s.printerPaper == "gray" || s.printerPaper == "orange" ||
                                s.printerPaper == "white";
        if (!validPaper)
            throw ConfigError(path, 0, "station " + s.id() +
                " printer paper must be green, blue, gray, orange, or white");
        devices::DeviceCodes::Entry e;
        if (!devices::DeviceCodes::tryLookup(s.deviceCode, e))
            throw ConfigError(path, 0, fmt::format(
                "station {}: SSP does not know device_code {}; display codes: {}; printer codes: {}",
                s.id(), s.deviceCode, devices::DeviceCodes::knownCodes(false),
                devices::DeviceCodes::knownCodes(true)));
        if (e.isPrinter() != s.isPrinter())
            throw ConfigError(path, 0, fmt::format(
                "station {} is a {} but device_code {} is a {} code",
                s.id(), s.isPrinter() ? "printer" : "display", s.deviceCode,
                e.isPrinter() ? "printer" : "display"));
    }

    std::set<std::string> seen;
    for (const StationConfig& s : stations)
        if (!seen.insert(s.id()).second) throw ConfigError(path, 0, "duplicate station " + s.id());

    std::set<int> ports;
    for (const StationConfig& s : stations)
        if (s.listenPort != 0 && !ports.insert(s.listenPort).second)
            throw ConfigError(path, 0, "two stations share TCP port " + std::to_string(s.listenPort));
}

}  // namespace sim36::configuration
