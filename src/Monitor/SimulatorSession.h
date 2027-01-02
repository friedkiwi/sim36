// The monitor-level chassis.  The editable definition and socket listeners
// exist independently; IPL latches them into a lazily constructed machine.
#pragma once

#include <array>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Configuration/ConfigCheck.h"
#include "Configuration/EmulatorConfig.h"
#include "Host/LocalTerminals.h"
#include "Host/OperatorIo.h"
#include "Host/StationBackend.h"
#include "Host/StationMultiplexer.h"
#include "Host/Twx1Listener.h"
#include "Machine/Machine.h"
#include "Monitor/AutoInstall.h"
#include "Monitor/SaveFileImport.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/Tracer.h"

namespace sim36::firmware {
struct FirmwareStatus;
struct RosLoad;
}

namespace sim36::install {
class InstallTarget;
class MediaCache;
struct ReleaseDefinition;
}

namespace sim36::monitor {

// An operator error: bad arguments, unknown command, refused operation.
// Reported as "error: <message>" interactively and as "<file>:<line>:
// <message>" from a command file.
class MonitorError : public host::TaskError {
public:
    using host::TaskError::TaskError;
};

// applyConfiguration refused a draft: every problem, with its field.  The
// message is the first problem's.
class ConfigurationError : public MonitorError {
public:
    explicit ConfigurationError(std::vector<configuration::ConfigProblem> problems)
        : MonitorError(problems.empty() ? std::string() : problems.front().message), problems_(std::move(problems)) {}
    const std::vector<configuration::ConfigProblem>& problems() const { return problems_; }

private:
    std::vector<configuration::ConfigProblem> problems_;
};

// A command file stopped at a line.  The message already carries the file
// name and line number.
class CommandFileError : public host::TaskError {
public:
    CommandFileError(const std::string& file, int line, const std::string& message)
        : TaskError(file + ":" + std::to_string(line) + ": " + message) {}
    // `failure`: what the dialog shows of the command that failed.
    CommandFileError(const std::string& file, int line, const std::string& message, host::TaskFailure failure)
        : TaskError(file + ":" + std::to_string(line) + ": " + message, std::move(failure)) {}
};

class AutoInstallTarget;
struct AutoInstallTestAccess;

// The operator panel as it stands.
struct PanelState {
    bool card = false;       // the panel's own program runs it
    int function = 0;        // 1 to E, 0 when the display shows none
    std::string key;         // normal, service or manual
    std::string display;
    bool asked = false;      // keyed, or a function's answer, since the last start
    // Console, program, processor, output display.
    std::array<bool, 4> lights{};
};

// What a program shows about the session, readable from any thread.
struct SessionStatus {
    bool open = false;                 // false: there is no session
    bool constructed = false;
    bool running = false;
    bool poweredOff = false;           // SSP or the panel switched the machine off
    bool iplComplete = false;          // SSP has ended its IPL
    int src = -1;                      // the system reference code; -1 when dark
    // The native CSP's machine is stopped at a check of this kind.
    bool programCheck = false;
    bool processorCheck = false;
    uint32_t disketteRequests = 0;     // counts up as the guest uses the drive
    std::string model;
    std::string cspType;
    bool microcodeCsp = false;
    std::string volume;                // paths; empty when nothing is attached
    std::string diskette;
    std::string tape;
    std::string multiplexerEndpoint;   // empty when it is not running
    std::vector<std::string> mediaLines;
    std::vector<std::string> guiStations;   // port.address, the console first
    // What `save config` would write, less the diskette and tape drives,
    // whose media change while a machine runs.  To compare, not to show.
    std::string settings;
};

// A file `save config` wrote, with SessionStatus::settings as they were then.
struct SavedConfig {
    std::string path;
    std::string settings;
    bool opened = false;   // the session is this file's machine now: an import
};

// One place a terminal can connect to besides the station multiplexer.
struct TerminalListener {
    int twx1Bus = -1;       // the bus of a TWX1 cable, or -1
    std::string station;    // port.address of a station with its own listener
    std::string endpoint;
    bool listening = false;
    std::string client;     // address:port; empty when none is connected
};

// The multiplexer asks the CHASSIS, not the machine, because it has to
// paint a correct screen with no machine at all: every field on it has a
// defined value before construction, rendered from the definition when the
// machine object does not exist yet.
class SimulatorSession : public host::IStationMultiplexerHost {
public:
    // A session whose startup command file has not yet been applied.
    // Services are activated by activateConfiguredServices() after the
    // complete definition is known.
    SimulatorSession();
    // A session from a legacy INI definition: listeners come up at once.
    explicit SimulatorSession(configuration::EmulatorConfig definition, bool guiTerminals = false);
    ~SimulatorSession();
    SimulatorSession(const SimulatorSession&) = delete;
    SimulatorSession& operator=(const SimulatorSession&) = delete;

