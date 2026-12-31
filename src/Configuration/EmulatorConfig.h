// The editable machine definition: model, storage, media, stations and the
// session policy knobs.  The monitor owns one of these from the start; `ipl`
// validates and latches it into a constructed machine.
#pragma once

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Configuration/ModelTable.h"
#include "Configuration/Secret.h"

namespace sim36::configuration {

// How `set station <id> access` says a display station is reached.
enum class StationAccess { Default, Gui, Multiplex, Listener };
const char* stationAccessName(StationAccess access);
// False, and nothing stored, for a word that is none of the four.
bool parseStationAccess(const std::string& text, StationAccess& access);

// What serves a station once the settings and the program are taken together.
enum class StationRoute {
    Cable,       // a TWX1 bus: the cable has its terminals
    NotPlugged,  // a port the work station controller does not scan
    Gui,         // a terminal inside this program
    Multiplex,   // the station multiplexer
    Listener     // its own TN5250 port, if it has one; every printer
};

struct StationConfig {
    int port = 0;
    int address = 0;              // 0-6; the 3-bit twinax station address
    std::string role = "display";
    std::string deviceCode = "11";   // 3180 Model 2
    bool deviceCodeGiven = false;
    int listenPort = 0;
    std::string listenHost = "127.0.0.1";
    // A printer has exactly one host attachment.  "tn5250" uses the
    // listener above, "console" writes decoded output to stdout, and
    // "file" appends the guest's byte stream verbatim to printerOutputPath;
    // "txtout" and "pdfout" create one numbered, decoded file per print
    // job in the configured directory. PDF uses printerPaper for its form.
    // "tray" keeps each job there as a folder of its own (Host/PrintTray.h).
    std::string printerOutput = "tn5250";
    std::string printerOutputPath;
    std::string printerPaper = "green";
    // Work-station configuration record +0A: host ownership policy, not
    // AUTOSIGNON and not a bit copied into a guest block.
    bool signOnAtIpl = false;
    // Displays only; a printer's is always Default.
    StationAccess access = StationAccess::Default;

    std::string id() const { return std::to_string(port) + "." + std::to_string(address); }
    bool isPrinter() const;
    bool isConsole() const { return port == 0 && address == 0; }

    // Change the role as `set station <id> role` does: a printer is a PB, a
    // display that was a printer a 3180, and a display has no output.
    void changeRole(const std::string& newRole);
    // Change a printer's output as `set station <id> output` does: only a
    // file output keeps a path, and only tn5250 keeps the listener.
    void changeOutput(const std::string& output, const std::string& path);

    // The three roles a slot can have, a closed set.  The role decides the
    // device class in the six-byte configuration record and which kind of
    // 5250 client the host end will serve.
    static const std::vector<std::string>& roles();
};

// The station as `save config` must reproduce it: every field but
// deviceCodeGiven, which deviceCode already decides.
bool operator==(const StationConfig& a, const StationConfig& b);
inline bool operator!=(const StationConfig& a, const StationConfig& b) { return !(a == b); }

// A tape drive and, optionally, media to mount at power-on.  A directory is
// a legacy folder container; a regular or missing writable path is SIMH TAP.
// Leave path empty for an EMPTY drive.
struct TapeConfig {
    std::string path;
    // Writable by default: a tape's whole purpose is save/restore, and a save
    // writes it.
    bool readOnly = false;
};

// A communications line the machine presents to SSP, and its host side.
//
// The line itself is hardware: on an Advanced/36 a line is a port of a 2609
// communications IOP that OS/400 has given to the System/36 environment;
// power-on describes it to SSP as one unit definition table record
// (built by the A/36 communications layer), and SSP's CNFIGSSP, STATUS COMM and ENABLE all see
// the line through that record.  Line speed, station address, XID and the
// like are SSP's own (CNFIGICF line members), carried later in the line-open
// block.
//
// The host side says what is at the other end of the cable.  Without one the
// line is up with nothing connected: the modem and cable are there, no remote
// station answers.  With snusnu the line is carried by a WebSocket to a snusnu
// concentrator, as XIDs, link events and PIUs (src/Host/SnusnuLink).
struct CommLineConfig {
    // The S/36 line number.  The A/36 host's IPL code has a line bit for units 1..8
    // only (its 80 40 20 10 08 04 02 01 table), so those are the lines.
    static constexpr int kFirstLine = 1;
    static constexpr int kLastLine = 8;
    // A machine nobody has configured lines for has this one SDLC line.
    static constexpr int kDefaultLine = 1;

