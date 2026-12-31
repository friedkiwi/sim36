// `savf`: list, inspect and import the Advanced/36 machines (*M36) of an
// OS/400 save file.
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/SaveFileImport.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/BlankMedia.h"
#include "Storage/M36Object.h"
#include "Storage/SaveFile.h"
#include "Storage/WorkStationConfiguration.h"

namespace sim36::monitor {

namespace fs = std::filesystem;

using configuration::EmulatorConfig;
using configuration::StationConfig;
using storage::M36Object;
using storage::SaveFile;
using storage::SaveFileError;
using SspStation = storage::WorkStationConfiguration::Station;
using Kind = storage::WorkStationConfiguration::Kind;

namespace {

bool eq(const std::string& a, const char* b) { return equalsIgnoreCase(a, b); }

std::string fullPath(const std::string& path) { return fs::absolute(fs::u8path(path)).lexically_normal().u8string(); }

MonitorError fileError(const std::string& path, const std::string& problem)
{
    return MonitorError(fmt::format("savf: {}: {}", path, problem), problem);
}

std::string diskSize(long long bytes)
{
    return bytes % storage::BlankMedia::kMegabyte == 0 ? fmt::format("{}M", bytes / storage::BlankMedia::kMegabyte)
                                                       : fmt::format("{} bytes", bytes);
}

// The size rules of `create disk0`.
std::string diskProblem(long long bytes)
{
    try {
        storage::BlankMedia::parseDiskBytes(std::to_string(bytes));
    } catch (const std::invalid_argument&) {
        return fmt::format("a disk of {} bytes is not supported", bytes);
    }
    return {};
}

// A machine's name as a file name: letters, digits and $ # @ _ - . only, and
// none of the names Windows keeps for devices.  Empty when it is not one.
std::string fileStem(const std::string& name)
{
    if (name.empty() || name.front() == '.' || name.front() == '-' || name.back() == '.') return {};
    for (const char c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && std::strchr("$#@_-.", c) == nullptr) return {};
    std::string device = name.substr(0, name.find('.'));
    for (char& c : device) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const std::set<std::string> reserved = {"CON", "PRN", "AUX", "NUL", "CLOCK$", "CONIN$", "CONOUT$"};
    if (reserved.count(device) != 0) return {};
    if (device.size() == 4 && (device.rfind("COM", 0) == 0 || device.rfind("LPT", 0) == 0) &&
        std::isdigit(static_cast<unsigned char>(device[3])))
        return {};
    return name;
}

SaveFileMachine describe(const storage::SavedObject& o)
{
    SaveFileMachine m;
    m.name = o.name;
    m.library = o.library;
    m.owner = o.owner;
    return m;
}

// OS/400's automatic configuration names its printers PRT and a number.
bool isPrinterName(const std::string& name)
{
    return name.size() > 3 && name.compare(0, 3, "PRT") == 0 &&
           std::all_of(name.begin() + 3, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// SSP's stations.  Where it recorded no type, the device's name can say
// printer.  None on a disk without SSP.
std::vector<SspStation> stationsOf(const M36Object& machine)
{
    auto stations = storage::WorkStationConfiguration::stations(machine).value_or(std::vector<SspStation>());
    const std::vector<storage::M36Device> devices = machine.devices();
    for (SspStation& s : stations)
        if (s.kind == Kind::Unknown &&
            std::any_of(devices.begin(), devices.end(), [&](const storage::M36Device& d) {
                return d.controller == 1 && d.port == s.port && d.address == s.address && isPrinterName(d.name);
            }))
            s.kind = Kind::Printer;
    return stations;
}

// SIM/36's default stations, with the machine's printers.
std::vector<StationConfig> mapStations(const std::vector<SspStation>& ssp)
{
    std::vector<StationConfig> stations = EmulatorConfig::defaultStations();
    for (const SspStation& s : ssp) {
        auto at = std::find_if(stations.begin(), stations.end(),
                               [&](const StationConfig& c) { return c.port == s.port && c.address == s.address; });
        if (at != stations.end() && at->isConsole()) continue;
        if (s.kind == Kind::Printer) {
            if (at == stations.end()) {
                StationConfig added;
                added.port = s.port;
                added.address = s.address;
                at = stations.insert(stations.end(), added);
            }
            at->changeRole("printer");
            at->changeOutput("console", "");
        } else if (s.kind == Kind::Display && at != stations.end() && at->isPrinter()) {
            at->changeRole("display");
            at->listenPort = 2300 + s.address;   // as the other default displays
        }
    }
    return stations;
}

SaveFileInspection inspectionOf(const M36Object& machine, const std::vector<SspStation>& ssp)
{
    SaveFileInspection r;
    r.machine = describe(machine.object());
    r.machine.diskBytes = machine.diskBytes();
    r.machine.problem = diskProblem(machine.diskBytes());

    // SSP's stations are on controller 1.
    std::map<std::tuple<int, int, int>, SaveFileInspection::Station> stations;
    for (const SspStation& s : ssp) {
        auto& station = stations[{1, s.port, s.address}];
        station.ssp = s.id;
        const bool console = s.port == 0 && s.address == 0;
        station.type = console ? "console" : s.kind == Kind::Printer ? "printer" : s.kind == Kind::Display ? "display" : "";
        if (station.type == "printer") r.printers.push_back(fmt::format("{}.{}", s.port, s.address));
    }
    for (const storage::M36Device& d : machine.devices()) stations[{d.controller, d.port, d.address}].device = d.name;
    for (auto& [at, station] : stations) {
        const auto [controller, port, address] = at;
        station.address = fmt::format("{}{}.{}", controller == 1 ? "" : std::to_string(controller) + "/", port, address);
        r.stations.push_back(station);
    }
    return r;
}

// A machine in a save file with everything an import takes from it.
struct Source {
    SaveFile file;
    M36Object machine;
    std::vector<SspStation> ssp;

    Source(const std::string& path, const std::string& name)
        : file(path), machine(file, name),
          ssp(stationsOf(machine))
    {
    }
};

// Runs `work` on the save file, naming the file in its errors.
template <typename Work>
auto withFile(const std::string& path, Work&& work)
{
    try {
        return work();
    } catch (const SaveFileError& e) {
        throw fileError(path, e.what());
    }
}

// A file under a temporary name beside its place; gone unless committed.
class NewFile {
public:
    explicit NewFile(const fs::path& target)
        : target_(target),
          temporary_(target.parent_path() /
                     fs::u8path("." + target.filename().u8string() + "." + host::HostFile::randomHex(16) + ".tmp")),
          file_(host::HostFile::createNew(temporary_))
    {
        if (!file_) throw failure("cannot create", std::strerror(errno));
    }
    ~NewFile()
    {
        file_.reset();
        std::error_code ec;
        if (!committed_) fs::remove(temporary_, ec);
        if (!old_.empty()) fs::remove(old_, ec);
    }
    NewFile(const NewFile&) = delete;
    NewFile& operator=(const NewFile&) = delete;

    void write(const uint8_t* data, std::size_t n)
    {
        length_ += static_cast<long long>(n);
        // Blank pieces stay holes where the host allows.
        const bool blank = std::all_of(data, data + n, [](uint8_t b) { return b == 0; });
        if (blank ? !host::HostFile::seek(file_.get(), length_) : std::fwrite(data, 1, n, file_.get()) != n)
            throw failure("cannot write", std::strerror(errno));
    }
    void finish()
    {
        const bool synced = host::HostFile::sync(file_.get());
        const int err = errno;
        if (std::fclose(file_.release()) != 0 || !synced) throw failure("cannot write", std::strerror(err));
        std::error_code ec;
        fs::resize_file(temporary_, static_cast<std::uintmax_t>(length_), ec);
        if (ec) throw failure("cannot write", ec.message());
    }
    void commit()
    {
        std::error_code ec;
        host::HostFile::replace(temporary_, target_, ec);
        if (ec) throw failure("cannot replace", ec.message());
        committed_ = true;
    }

    // Before commit(): a copy of the file that is there, for undo().
    void keepOld()
    {
        std::error_code ec;
        if (!fs::exists(target_, ec)) return;
        old_ = fs::path(temporary_).replace_extension(".old");
        fs::copy_file(target_, old_, ec);
        if (ec) throw failure("cannot copy", ec.message());
        const fs::file_time_type written = fs::last_write_time(target_, ec);
        if (!ec) fs::last_write_time(old_, written, ec);
    }
    // After commit(): the place as it was before.  False when it is not.
    bool undo()
    {
        std::error_code ec;
        if (old_.empty()) fs::remove(target_, ec);
        else host::HostFile::replace(old_, target_, ec);
        if (!ec) old_.clear();
        return !ec;
    }
    // After an undo() that failed: the copy stays, being the only one.  Empty
    // when there was no file.
    fs::path leaveOld() { return std::exchange(old_, {}); }

private:
    MonitorError failure(const char* what, const std::string& why) const
    {
        const std::string problem = fmt::format("{} {}: {}", what, target_.u8string(), why);
        return MonitorError("savf: " + problem, problem);
    }

    fs::path target_;
    fs::path temporary_;
    fs::path old_;
    host::UniqueFile file_;
    long long length_ = 0;
    bool committed_ = false;
};

bool sameFile(const std::string& a, const std::string& b)
{
    std::error_code ec;
    return a == b || fs::equivalent(fs::u8path(a), fs::u8path(b), ec);
}

}  // namespace

SaveFileContents SimulatorSession::listSaveFile(const std::string& path) const
{
    const std::string resolved = resolvePath(path);
    return withFile(resolved, [&] {
        SaveFile file(resolved);
        SaveFileContents r;
        r.path = resolved;
        r.bytes = file.bytes();
        r.system = file.system();
        r.serial = file.serial();
        r.release = file.release();
        r.savedAt = file.savedAt();
        r.objects = file.objects().size();
        for (const storage::SavedObject& o : M36Object::list(file)) {
            SaveFileMachine m = describe(o);
            try {
                m.diskBytes = M36Object(file, o.name).diskBytes();
                m.problem = diskProblem(m.diskBytes);
            } catch (const SaveFileError& e) {
                m.problem = e.what();
            }
            r.machines.push_back(std::move(m));
        }
        return r;
    });
}

SaveFileInspection SimulatorSession::inspectSaveFile(const std::string& path, const std::string& machine) const
{
    const std::string resolved = resolvePath(path);
    return withFile(resolved, [&] {
        const Source source(resolved, machine);
        return inspectionOf(source.machine, source.ssp);
    });
}

SaveFileImportPlan SimulatorSession::planSaveFileImport(const std::string& path, const std::string& machine,
                                                        const std::string& image) const
{
    SaveFileImportPlan plan;
    plan.inspection = inspectSaveFile(path, machine);
    const SaveFileMachine& m = plan.inspection.machine;
    plan.machineReset = machineConstructed();
    plan.machineRunning = monitor_ && monitor_->executionActive();
    EmulatorConfig now = definition_;
    now.applyDefaultStationsIfNoneDeclared();
    plan.sessionReplaced =
        ConfigurationRenderer::renderCommands(now) != ConfigurationRenderer::renderCommands(EmulatorConfig());
    plan.problem = m.problem;

    std::string named = image;
    if (named.empty()) {
        const std::string stem = fileStem(m.name);
        if (stem.empty()) {
            if (plan.problem.empty()) plan.problem = fmt::format("'{}' cannot be a file name; name an image file", m.name);
            return plan;
        }
        named = stem + ".img";
    }
    plan.image = fullPath(resolvePath(named));
    fs::path config = fs::u8path(plan.image);
    config.replace_extension(".sim");
    plan.config = config.u8string();
    std::error_code ec;
    plan.imageExists = fs::exists(fs::u8path(plan.image), ec);
    plan.configExists = fs::exists(config, ec);
    if (!plan.problem.empty()) return plan;

    const fs::path folder = config.parent_path();
    const std::string source = fullPath(resolvePath(path));
    std::string why;
    if (!fs::is_directory(folder, ec)) {
        plan.problem = "folder \"" + folder.u8string() + "\" does not exist";
    } else if (plan.image == plan.config) {
        plan.problem = "the image cannot have the ending .sim";
    } else if (sameFile(plan.image, source) || sameFile(plan.config, source)) {
        plan.problem = "the import would overwrite the save file";
    } else if (plan.imageExists && !(machineConstructed() && sameFile(plan.image, fullPath(definition_.volumePath))) &&
               storage::BlankMedia::inUse(plan.image, why)) {
        plan.problem = plan.image + " is in use by another emulator (" + why + ")";
    } else if (plan.problem = replaceProblem(plan.image, plan.config); plan.problem.empty()) {
        const fs::space_info space = fs::space(folder, ec);
        if (!ec && space.available < static_cast<std::uintmax_t>(m.diskBytes))
            plan.problem = fmt::format("not enough space for {} in {}", diskSize(m.diskBytes), folder.u8string());
    }
    return plan;
}

std::string SimulatorSession::replaceProblem(const std::string& image, const std::string& config) const
{
    std::string why;
    const bool attached = machineConstructed() && sameFile(image, fullPath(definition_.volumePath));
    if (!host::HostFile::mayReplace(fs::u8path(image), attached, why)) return image + " " + why;
    if (!host::HostFile::mayReplace(fs::u8path(config), false, why)) return config + " " + why;
    return {};
}

SaveFileImportResult SimulatorSession::importSaveFile(const SaveFileImportRequest& request)
{
    const std::string path = resolvePath(request.file);
    const SaveFileImportPlan plan = planSaveFileImport(request.file, request.machine, request.image);
    if (!plan.problem.empty()) throw fileError(path, plan.problem);
    if (!request.overwriteFiles && (plan.imageExists || plan.configExists))
        throw fileError(path, (plan.imageExists ? plan.image : plan.config) + " exists; it was not overwritten");
    if (!request.replaceSession && plan.sessionReplaced)
        throw fileError(path, "the session has a configuration; it was not replaced");
    if (!request.resetMachine && plan.machineReset)
        throw fileError(path, "a machine is constructed; it was not reset");

    SaveFileImportResult result;
    result.image = plan.image;
    result.config = plan.config;
    const std::string& name = plan.inspection.machine.name;
    host::runTask(host::TaskKind::Import, name, [&] {
        // Everything that can fail fails before anything changes: both files
        // are complete under temporary names, and may take their places.
        NewFile image(fs::u8path(plan.image)), config(fs::u8path(plan.config));
        const std::vector<SspStation> ssp = withFile(path, [&] {
            Source source(path, request.machine);
            host::TaskProgress progress;
            progress.done = 0;
            progress.total = source.machine.diskBytes();
            progress.text = "copying the disk";
            source.machine.readDisk([&](const uint8_t* data, std::size_t n) {
                host::OperatorIo::current().cancellation().check();
                image.write(data, n);
                progress.done += static_cast<long long>(n);
                host::OperatorIo::current().taskAdvanced(progress);
            });
            return source.ssp;
        });
        image.finish();
        EmulatorConfig machine;
        machine.volumePath = plan.image;
        machine.stations = mapStations(ssp);
        machine.normalize();
        const std::string commands = ConfigurationRenderer::renderReplay(machine);
        config.write(reinterpret_cast<const uint8_t*>(commands.data()), commands.size());
        config.finish();
        if (const std::string problem = replaceProblem(plan.image, plan.config); !problem.empty())
            throw fileError(path, problem);
        config.keepOld();
        host::OperatorIo::current().cancellation().check();

        if (machineConstructed()) {
            if (monitor_ && monitor_->executionActive()) executeTokens({"stop"});
            executeTokens({"reset", "--yes"});
        }
        std::string why;
        std::error_code ec;
        if (fs::exists(fs::u8path(plan.image), ec) && storage::BlankMedia::inUse(plan.image, why))
            throw fileError(path, plan.image + " is in use by another emulator (" + why + ")");
        // The disk goes last: its old image cannot be brought back.
        config.commit();
        try {
            image.commit();
        } catch (const MonitorError& e) {
            if (config.undo()) throw;
            const fs::path old = config.leaveOld();
            throw fileError(path, e.failure().reason + "; " + plan.config + " is new" +
                                      (old.empty() ? "" : ", the old one is " + old.u8string()));
        }
        host::print("imported: disk0, {}\n", diskSize(plan.inspection.machine.diskBytes));
        for (const std::string& printer : plan.inspection.printers) host::print("imported: printer {}\n", printer);

        // Media of the configuration being replaced.
        if (!definition_.diskettePath.empty()) executeTokens({"detach", "diskette0"});
        if (definition_.tape && !definition_.tape->path.empty()) executeTokens({"detach", "tape0"});
        const std::string volume = std::exchange(definition_.volumePath, plan.image);   // it need not be described again
        try {
            for (const configuration::ConfigProblem& p : applyConfiguration(std::move(machine)))
                result.warnings.push_back(p.message);
        } catch (const std::exception&) {
            definition_.volumePath = volume;
            throw;
        }
        saved_.push_back({plan.config, currentSettings(), true});
        host::print("configuration saved to {}\n", plan.config);
    });
    return result;
}

// savf list <file>
// savf inspect <file> <machine>
// savf import <file> <machine> [image] [--yes]
void SimulatorSession::saveFileCommand(const Args& a)
{
    const char* usage = "usage: savf list <file> | savf inspect <file> <machine> | savf import <file> <machine> [image] [--yes]";
    Args words;
    bool yes = false;
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (eq(a[i], "--yes")) yes = true;
        else if (a[i].rfind("--", 0) == 0) throw MonitorError("unknown option '" + a[i] + "'; " + usage);
        else words.push_back(a[i]);
    }

    if (words.size() == 2 && eq(words[0], "list")) {
        const SaveFileContents r = listSaveFile(words[1]);
        host::print("save file {}\n  size     {} bytes\n  saved    {}\n  release  {}\n  system   {}, serial {}\n"
                    "  objects  {}\n",
                    r.path, r.bytes, r.savedAt, r.release, r.system, r.serial.empty() ? "unknown" : r.serial, r.objects);
        if (r.machines.empty()) {
            host::print("no Advanced/36 machines (*M36)\n");
            return;
        }
        host::print("{:<10} | {:<10} | {:<10} | {}\n", "machine", "library", "owner", "disk");
        for (const SaveFileMachine& m : r.machines)
            host::print("{:<10} | {:<10} | {:<10} | {}\n", m.name, m.library, m.owner,
                        m.problem.empty() ? diskSize(m.diskBytes) : m.problem);
        return;
    }
    if (words.size() == 3 && eq(words[0], "inspect")) {
        const SaveFileInspection r = inspectSaveFile(words[1], words[2]);
        host::print("machine {}, disk {}\n", r.machine.name, diskSize(r.machine.diskBytes));
        if (!r.stations.empty()) host::print("{:<8} | {:<10} | {:<3} | {}\n", "station", "device", "SSP", "type");
        auto orDash = [](const std::string& t) { return t.empty() ? std::string("-") : t; };
        for (const SaveFileInspection::Station& t : r.stations)
            host::print("{:<8} | {:<10} | {:<3} | {}\n", t.address, orDash(t.device), orDash(t.ssp), orDash(t.type));
        if (!r.machine.problem.empty()) host::print("cannot be imported: {}\n", r.machine.problem);
        return;
    }
    if (words.size() < 3 || words.size() > 4 || !eq(words[0], "import")) throw MonitorError(usage);

    SaveFileImportRequest request;
    request.file = words[1];
    request.machine = words[2];
    if (words.size() > 3) request.image = words[3];
    const SaveFileImportPlan plan = planSaveFileImport(request.file, request.machine, request.image);
    if (!plan.problem.empty()) throw fileError(resolvePath(request.file), plan.problem);
    request.overwriteFiles = plan.imageExists || plan.configExists;
    request.replaceSession = plan.sessionReplaced;
    request.resetMachine = plan.machineReset;
    std::vector<std::string> consequences;
    if (plan.imageExists) consequences.push_back(plan.image + " exists and will be overwritten");
    if (plan.configExists) consequences.push_back(plan.config + " exists and will be overwritten");
    if (plan.machineReset)
        consequences.push_back(std::string("the machine is ") + (plan.machineRunning ? "running" : "constructed") +
                               " and will be reset");
    if (plan.sessionReplaced) consequences.push_back("this session's configuration will be replaced");
    if (!consequences.empty() && !yes) {
        std::string what;
        for (std::size_t i = 0; i < consequences.size(); ++i) what += (i ? "; " : "") + consequences[i];
        if (!confirm(what + ". Continue?",
                     what + ": not done; use 'savf import ... --yes' to confirm from a command file or piped input")) {
            host::print("savf import cancelled\n");
            return;
        }
    }
    importSaveFile(request);
}

}  // namespace sim36::monitor
