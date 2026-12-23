#include "Configuration/EmulatorConfig.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <type_traits>

#include <fmt/format.h>
#include <fmt/ranges.h>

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
        "{} = '{}' is not a boolean; use yes or no (on/off, true/false and 1/0 are accepted too)", key, v));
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
           a.signOnAtIpl == b.signOnAtIpl;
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
    multiplexHost = other.multiplexHost;
    multiplexPort = other.multiplexPort;
    iplSourceName = other.iplSourceName;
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

const std::vector<std::string>& EmulatorConfig::cspAttachmentAddresses()
{
    // c0: the work station controller (bus coupler, controller processor,
    // twinax adapter).
    static const std::vector<std::string> addresses{"c0"};
    return addresses;
}

bool EmulatorConfig::parseCspAttachments(const std::string& text, std::string& out)
{
    std::string t;
    for (char ch : text)
        if (ch != ' ') t.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    if (t == "default" || t == "none") {
        out = t;
        return true;
    }
    if (t.empty()) return false;
    std::size_t at = 0;
    while (at <= t.size()) {
        const std::size_t comma = std::min(t.find(',', at), t.size());
        const std::string a = t.substr(at, comma - at);
        const auto& known = cspAttachmentAddresses();
        if (std::find(known.begin(), known.end(), a) == known.end()) return false;
        at = comma + 1;
    }
    out = t;
    return true;
}

bool EmulatorConfig::cspAttachmentSelected(const std::string& address) const
{
    if (cspAttachments == "default") return true;
    if (cspAttachments == "none") return false;
    std::size_t at = 0;
    while (at <= cspAttachments.size()) {
        const std::size_t comma = std::min(cspAttachments.find(',', at), cspAttachments.size());
        if (cspAttachments.substr(at, comma - at) == address) return true;
        at = comma + 1;
    }
    return false;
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
                        "address must be 0-6; the wire address is three bits with 111 reserved");
                // The port is three bits too, and the controller packs it as
                // ((port & 7) << 4).  Without this check a port of 8 silently
                // aliased onto port 0 and two stations collided on one unit.
                if (s.port < 0 || s.port > 7)
                    throw ConfigError(path, lineNo,
                        "port must be 0-7; WorkStationController.UnitAddress packs it "
                        "as ((port & 7) << 4), so a larger value aliases onto another "
                        "controller instead of failing");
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
                    "'{}' does not exist and will not: a System/36 diskette declares "
                    "its own geometry in VOL1, so the media size, the sector size, the "
                    "sectors per track and the cylinder count are all read off the "
                    "image. Point `diskette` at a flat image and it works.", k));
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
                    "'host_machine_type' has been replaced. It wrote a guessed 9402 "
                    "into guest 08E6/08E7; a DUMP MAIN on real hardware reads 2270 "
                    "there, and 08E2/0A88 turned out to be EBCDIC text rather than "
                    "binary. Use host_model, host_processor_feature and "
                    "host_processor_model.");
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
                    "'security' has been removed. It never reached guest storage: SSP "
                    "password security lives in the volume's SECDEF/$PRUID data and the "
                    "sign-on mode byte 0x08AB is #MSNIP/#MSCPR lifecycle state set from "
                    "the volume config. All it selected was the monitor listener's own "
                    "TFRM36 AUTOSIGNON default, now 'listener_auto_signon' - note the "
                    "inverted sense: old 'security = on' is 'listener_auto_signon = off'.");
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
                        "csp_attachments must be default, none or a list of channel addresses ({}), not '{}'",
                        fmt::join(cspAttachmentAddresses(), ", "), v));
            } else if (k.rfind("csp_ros_", 0) == 0) {
                const firmware::RosImage* ros = firmware::findRosImage(k.substr(8));
                if (ros == nullptr) {
                    std::string names;
                    for (const firmware::RosImage& r : firmware::rosImages()) names += " csp_ros_" + r.model;
                    throw ConfigError(path, lineNo, fmt::format(
                        "unknown key '{}'; the models with an IPL ROS file are:{}", k, names));
                }
                if (v.empty()) c.firmwarePaths.erase(ros->model);
                else c.firmwarePaths[ros->model] = v;
            } else if (k == "csp_model")
                throw ConfigError(path, lineNo,
                    "'csp_model' is obsolete: it conflated the machine model, the CSP "
                    "implementation and its variant. Use 'model' and 'csp_type'.");
            else throw ConfigError(path, lineNo, "unknown machine key '" + k + "'");
        } else if (tape != nullptr) {
            if (k == "folder" || k == "path") tape->path = v;
            else if (k == "readonly") tape->readOnly = boolValue();
            else throw ConfigError(path, lineNo, fmt::format(
                "unknown tape key '{}'; a [tape] section takes 'path' (or legacy 'folder') "
                "for media to mount at power-on and 'readonly' (yes|no). See RUNNING.md", k));
        } else if (station != nullptr) {
            if (k == "role") {
                bool known = false;
                for (const std::string& r : StationConfig::roles()) if (equalsIgnoreCase(r, v)) known = true;
                if (!known)
                    throw ConfigError(path, lineNo, fmt::format(
                        "unknown role '{}'; a slot is one of {}. The role is not "
                        "cosmetic: it sets the device class in the configuration "
                        "record `82` reports (record byte 1 bits 0x30, which "
                        "the A/36 host's 5250 printer test reads) and it decides which kind of "
                        "5250 client this endpoint will serve", v, "console, display, printer"));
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
            "a console is required at station 0.0 - SC21-9052 requires the system console "
            "at work station address 0, and phase 3 blocks waiting for a signed-on station");

    for (const StationConfig& s : stations)
        if (s.isPrinter() && s.isConsole())
            throw ConfigError(path, 0,
                "station 0.0 cannot be a printer - SC21-9052 page 2-16 puts the system "
                "console at work station address 0, and MSIPL phase 3 waits for a "
                "signed-on terminal unit block");

    for (StationConfig& s : stations) {
        if (!s.isPrinter()) continue;
        // There is one virtual printer implementation. PB is therefore its
        // device identity, implied by the role rather than an independent
        // model-selection knob. Keep accepting explicit PB in old files,
        // but do not claim to emulate another physical printer personality.
        if (s.deviceCodeGiven && monitor::toLower(s.deviceCode) != "pb")
            throw ConfigError(path, 0, fmt::format(
                "station {} uses the virtual printer role, whose device_code is PB; "
                "{} selects a different physical printer personality that sim36 does not emulate",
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
                    " pdfout output needs the bundled font fonts/IBMPlexMono-Regular.ttf, which is not installed "
                    "(looked in " + searched + ")");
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
                "station {} device_code = {} is not one SSP knows. MSIPL phase 2 "
                "matches record byte 1 and byte 3 against its own table of five-byte "
                "device signatures and takes everything else out of that table, so an "
                "unlisted code never resolves. Display codes: {}. Printer codes: {}",
                s.id(), s.deviceCode, devices::DeviceCodes::knownCodes(false),
                devices::DeviceCodes::knownCodes(true)));
        if (e.isPrinter() != s.isPrinter())
            throw ConfigError(path, 0, fmt::format(
                "station {} is a {} but device_code = {} is a {}'s - its device "
                "family byte {:02X} has (byte & 0x30) == {:02X}, which is what "
                "the A/36 host's 5250 printer test reads out of record byte 1",
                s.id(), s.isPrinter() ? "printer" : "display", s.deviceCode,
                e.isPrinter() ? "printer" : "display", e.family, e.family & 0x30));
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
