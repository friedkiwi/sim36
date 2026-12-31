// `savf`: list, inspect and import the Advanced/36 machines (*M36) of an
// OS/400 save file.
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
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

using configuration::CommLineConfig;
using configuration::EmulatorConfig;
using configuration::StationConfig;
using storage::M36Configuration;
using storage::M36Object;
using storage::SaveFile;
using storage::SaveFileError;
using SspStation = storage::WorkStationConfiguration::Station;

namespace {

bool eq(const std::string& a, const char* b) { return equalsIgnoreCase(a, b); }

std::string fullPath(const std::string& path) { return fs::absolute(fs::u8path(path)).lexically_normal().u8string(); }

MonitorError fileError(const std::string& path, const std::string& problem)
{
    return MonitorError(fmt::format("savf: {}: {}", path, problem), problem);
}

std::string joined(const std::vector<std::string>& words)
{
    std::string s;
    for (const std::string& w : words) s += (s.empty() ? "" : ", ") + w;
    return s;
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

// ---- the machine's configuration as SIM/36 has it

struct Mapping {
    std::vector<StationConfig> stations;
    std::vector<CommLineConfig> lines;
    std::vector<std::string> imported;
    std::vector<SaveFileInspection::Skipped> skipped;
};

StationConfig stationFor(const SspStation& ssp, bool signOnAtIpl)
{
    StationConfig s;
    s.port = ssp.port;
    s.address = ssp.address;
    if (s.isConsole()) {
        s.role = "console";
    } else if (!ssp.display) {
        s.changeRole("printer");
        s.changeOutput("console", "");
        return s;
    } else {
        // As the default stations have it, 2302 for 0.2, and on from there.
        s.listenPort = 2300 + 10 * s.port + s.address;
    }
    s.signOnAtIpl = signOnAtIpl;
    return s;
}

// The configuration says which addresses have a device and SSP's table what
// each one is.  A station needs both.
void mapStations(const M36Configuration& c, const std::optional<std::vector<SspStation>>& ssp, Mapping& out)
{
    const std::string& controller = c.controllers[0];
    if (!ssp) {
        out.skipped.push_back({"stations", "SSP's work station table is not on the disk; defaults are used"});
        return;
    }
    const bool mapped = controller == M36Configuration::kDevices;
    std::set<std::pair<int, int>> seen;
    std::vector<StationConfig> stations;
    std::vector<std::string> ids, unmapped, signOn;
    for (const SspStation& s : *ssp) {
        if (s.port >= M36Configuration::kPorts || s.address >= M36Configuration::kAddresses ||
            !seen.insert({s.port, s.address}).second)
            continue;
        const M36Configuration::Device* device = c.find(1, s.port, s.address);
        if (controller.empty() || (mapped && device == nullptr)) {
            unmapped.push_back(fmt::format("{}.{}", s.port, s.address));
            continue;
        }
        stations.push_back(stationFor(s, mapped && device->signOnAtIpl));
        ids.push_back(stations.back().id());
        if (stations.back().signOnAtIpl) signOn.push_back(stations.back().id());
    }
    if (stations.empty()) {
        out.skipped.push_back({"stations", "none is both in the configuration and in SSP; defaults are used"});
        return;
    }
    if (std::none_of(stations.begin(), stations.end(), [](const StationConfig& s) { return s.isConsole(); })) {
        StationConfig console;
        console.role = "console";
        stations.insert(stations.begin(), console);
    }
    out.stations = std::move(stations);
    out.imported.push_back("stations " + joined(ids));
    if (!signOn.empty()) out.imported.push_back("sign-on at IPL on " + joined(signOn));
    if (!unmapped.empty()) out.skipped.push_back({"stations " + joined(unmapped), "no device is mapped to them"});
    if (mapped) {
        const auto others = std::count_if(c.devices.begin(), c.devices.end(), [&](const M36Configuration::Device& d) {
            return d.controller == 1 && seen.count({d.port, d.address}) == 0;
        });
        if (others > 0) out.skipped.push_back({fmt::format("{} other device addresses", others), "not configured in SSP"});
    }
}

Mapping mapConfiguration(const std::optional<M36Configuration>& c, const std::optional<std::vector<SspStation>>& ssp)
{
    Mapping out;
    out.stations = EmulatorConfig::defaultStations();
    out.lines = CommLineConfig::defaults();
    if (!c) {
        out.skipped.push_back({"stations and lines", "no configuration of a known layout; defaults are used"});
        return out;
    }
    mapStations(*c, ssp, out);
    for (std::size_t i = 1; i < c->controllers.size(); ++i)
        if (!c->controllers[i].empty())
            out.skipped.push_back({fmt::format("work station controller {}", i + 1), "SIM/36 has one"});

    out.lines.clear();
    std::vector<std::string> lines;
    for (std::size_t i = 0; i < c->lines.size(); ++i) {
        if (c->lines[i].empty()) continue;
        const int number = static_cast<int>(i) + 1;
        if (number <= 2) {
            CommLineConfig line;
            line.line = number;
            out.lines.push_back(line);
            lines.push_back(line.id());
        } else if (number <= CommLineConfig::kLastLine) {
            out.skipped.push_back({fmt::format("line{}", number), "its place in the file is not confirmed"});
        } else {
            out.skipped.push_back({fmt::format("line {}", number), "token ring is not supported"});
        }
    }
    if (!lines.empty()) out.imported.push_back("communications " + joined(lines) + ", not connected");

    if (!c->tape1.empty() || !c->tape2.empty() || !c->cartridge.empty() || !c->diskette.empty())
        out.skipped.push_back({"tape and diskette devices", "SIM/36 always has tape0 and diskette0"});
    out.skipped.push_back({"display and printer models", "not in the configuration; defaults are used"});
    out.skipped.push_back({"IPL type and automatic sign-on", "not located in the file"});
    out.skipped.push_back({"user profile, device names and spooling", "OS/400 settings"});
    return out;
}

SaveFileInspection inspectionOf(const M36Object& machine, const std::optional<M36Configuration>& c,
                                const std::optional<std::vector<SspStation>>& ssp, const Mapping& mapping)
{
    SaveFileInspection r;
    r.machine = describe(machine.object());
    r.machine.diskBytes = machine.diskBytes();
    r.machine.problem = diskProblem(machine.diskBytes());
    auto add = [&](const std::string& name, const std::string& value) {
        r.properties.push_back({name, value.empty() ? "none" : value});
    };
    add("library", r.machine.library);
    add("owner", r.machine.owner);
    add("compression", storage::saveCompressionName(machine.object().compression));
    add("disk", fmt::format("{}, {} sectors", diskSize(machine.diskBytes()), machine.sectorCount()));
    if (c) {
        add("user profile", c->userProfile);
        for (std::size_t i = 0; i < c->controllers.size(); ++i)
            add(fmt::format("controller {}", i + 1),
                c->controllers[i] == M36Configuration::kDevices ? "mapped by device" : c->controllers[i]);
        // With a whole controller mapped the names say nothing.
        for (const M36Configuration::Device& d : c->devices) {
            if (c->controllers[static_cast<std::size_t>(d.controller - 1)] != M36Configuration::kDevices) continue;
            std::string value = d.name;
            if (d.controller == 1 && ssp)
                for (const SspStation& s : *ssp)
                    if (s.port == d.port && s.address == d.address)
                        value += fmt::format(", SSP {} {}", s.display ? "display" : "printer", s.id);
            if (d.signOnAtIpl) value += ", sign-on at IPL";
            add(fmt::format("station {}{}", d.controller == 1 ? "" : fmt::format("{}/", d.controller), d.id()), value);
        }
        add("tape T1", c->tape1);
        add("tape T2", c->tape2);
        add("tape TC", c->cartridge);
        add("diskette I1", c->diskette);
        for (std::size_t i = 0; i < c->lines.size(); ++i)
            if (!c->lines[i].empty()) add(fmt::format("line {}", i + 1), c->lines[i]);
    }
    r.imported.push_back("disk0, " + diskSize(machine.diskBytes()));
    r.imported.insert(r.imported.end(), mapping.imported.begin(), mapping.imported.end());
    r.skipped = mapping.skipped;
    return r;
}

// A machine in a save file with everything an import takes from it.
struct Source {
    SaveFile file;
    M36Object machine;
    Mapping mapping;
    SaveFileInspection inspection;

    Source(const std::string& path, const std::string& name) : file(path), machine(file, name)
    {
        const auto ssp = storage::WorkStationConfiguration::stations(machine);
        const auto configuration = machine.configuration();
        mapping = mapConfiguration(configuration, ssp);
        inspection = inspectionOf(machine, configuration, ssp, mapping);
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

// The image under a temporary name beside its place; gone unless committed.
class NewImage {
public:
    explicit NewImage(const fs::path& target)
        : target_(target),
          temporary_(target.parent_path() /
                     fs::u8path("." + target.filename().u8string() + "." + host::HostFile::randomHex(16) + ".tmp")),
          file_(std::fopen(temporary_.string().c_str(), "wbx"))
    {
        if (!file_) throw failure("cannot create", std::strerror(errno));
    }
    ~NewImage()
    {
        file_.reset();
        std::error_code ec;
        if (!committed_) fs::remove(temporary_, ec);
    }
    NewImage(const NewImage&) = delete;
    NewImage& operator=(const NewImage&) = delete;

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

private:
    MonitorError failure(const char* what, const std::string& why) const
    {
        return MonitorError(fmt::format("savf: {} {}: {}", what, target_.u8string(), why));
    }

    fs::path target_;
    fs::path temporary_;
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
    return withFile(resolved, [&] { return Source(resolved, machine).inspection; });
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
    } else if (fs::is_directory(fs::u8path(plan.image), ec) || fs::is_directory(config, ec)) {
        plan.problem = (fs::is_directory(config, ec) ? plan.config : plan.image) + " is a folder";
    } else if (plan.image == plan.config) {
        plan.problem = "the image cannot have the ending .sim";
    } else if (sameFile(plan.image, source) || sameFile(plan.config, source)) {
        plan.problem = "the import would overwrite the save file";
    } else if (plan.imageExists && !(machineConstructed() && sameFile(plan.image, fullPath(definition_.volumePath))) &&
               storage::BlankMedia::inUse(plan.image, why)) {
        plan.problem = plan.image + " is in use by another emulator (" + why + ")";
    } else {
        const fs::space_info space = fs::space(folder, ec);
        if (!ec && space.available < static_cast<std::uintmax_t>(m.diskBytes))
            plan.problem = fmt::format("not enough space for {} in {}", diskSize(m.diskBytes), folder.u8string());
    }
    return plan;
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
        // Everything that can fail in the file fails before anything changes.
        NewImage image(fs::u8path(plan.image));
        const Mapping mapping = withFile(path, [&] {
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
            return source.mapping;
        });
        image.finish();
        host::OperatorIo::current().cancellation().check();

        if (machineConstructed()) {
            if (monitor_ && monitor_->executionActive()) executeTokens({"stop"});
            executeTokens({"reset", "--yes"});
        }
        std::string why;
        std::error_code ec;
        if (fs::exists(fs::u8path(plan.image), ec) && storage::BlankMedia::inUse(plan.image, why))
            throw fileError(path, plan.image + " is in use by another emulator (" + why + ")");
        image.commit();

        // Media of the configuration being replaced.
        if (!definition_.diskettePath.empty()) executeTokens({"detach", "diskette0"});
        if (definition_.tape && !definition_.tape->path.empty()) executeTokens({"detach", "tape0"});
        EmulatorConfig machine;
        machine.volumePath = plan.image;
        machine.stations = mapping.stations;
        machine.commLines = mapping.lines;
        for (const configuration::ConfigProblem& p : applyConfiguration(std::move(machine)))
            result.warnings.push_back(p.message);
        writeConfig(plan.config);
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
    auto showSkipped = [](const SaveFileInspection& r) {
        for (const SaveFileInspection::Skipped& s : r.skipped)
            host::print("not imported: {}: {}\n", s.setting, s.reason);
    };
    if (words.size() == 3 && eq(words[0], "inspect")) {
        const SaveFileInspection r = inspectSaveFile(words[1], words[2]);
        host::print("machine {}\n", r.machine.name);
        for (const SaveFileInspection::Property& p : r.properties) host::print("  {:<14}  {}\n", p.name, p.value);
        if (!r.machine.problem.empty()) {
            host::print("cannot be imported: {}\n", r.machine.problem);
            return;
        }
        for (const std::string& s : r.imported) host::print("imported: {}\n", s);
        showSkipped(r);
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
    const SaveFileImportResult result = importSaveFile(request);
    for (const std::string& s : plan.inspection.imported) host::print("imported: {}\n", s);
    showSkipped(plan.inspection);
    host::print("{} is imported: disk {}; 'ipl' starts it\n", plan.inspection.machine.name, result.image);
}

}  // namespace sim36::monitor
