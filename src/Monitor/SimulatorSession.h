// The monitor-level chassis.  The editable definition and socket listeners
// exist independently; IPL latches them into a lazily constructed machine.
#pragma once

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "Configuration/ConfigCheck.h"
#include "Configuration/EmulatorConfig.h"
#include "Host/StationBackend.h"
#include "Host/StationMultiplexer.h"
#include "Host/Twx1Listener.h"
#include "Machine/Machine.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/Tracer.h"

namespace sim36::firmware {
struct RosLoad;
}

namespace sim36::monitor {

// An operator error: bad arguments, unknown command, refused operation.
// Reported as "error: <message>" interactively and as "<file>:<line>:
// <message>" from a command file.
class MonitorError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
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
class CommandFileError : public std::runtime_error {
public:
    CommandFileError(const std::string& file, int line, const std::string& message)
        : std::runtime_error(file + ":" + std::to_string(line) + ": " + message) {}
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
    explicit SimulatorSession(configuration::EmulatorConfig definition);
    ~SimulatorSession();
    SimulatorSession(const SimulatorSession&) = delete;
    SimulatorSession& operator=(const SimulatorSession&) = delete;

    void activateConfiguredServices();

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

    // ---- IStationMultiplexerHost
    std::vector<host::MultiplexStationView> multiplexStations() override;
    std::string machineStatusText() override;
    std::vector<std::string> mediaLines() override;

private:
    using Args = std::vector<std::string>;

    void executeTokensCore(const Args& a);
    // Detects the machine model from the attached media first, unless one
    // was set or (restoring a checkpoint) detectModel is false.
    void constructMachine(bool detectModel = true);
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
    void setStorage(const std::string& value);
    void setDevice(const Args& a);
    void setStation(const Args& a);
    void setMultiplex(const Args& a);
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
    // autoinstall list|<release> [--yes] [--force] [--offline]
    // (AutoInstallCommand.cpp)
    void autoinstall(const Args& a);
    void checkInstalled(const std::string& id, bool verbose);
    void setAutoinstall(const Args& a);
    std::string autoinstallCacheFolder() const;
    // show|fetch|extract|load firmware, set firmware <model> <path>|default
    // (FirmwareCommand.cpp)
    void firmwareCommand(const Args& a);
    void setFirmware(const Args& a);
    std::string firmwarePath(const std::string& model) const;
    friend class AutoInstallTarget;
    static void reportVolume(const std::string& path);
    static std::string mediaName(const std::string& path);
    static std::string fileSize(const std::string& path);
    static std::string disketteSize(const std::string& path);
    void saveConfig(const Args& a);
    std::string resolvePath(const std::string& path) const;
    configuration::StationConfig& findOrCreateStation(const std::string& id);
    configuration::StationConfig* findStation(const std::string& id);
    void requireConfigurable() const;
    bool machineConstructed() const { return machine_ != nullptr; }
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
    bool quitRequested_ = false;
    std::vector<std::filesystem::path> sourceDirectories_;
    std::set<std::string> activeFiles_;
    std::map<std::string, std::unique_ptr<host::StationBackend>> stationBackends_;
    Tracer listenerTrace_;
    Tracer multiplexerTrace_;
    std::unique_ptr<host::StationMultiplexer> multiplexer_;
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