    // This program has GUI terminals (docs/gui.md, "Terminals").  Say so
    // before the first command file; a program that never does has none.
    void setGuiTerminals(bool has)
    {
        guiTerminals_ = has;
        // Such a program shows the panel as well, its switch at Service.
        panelService_ = has ? std::optional<bool>(true) : std::nullopt;
    }
    // The GUI's terminals, one for each station it reaches: there from
    // activateConfiguredServices on.  Safe from any thread.
    host::LocalTerminals& localTerminals() { return localTerminals_; }
    // The station as this program serves it: console output of a printer
    // goes to the folder the program has for it.  The definition is not changed.
    static configuration::StationConfig served(const configuration::StationConfig& s);
    // Every connected TN5250 client and GUI terminal, in station order, then
    // the clients on the multiplexer's menu.  From the thread that runs the
    // commands.
    std::vector<host::TerminalSessionInfo> terminalSessions();

    // Nothing without a machine or on a CSP without a panel.  From the thread
    // that runs the commands.
    std::optional<PanelState> panelState();
    // The stations' own listeners in station order, then the TWX1 buses, as
    // the definition has them.  From the thread that runs the commands.
    std::vector<TerminalListener> terminalListeners() const;

    void activateConfiguredServices();

    // The session a program starts with: from a command file, a legacy INI
    // definition, or (empty) the built-in machine.  Throws when the file is
    // missing or stops at an error.
    static std::unique_ptr<SimulatorSession> open(const std::string& file, bool guiTerminals = false);
    // The same, but a command file that stops leaves the session as far as
    // it came, and `error` says where.
    static std::unique_ptr<SimulatorSession> open(const std::string& file, bool guiTerminals, std::exception_ptr& stopped);

    // The prompt, which also marks each command an executed file echoes.
    static constexpr const char* kPrompt = "sim36> ";

    // Executes every line of a command file.  With echo, each line is printed
    // behind the prompt first, as a scripted transcript.
    void executeFile(const std::string& path, bool echo);

    void execute(const std::string& line);
    void executeTokens(std::vector<std::string> tokens);

    bool quitRequested() const { return quitRequested_; }

    // Lexes every line of a command file and looks each verb up in the
    // registry, following `do` includes, without executing anything.  Prints
    // one line per problem and returns false when there was one.
    static bool checkFile(const std::string& path);
    const configuration::EmulatorConfig& definition() const { return definition_; }
    // Everything wrong with a draft of the definition, field by field:
    // checkDraft(), and whether a disk image other than the current one can
    // be opened.  Changes nothing and can be called with a machine running.
    std::vector<configuration::ConfigProblem> checkConfiguration(const configuration::EmulatorConfig& draft) const;
    // Replaces the definition with the draft in one step and brings the
    // listeners in line with it; what did not change keeps its clients.
    //  * Refused while a machine is constructed: reset first.
    //  * Throws ConfigurationError, changing nothing, unless every problem
    //    is one that only stops an IPL.
    //  * The diskette and tape drives stay as the session has them: they
    //    change while a machine runs, through `attach`, `detach` and `set`.
    //  * A listener that cannot open leaves its station (or the
    //    multiplexer, or the TWX1 bus) without one, as at the prompt: the
    //    draft is applied, a warning is printed, and the problem returned.
    std::vector<configuration::ConfigProblem> applyConfiguration(configuration::EmulatorConfig draft);
    // Where the terminal multiplexer listens; empty when it is not running.
    std::string multiplexerEndpoint() const;
    // The IPL ROS words a hardware CSP of `model` loads at power-on: the
    // configured file, else the well-known file in the current folder, else
    // (asked at the interactive prompt, or `yes`) downloaded from bitsavers
    // into the current folder.  Throws MonitorError naming the file, where
    // to get it and where to put it.
    firmware::RosLoad requireRos(const std::string& model, bool yes);