    // The public snusnu concentrator, used when no URL is configured (as
    // snusnu's own router does).  Connecting to it needs a router token.
    static constexpr const char* kDefaultSnusnuUrl = "wss://snusnu.crusty.computer/router/v1/ws";
    // The partner used when none is configured: the concentrator's own APING
    // service.
    static constexpr const char* kDefaultSnusnuPartner = "SNUSNU.PING";
    // The snusnuPartner of a line that only answers calls.
    static constexpr const char* kNoSnusnuPartner = "none";

    int line = kDefaultLine;
    // "sdlc" is the only protocol modelled: an SNA/SDLC line on the 2609's
    // EIA-232/V.24 port, the one line kind whose record has been observed on
    // a running Advanced/36.  SSP decides SDLC versus BSC per line member;
    // the hardware record is the same 2609 port either way.
    std::string protocol = "sdlc";

    // The host side: true when the line is carried by a snusnu concentrator.
    bool snusnu = false;
    // wss://<concentrator>/router/v1/ws, or ws:// to a loopback address;
    // empty selects kDefaultSnusnuUrl.
    std::string snusnuUrl;
    // Where the router credential comes from: "env:NAME" or "file:PATH".
    // These are references, safe to show and save; the credential itself
    // is read when the link starts.  A credential typed on the command line
    // is held in snusnuToken instead and is never shown or saved.
    std::string snusnuTokenSource;
    std::shared_ptr<const Secret> snusnuToken;
    // A PEM bundle that replaces the platform's trust store; empty uses the
    // platform's own (the system store, Apple SecTrust, Windows' store).
    std::string snusnuCaFile;
    // NETID.CP to present before the guest's XID3 has named its CP.
    std::string snusnuLocalCp;
    // NETID.NAME of the route a circuit is opened to when the guest calls;
    // empty selects kDefaultSnusnuPartner, kNoSnusnuPartner answers only.
    std::string snusnuPartner;

    static bool isProtocol(const std::string& value);
    // Whether the text is "env:..." or "file:...", and so no credential.
    static bool isTokenReference(const std::string& value);
    // The lines of a machine nobody has configured lines for.
    static std::vector<CommLineConfig> defaults();

    std::string id() const { return "line" + std::to_string(line); }
    std::string effectiveUrl() const { return snusnuUrl.empty() ? kDefaultSnusnuUrl : snusnuUrl; }
    // The NETID.NAME to call, or empty for a line that only answers.
    std::string effectivePartner() const
    {
        if (snusnuPartner == kNoSnusnuPartner) return {};
        return snusnuPartner.empty() ? kDefaultSnusnuPartner : snusnuPartner;
    }
    bool hasToken() const { return !snusnuTokenSource.empty() || (snusnuToken && !snusnuToken->empty()); }
    // "env:NAME", "file:PATH", "(entered, not shown)" or "(none)".
    std::string describeToken() const;
};

// A twinax bus whose cable is a TWX1 listener.  Port 0: the bus is modelled
// here, with the stations of the machine definition.
struct Twx1Config {
    std::string host = "127.0.0.1";
    int port = 0;

    bool enabled() const { return port != 0; }
    std::string endpoint() const { return host + ":" + std::to_string(port); }
};
inline bool operator==(const Twx1Config& a, const Twx1Config& b)
{
    return a.enabled() == b.enabled() && (!a.enabled() || (a.host == b.host && a.port == b.port));
}

// Where the machine model came from, in the order detection consults them.
enum class ModelOrigin {
    Explicit,             // `set machine model` or the INI `model` key
    UnitDefinitionTable,  // an IBM-written UDT system entry on the disk
    IplDiskette,          // the IPL diskette's program-product number
    EmulatorTable,        // the UDT SIM/36 wrote at the volume's last IPL
    Default,              // nothing to go on: advanced36
};
const char* modelOriginName(ModelOrigin origin);

class EmulatorConfig {
public:
    std::string volumePath;
    bool volumeReadOnly = false;
    // Writes are accepted and held in memory, never committed.  Takes
    // precedence over volumeReadOnly when set.
    bool volumeOverlay = false;
    // A flat diskette image to have in the drive at power-on, or empty for an
    // empty drive.  There is deliberately no geometry beside it: the volume
    // declares its own layout in VOL1.
    std::string diskettePath;
    bool disketteReadOnly = false;

    // Where `autoinstall` keeps the media it downloads; empty for the host's
    // per-user cache folder.  `set autoinstall cache <dir>|default`.
    std::string autoinstallCache;