    // For a GUI (the commands `show firmware` and `fetch firmware`): the
    // state of one item (5362, 5362-panel, ...) for the path configured now,
    // and its download into `folder`, which returns the file's path.  The
    // configuration is not changed.  Throws MonitorError or host::Cancelled.
    firmware::FirmwareStatus firmwareStatus(const std::string& item) const;
    std::string downloadFirmware(const std::string& item, const std::string& folder);

    // `autoinstall` without questions: what it would do on `disk` (empty: the
    // attached one), and the installation, which returns when it is done.
    // Throws MonitorError when refused or failed, its failure() naming the
    // step, or host::Cancelled.
    AutoInstallPlan planAutoInstall(const std::string& release, const std::string& disk = {}) const;
    AutoInstallResult autoInstall(const AutoInstallRequest& request);

    // Power at the front panel.  At Service the machine is on and waits for the
    // panel, which needs the microcode CSP; at Normal it IPLs from the disk.
    void panelPowerOn(bool service);
    // The switch of a panel shown by the program, for the next machine.
    void setPanelSwitch(bool service) { panelService_ = service; }
    // Function 1 (disk) or 2 (reload) of a panel that is not the core's.
    void panelLoad(int function);

    // `savf` without questions: the machines (*M36) in an OS/400 save file,
    // one of them, what importing it would do, and the import, which returns
    // when it is done.  An import that fails or is cancelled leaves the files
    // and the session as they were, up to the moment the disk is copied.
    // Paths resolve as the command's do.  Throws MonitorError or
    // host::Cancelled.
    SaveFileContents listSaveFile(const std::string& path) const;
    SaveFileInspection inspectSaveFile(const std::string& path, const std::string& machine) const;
    SaveFileImportPlan planSaveFileImport(const std::string& path, const std::string& machine,
                                          const std::string& image = {}) const;
    SaveFileImportResult importSaveFile(const SaveFileImportRequest& request);

    // Any thread.
    SessionStatus status();
    // Session thread: the files saved since the last call, in order.
    std::vector<SavedConfig> takeSaved() { return std::exchange(saved_, {}); }

    // ---- IStationMultiplexerHost, called from the multiplexer's client
    // threads: they read the published view, never the machine.
    std::vector<host::MultiplexStationView> multiplexStations() override;
    std::string machineStatusText() override;
    std::vector<std::string> mediaLines() override;

private:
    using Args = std::vector<std::string>;