    // The IPL ROS file a hardware CSP loads, per model ("5364" ->
    // "/roms/S36ROS.CSP"); a model with no entry uses its well-known file
    // name in the current folder.  `set firmware <model> <path>|default`,
    // INI `[machine] csp_ros_<model> = <path>`.  See docs/firmware.md.
    std::map<std::string, std::string> firmwarePaths;

    // Sectors of task work area, direct area word 1124.  SA21-9436's TWAL
    // entry: "The default value is 60 sectors."
    int taskWorkAreaSectors = 60;

    // The seven bytes the host processor description occupies in low
    // storage, measured on a running machine: EBCDIC "150" at 08E2..08E4,
    // packed BCD 2270 at 08E6/08E7, EBCDIC "440" at 0A88..0A8A.  They
    // describe the HOST, so they are configuration.
    std::string hostModel = "150";
    int hostProcessorFeature = 0x2270;
    std::string hostProcessorModel = "440";
    std::string iplType = "unattend";

    // Default AUTOSIGNON value for the transfer request the listener
    // synthesises for an attaching 5250 client.  Host policy; reaches no
    // guest storage.
    bool listenerAutoSignOn = false;

    // The router event key a console activation posts to the resident
    // command router.
    int consoleSignOnRouterKey = 0x14;
    bool consoleSignOnUseRouter = true;
    bool consoleSignOnStatement = false;
    bool consoleSignOnRequest = false;
    bool wsInteractive = false;

    // The default display transport: one listener serves every display
    // station.
    bool stationMultiplex = true;
    // `set terminal gui`: displays are terminals of the program itself.  Not
    // set, a program that has such terminals uses them and one that has none
    // does not.
    std::optional<bool> terminalGui;
    std::string multiplexHost = "127.0.0.1";
    int multiplexPort = 2300;
    // The twinax buses (ports) of the work station controller, by number.
    static constexpr int kTwinaxBuses = 8;
    std::array<Twx1Config, kTwinaxBuses> twx1;
    bool twx1Bus(int bus) const { return bus >= 0 && bus < kTwinaxBuses && twx1[static_cast<std::size_t>(bus)].enabled(); }
    // The 5362's work station controller code, which the microcode CSP runs,
    // scans ports 0 to 3: nothing on a higher port is ever addressed.
    static constexpr int kMicrocodeStationPorts = 4;
    bool portScanned(int port) const { return cspKind() != CspKind::Microcode || port < kMicrocodeStationPorts; }
    // A configured station on this port is one of ours to serve: the port is
    // not a TWX1 cable and the controller scans it.
    bool servesPort(int port) const { return !twx1Bus(port) && portScanned(port); }

    // The front panel's IPL-source selection.  It selects both where the
    // control processor obtains phase 1 and where phase 1 continues loading.
    std::string iplSourceName = "disk";
    // The panel's IPL option, the four hex digits a person keys before an
    // IPL from the panel (for example 1000 for the customer setup checkout).
    // Only the microcode CSP's panel presents it to the ROS; the
    // Advanced/36 CSP has no ROS to read it.
    int iplOption = 0x0000;

    // Machine identity is independent of the CSP implementation.  This lets
    // the virtual Advanced/36 CSP present any System/36 machine type to SSP;
    // ModelTable lists them.
    std::string model = "advanced36";
    std::string cspType = "advanced36";
    // The attachments on the microcode CSP's channel: `default`, the
    // model's standard set (on the 5362 the data storage attachment at B0
    // with the configured drives, and the work station controller at C0),
    // `slca-e`, that set and the 5362's communications line card at 40, or
    // `none`, an empty channel.  The native CSP has no channel and ignores
    // it.
    std::string cspAttachments = "default";
    // Whether CspAttachmentTable has the text (any case); normalises it
    // into `out`.
    static bool parseCspAttachments(const std::string& text, std::string& out);
    // Whether the channel carries the model's standard attachments.
    bool standardCspAttachments() const;
    // Whether the communications line card is on it too.
    bool cspLineCard() const;
    // The main storage installed, in K; 0 presents the model's largest size.
    // A chosen size must be one the model was sold with
    // (ModelTable::storageSizesKb); `set machine model` drops a size the new
    // model was not sold with.
    int mainStorageKb = 0;
    // Where `model` came from.  Only an explicit model is configuration;
    // otherwise the IPL detects it from the attached media (see
    // Machine/ModelDetection.h) and `save config` leaves it out.
    ModelOrigin modelOrigin = ModelOrigin::Default;
    // What the detection read, for `show machine`; empty unless detected.
    std::string modelEvidence;
    bool modelExplicit() const { return modelOrigin == ModelOrigin::Explicit; }