    void executeTokensCore(const Args& a);
    void executeAndPublish(const Args& a);
    bool guestOwnsMachine() const;
    // Detects the machine model from the attached media first, unless one
    // was set or (restoring a checkpoint) detectModel is false.
    void constructMachine(bool detectModel = true);
    // With another IPL source than the definition's, for the model it implies too.
    void constructMachineFrom(const std::string& iplSource);
    void releaseMachine();
    void resetMachine(const Args& a);
    void panic(const Args& a);
    static std::string panicAnswer(const std::string& answer);
    void snapshot(const Args& a);
    void snapshotExtract(const Args& a);
    void deleteSnapshotMedia();
    void setDefinition(const Args& a);
    void setTerminal(const Args& a);
    void setMachine(const Args& a);
    void dropStorageTheModelLacks();
    void setStorage(const std::string& value);
    void setDevice(const Args& a);
    void setStation(const Args& a);
    void setMultiplex(const Args& a);
    void setTerminalGui(const Args& a);
    configuration::StationRoute routeOf(const configuration::StationConfig& s) const
    {
        return definition_.routeOf(s, guiTerminals_);
    }
    // Bring the multiplexer and the GUI's terminals in line with the
    // definition after a change to how stations are reached.
    void reconcileAccess();
    // Say once that `gui` stations are on the multiplexer in this program.
    void reportGuiFallback(bool loading);
    // disconnect station <port.address>, disconnect client <address:port>,
    // reset station <port.address>
    void disconnect(const Args& a);
    // Its display is the microcode CSP's own; a terminal only shows it.
    bool onTwinax(const configuration::StationConfig& s) const;
    void disconnectStation(const Args& a);
    void resetStation(const Args& a);
    const configuration::StationConfig& connectableStation(const std::string& id, const std::string& command);
    void setTwx1(const Args& a);
    // Bring the TWX1 listeners in line with the definition.
    void reconcileTwx1();
    void closeMovedTwx1();
    void setLine(const Args& a);
    void showConfigurableStations();
    void showStatus();
    void getTerminalConfiguration();
    void showTerminals();
    void signalConstructedMachine();
    // An installation begins (1) or ends (-1): until it ends its machines
    // run at full speed, idle or not.
    void installing(int change);
    int installing_ = 0;
    void reconcileListeners();
    // Whether the backend is what the definition asks of the station.
    bool backendFits(const configuration::StationConfig& s, host::StationBackend* backend) const;
    // Close a station's backend, with a warning when a client is on it.
    void closeStationBackend(const std::string& id, bool defined);
    // Bring the multiplexer in line with a definition that replaced `old`.
    void reconcileMultiplexer(const configuration::EmulatorConfig& old);
    // A listener that cannot bind: collected while a draft is applied, else
    // an error or a warning (bindFailureIsFatal).
    void listenerFailed(configuration::ConfigField field, const std::string& message);
    void disposeStationBackends();
    void startMultiplexer();
    void reportMultiplexer();
    void stopMultiplexer();
    int multiplexDisplayStations() const;
    void removeStation(const Args& a);
    void media(const Args& a);
    void createMedia(const Args& a);
    // Ask the operator a yes/no question at the interactive prompt.  False
    // when the answer is not yes.  `refusal` is the error raised instead when
    // input is a command file or a pipe, which must never be read as an answer.
    bool confirm(const std::string& question, const std::string& refusal) const;
    // autoinstall list|<release> [--yes] [--offline]
    // (AutoInstallCommand.cpp)
    void autoinstall(const Args& a);
    void checkInstalled(const install::ReleaseDefinition& release, bool verbose, bool offline);
    void checkInstallable(const install::ReleaseDefinition& d, const std::string& namedDisk, bool force) const;
    // Every installation goes through here.
    AutoInstallResult installRelease(const install::ReleaseDefinition& d, const AutoInstallRequest& request);
    AutoInstallResult runInstallation(const install::ReleaseDefinition& d, const AutoInstallRequest& request);
    AutoInstallResult installFromMedia(const install::ReleaseDefinition& d, const AutoInstallRequest& request,
                                       AutoInstallTarget& target, const std::map<std::string, std::string>& volumes,
                                       const std::map<std::string, std::string>& firmwarePaths);
    // The constructed machine as the step engine drives it.
    std::unique_ptr<install::InstallTarget> autoInstallTarget();
    std::string autoInstallDisk(const std::string& named) const;
    std::string autoInstallCspChange(const install::ReleaseDefinition& d) const;
    void checkConfiguredFirmware(const std::string& item) const;
    std::string usableFirmware(const std::string& item) const;
    std::map<std::string, std::string> releaseFirmware(const install::ReleaseDefinition& d,
                                                       install::MediaCache& media) const;
    void setReleaseMachine(const install::ReleaseDefinition& d, const std::map<std::string, std::string>& firmwarePaths);
    void setAutoinstall(const Args& a);
    std::string autoinstallCacheFolder() const;
    // show|fetch|extract|load firmware, set firmware <model> <path>|default
    // (FirmwareCommand.cpp)
    void firmwareCommand(const Args& a);
    void setFirmware(const Args& a);
    std::string firmwarePath(const std::string& model) const;
    friend class AutoInstallTarget;
    // The doctests install definitions of their own.
    friend struct AutoInstallTestAccess;
    static void reportVolume(const std::string& path);
    static std::string mediaName(const std::string& path);
    static std::string fileSize(const std::string& path);
    static std::string disketteSize(const std::string& path);
    void saveConfig(const Args& a);
    // The definition as a command file, replacing `path` in one step.
    void writeConfig(const std::string& path);
    // savf list|inspect|import (SaveFileCommand.cpp)
    void saveFileCommand(const Args& a);
    // Why an import cannot put these files in place; empty when it can.
    std::string replaceProblem(const std::string& image, const std::string& config) const;
    std::string resolvePath(const std::string& path) const;
    configuration::StationConfig& findOrCreateStation(const std::string& id);
    configuration::StationConfig* findStation(const std::string& id);
    void requireConfigurable() const;
    bool machineConstructed() const { return machine_ != nullptr; }
    // Publish what other threads may read.  Called where the definition or
    // the machine changed, on the thread that owns them at that moment.
    void publishView();
    std::vector<host::MultiplexStationView> currentStations() const;
    std::vector<std::string> currentMediaLines() const;
    void bindStatusMonitor(const MonitorCli* monitor);
    std::vector<std::string> resolveRuntimePaths(const Args& a) const;
    bool inputRedirected() const;
    // A listener that cannot bind is an error in a command file or piped
    // input, and a warning at the interactive prompt.
    bool bindFailureIsFatal() const;