    // What serves a station in a program with, or without, GUI terminals.
    // Everything that asks how a station is reached asks here.
    StationRoute routeOf(const StationConfig& station, bool guiTerminals) const;
    // The same for a display whose access is `default`.
    StationRoute defaultRoute(bool guiTerminals) const;
    // The station takes its access from `set terminal multiplex`.
    bool followsMultiplexSwitch(const StationConfig& station) const;
    // The multiplexer has a station to serve, or nothing else would serve one.
    bool multiplexerNeeded(bool guiTerminals) const;
    // The settings ask for GUI terminals this program does not have.
    bool guiFallback(bool guiTerminals) const;

    std::vector<StationConfig> stations;
    std::unique_ptr<TapeConfig> tape;
    // Communications lines, kept in ascending line order.  Line 1 by
    // default; `set line1 none` removes it.
    std::vector<CommLineConfig> commLines = CommLineConfig::defaults();

    // The copy is written out because `tape` is a unique_ptr and a copy
    // must duplicate it.  Declaring it suppresses the implicit moves, so
    // they are defaulted here: a move hands the members over and cannot
    // throw.
    EmulatorConfig() = default;
    ~EmulatorConfig() = default;
    EmulatorConfig(const EmulatorConfig& other);
    EmulatorConfig& operator=(const EmulatorConfig& other);
    EmulatorConfig(EmulatorConfig&& other) noexcept = default;
    EmulatorConfig& operator=(EmulatorConfig&& other) noexcept = default;

    bool loadsFromDiskette() const;
    bool loadsFromTape() const;
    bool iplRequestsReload() const;
    int iplSource() const;
    CspKind cspKind() const { return CspTypeTable::kindOf(cspType); }
    std::string cspVariant() const { return CspTypeTable::variantOf(cspType); }
    int maxMainStorageKb() const { return ModelTable::maxStorageKb(model); }
    // What the IPL presents to SSP and what the machine installs.
    int installedStorageKb() const { return mainStorageKb != 0 ? mainStorageKb : maxMainStorageKb(); }
    // Throws ConfigError when mainStorageKb is set to a size the model was
    // not sold with.
    void validateStorage(const std::string& path) const;
    uint8_t systemCustomize1() const { return ModelTable::systemCustomize1(model); }
    const MachineModel& machineModel() const { return ModelTable::get(model); }

    // Install a model's hosted-machine defaults for the host-* fields.  A
    // model without a host keeps the fields; nothing writes them to guest
    // storage on such a machine.
    void applyModelHostDefaults();
    // Choose the model as `set machine model` does, with its host defaults.
    // The storage size is left alone: see dropStorageTheModelLacks.
    void chooseModel(const std::string& name);
    // `set machine model auto`: the next IPL detects the model.
    void chooseModelAutomatically();
    // Go back to the model's largest storage when it was not sold with the
    // chosen size.  Returns the size dropped, or 0.
    int dropStorageTheModelLacks();

    CommLineConfig* findCommLine(int line);
    const CommLineConfig* findCommLine(int line) const;
    // The line, defined as an SDLC line with nothing connected when it was not.
    CommLineConfig& findOrCreateCommLine(int line);
    // Define or replace a line, keeping the list in line order.
    void setCommLine(const CommLineConfig& line);
    // False when the line was not defined.
    bool removeCommLine(int line);

    const StationConfig* console() const;
    // Whether the station has a TCP listener of its own: a TN5250 printer,
    // or a display routed to its listener; never the console, nor a
    // station on a TWX1 bus.
    bool stationListens(const StationConfig& s, bool guiTerminals = false) const;
    StationConfig* findStation(int port, int address);
    const StationConfig* findStation(int port, int address) const;

    // The default machine's work stations, applied only when a configuration
    // declares none of its own: 0.0 the console, 0.1-0.6 displays listening
    // through the multiplexer; 0.1 is a PB printer writing to the console.
    // `set station default` installs the same set.
    static std::vector<StationConfig> defaultStations();
    void applyDefaultStationsIfNoneDeclared();

    // Choose the CSP type.  A model nobody chose becomes the type's default.
    void selectCspType(const std::string& type);

    // The legacy INI reader.  Throws ConfigError.
    static EmulatorConfig load(const std::string& path);

    // Validate a complete machine definition before any host resources are
    // opened.  Throws ConfigError with the first problem checkDefinition
    // (ConfigCheck.h) finds.
    void validate(const std::string& path);
    // Bring accepted values into the form the commands store them in: the
    // IPL type, a printer's device code, names in upper case.
    void normalize();
};

}  // namespace sim36::configuration