    configuration::EmulatorConfig definition_;
    // Where listenerFailed collects while applyConfiguration runs.
    std::vector<configuration::ConfigProblem>* applyWarnings_ = nullptr;
    // The mode `set diskette0` and `set tape0` chose for a medium attached
    // without one.
    std::optional<bool> disketteTab_;
    std::optional<bool> tapeTab_;
    std::unique_ptr<machine::Machine> machine_;
    // The machine the listeners' doorbell rings; set and cleared under the
    // gate the doorbell takes, so a socket thread never reaches a machine
    // that is being destroyed.
    std::mutex signalGate_;
    machine::Machine* signalTarget_ = nullptr;
    std::unique_ptr<MonitorCli> monitor_;
    // The view other threads read.  The station backends it points to are
    // this session's and outlive the machine.
    struct View {
        std::vector<host::MultiplexStationView> stations;
        SessionStatus status;
    };
    std::mutex viewGate_;
    View view_;
    const MonitorCli* statusMonitor_ = nullptr;   // null while there is no machine
    bool quitRequested_ = false;
    std::vector<SavedConfig> saved_;
    // For the next `ipl` alone, instead of the definition's.
    std::optional<std::string> iplSource_;
    // Where the panel's switch is while there is no machine; unset when the
    // program shows no panel.  A new machine takes it, an old one leaves it.
    std::optional<bool> panelService_;
    // SessionStatus::settings; empty when `save config` refuses a value.
    std::string currentSettings() const;
    std::vector<std::filesystem::path> sourceDirectories_;
    std::set<std::string> activeFiles_;
    std::map<std::string, std::unique_ptr<host::StationBackend>> stationBackends_;
    Tracer listenerTrace_;
    Tracer multiplexerTrace_;
    std::unique_ptr<host::StationMultiplexer> multiplexer_;
    host::LocalTerminals localTerminals_{&multiplexerTrace_};
    bool guiTerminals_ = false;
    // activateConfiguredServices has run: changes take effect at once.
    bool activated_ = false;
    // Whether the multiplexer was needed at the last look.  It is started
    // and stopped on a change, not retried after a port it could not bind.
    bool multiplexerNeeded_ = false;
    // A setting asked for GUI terminals and the operator has not heard that
    // this program has none.
    bool guiFallbackDue_ = false;
    // The TWX1 listeners by bus.  Outlive every machine, as the terminals
    // plugged into them do.
    std::array<std::unique_ptr<host::Twx1Listener>, configuration::EmulatorConfig::kTwinaxBuses> twx1_;
    uint32_t pendingTrace_ = TraceNone;
    // Whether the operator (or a snapshot) set the trace classes.  Until
    // then the microcode CSP starts with `trace src`, as a system unit's
    // panel shows the reference codes, and the native CSP with none.
    bool traceChosen_ = false;
    uint32_t startingTrace() const;
    std::string snapshotMediaDirectory_;
};

}  // namespace sim36::monitor
