// `autoinstall`: fetch a release's installation media from bitsavers and
// install it on disk0, driving the guest console W1 through the reload, the
// generation and the first IPL from disk to a signed-on MAIN menu.
//
// The release definitions are data (src/Install/Releases.cpp); this file is
// the monitor side: the guards (a disk must be attached; data on it, or a
// running machine, needs a yes), the media cache, the machine set-up, and
// the InstallTarget the step engine drives the machine through.  What it
// leaves behind is ordinary configuration (model, disk0, stations), so
// `save config` writes those lines and never the command.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include "Configuration/ConfigCheck.h"
#include "Configuration/ModelTable.h"
#include "Firmware/FirmwareDownload.h"
#include "Firmware/FirmwareLocator.h"
#include "Host/ConsoleDisplay.h"
#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Host/StationBackend.h"
#include "Install/InstallEngine.h"
#include "Install/MediaCache.h"
#include "Install/MediaFetcher.h"
#include "Install/ReleaseDefinition.h"
#include "Monitor/AutoInstall.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Storage/BlankMedia.h"
#include "Storage/Ebcdic.h"

namespace sim36::monitor {

namespace fs = std::filesystem;

namespace {

bool eq(const std::string& a, const char* b) { return equalsIgnoreCase(a, b); }

char displayChar(uint8_t b)
{
    if (b == 0x00 || b == 0x40) return ' ';
    const std::string s = storage::Ebcdic::toAscii(&b, 1);
    const char ch = s.empty() ? ' ' : s[0];
    return ch < ' ' || ch > '~' ? ' ' : ch;
}

// Whether any byte of the image is not zero: a blank image is all zeros.
bool holdsData(const std::string& path)
{
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) throw MonitorError("cannot read " + path);
    std::vector<char> chunk(1 << 20);
    while (in) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto n = static_cast<std::size_t>(in.gcount());
        if (std::any_of(chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n), [](char c) { return c != 0; }))
            return true;
    }
    return false;
}

// W1's text in a failure report: each non-empty row, indented and marked.
std::string quotedScreen(const std::string& text)
{
    std::string screen;
    for (std::size_t at = 0, next; at < text.size(); at = next + 1) {
        next = text.find('\n', at);
        if (next == std::string::npos) next = text.size();
        const std::string row = text.substr(at, next - at);
        if (!row.empty()) screen += "  | " + row + "\n";
    }
    return screen;
}

std::string megabytes(long long bytes)
{
    return fmt::format("{}M", (bytes + 1024 * 1024 - 1) / (1024 * 1024));
}

bool microcodeCsp(const install::ReleaseDefinition& d)
{
    return configuration::CspTypeTable::kindOf(d.cspType) == configuration::CspKind::Microcode;
}

// The size `create` gives a new disk for the release.
long long newDiskBytes(const install::ReleaseDefinition& d)
{
    return d.diskSizes.empty() ? d.minimumDiskBytes : d.diskSizes.front();
}

// Throws unless the release takes a disk of this size (an exact one, where
// the definition lists them).
void checkDiskSize(const install::ReleaseDefinition& d, const std::string& disk, long long bytes)
{
    if (d.diskSizes.empty()) {
        if (bytes >= d.minimumDiskBytes) return;
        throw MonitorError(fmt::format("disk0 ({}) holds {} bytes; {} needs at least {} ({}); create a larger one: "
                                       "create disk0 {} {} --yes",
                                       disk, bytes, d.title, d.minimumDiskBytes, megabytes(d.minimumDiskBytes), disk,
                                       megabytes(d.minimumDiskBytes)),
                           "the disk is too small for this release; create a new one");
    }
    if (std::find(d.diskSizes.begin(), d.diskSizes.end(), bytes) != d.diskSizes.end()) return;
    std::string sizes;
    for (std::size_t i = 0; i < d.diskSizes.size(); ++i)
        sizes += (i == 0 ? "" : i + 1 == d.diskSizes.size() ? " or " : ", ") + megabytes(d.diskSizes[i]);
    const std::string have =
        bytes % storage::BlankMedia::kMegabyte == 0 ? megabytes(bytes) : fmt::format("{} bytes", bytes);
    throw MonitorError(fmt::format("disk0 is {}; {} needs {}; create disk0 <file> {}", have, d.id, sizes,
                                   megabytes(newDiskBytes(d))),
                       fmt::format("the disk is {}; this release needs {}; create a new one", have, sizes));
}

// Turns the user's machine into the one the release installs on.  Returns
// the main storage size, in K, the model does not have; 0 when it was kept.
int chooseReleaseMachine(configuration::EmulatorConfig& c, const install::ReleaseDefinition& d)
{
    if (configuration::CspTypeTable::kindOf(d.cspType) != c.cspKind()) c.selectCspType(d.cspType);
    c.chooseModel(d.model);
    if (microcodeCsp(d)) {
        if (!c.standardCspAttachments()) c.cspAttachments = "default";
        // The installation picks each IPL on the control panel; these are
        // for the IPL that follows it.
        c.iplSourceName = "disk";
        c.iplOption = 0;
    }
    if (d.mainStorageKb != 0) c.mainStorageKb = d.mainStorageKb;
    return c.dropStorageTheModelLacks();
}

const firmware::RosImage& firmwareItem(const std::string& item)
{
    const firmware::RosImage* r = firmware::findFirmwareItem(item);
    if (r == nullptr) throw MonitorError("unknown firmware item '" + item + "'");
    return *r;
}

// "step 7 of 15" of a failure's "step 7 of 15: wait for ...".
std::string stepNumber(const std::string& step) { return step.substr(0, step.find(": ")); }

const host::CancellationToken& cancellation() { return host::OperatorIo::current().cancellation(); }

[[noreturn]] void unknownRelease(const std::string& id)
{
    std::string ids;
    for (const install::ReleaseDefinition* r : install::workingReleases()) ids += (ids.empty() ? "" : ", ") + r->id;
    throw MonitorError("unknown release '" + id + "'; 'autoinstall list' shows them: " + ids,
                       "unknown release '" + id + "'");
}

// A release that isn't proven is unknown without `--force`, which only our
// own test runs use.
const install::ReleaseDefinition& releaseFor(const std::string& id, bool force)
{
    const install::ReleaseDefinition* d = install::findRelease(id);
    if (d == nullptr || (d->status == install::ReleaseStatus::Blocked && !force)) unknownRelease(id);
    return *d;
}

}  // namespace

// The machine as the step engine sees it.  Every call reads the session's
// current machine, because the IPL from disk replaces it.
class AutoInstallTarget : public install::InstallTarget {
public:
    explicit AutoInstallTarget(SimulatorSession& s) : s_(s) { s_.installing(1); }
    ~AutoInstallTarget() override { s_.installing(-1); }
    AutoInstallTarget(const AutoInstallTarget&) = delete;
    AutoInstallTarget& operator=(const AutoInstallTarget&) = delete;

    install::ScreenSnapshot screen() override
    {
        install::ScreenSnapshot snap;
        std::vector<uint8_t> bytes;
        std::vector<host::ConsoleField> fields;
        int row = 1, col = 1;
        onGuest([this, &bytes, &fields, &row, &col] {
            host::WorkstationBackend* b = console();
            if (b == nullptr) return;
            const host::ConsoleDisplay& d = *b->console();
            bytes = d.copyScreenBytes();
            fields = d.inputFields();
            row = d.cursorRow();
            col = d.cursorCol();
        });
        const int rows = host::ConsoleDisplay::kRows, cols = host::ConsoleDisplay::kCols;
        bytes.resize(static_cast<std::size_t>(rows * cols), 0);
        bool hidden = false;
        for (int r = 0; r < rows; ++r) {
            std::string visible, all;
            for (int c = 0; c < cols; ++c) {
                const uint8_t b = bytes[static_cast<std::size_t>(r * cols + c)];
                if (b >= 0x20 && b <= 0x3F) {
                    // A field attribute: blank on the display; the
                    // non-display ones (x'27', x'2F', x'37', x'3F') hide
                    // what follows until the next attribute.
                    hidden = (b & 0x07) == 0x07;
                    visible += ' ';
                    all += ' ';
                    continue;
                }
                const char ch = displayChar(b);
                all += ch;
                visible += hidden ? ' ' : ch;
            }
            snap.visible.push_back(visible);
            snap.all.push_back(all);
        }
        for (const host::ConsoleField& f : fields) snap.inputFields.push_back({f.row, f.col, f.length, f.bypass()});
        snap.cursorRow = row;
        snap.cursorCol = col;
        return snap;
    }

    bool typeInto(int row, int col, const std::string& text) override
    {
        bool typed = false;
        onGuest([this, &typed, row, col, &text] {
            host::WorkstationBackend* b = console();
            if (b != nullptr) typed = b->console()->typeInto(row, col, text) != nullptr || b->console()->typeText(row, col, text);
        });
        return typed;
    }

    void sendKey(const std::string& key) override
    {
        // Sys Req and Attn are not AIDs: the console sends them out of band.
        if (key == "SysReq" || key == "Attn") {
            const host::WorkstationRecordFlags flag =
                key == "SysReq" ? host::WorkstationRecordFlags::SystemRequest : host::WorkstationRecordFlags::Attention;
            onGuest([this, flag] {
                host::WorkstationBackend* b = console();
                if (b != nullptr) b->injectConsoleControl(flag);
            });
            return;
        }
        uint8_t aid = 0;
        if (!host::ConsoleDisplay::tryParseAid(key, aid)) throw MonitorError("autoinstall: unknown key '" + key + "'");
        onGuest([this, aid] {
            host::WorkstationBackend* b = console();
            if (b != nullptr) b->injectConsoleInput(aid);
        });
    }

    bool inputInvited() override
    {
        bool invited = false;
        onGuest([this, &invited] {
            const host::WorkstationBackend* b = console();
            invited = b != nullptr && b->awaitingInput();
            // The microcode CSP's console is a display station: a repaint,
            // such as a key's echo, looks like an invitation to the backend.
            if (const auto* station = s_.machine_->twinaxConsole()) {
                constexpr uint8_t kInputInhibited = 0x02;
                invited = invited && station->pendingKeys() == 0 && (station->indicators() & kInputInhibited) == 0;
            }
        });
        return invited;
    }

    bool messageWaiting() override
    {
        bool on = false;
        onGuest([this, &on] {
            // On the microcode CSP the light is the display station's own.
            if (const auto* station = s_.machine_->twinaxConsole()) {
                constexpr uint8_t kMessageWaiting = 0x80;
                on = (station->indicators() & kMessageWaiting) != 0;
                return;
            }
            const host::WorkstationBackend* b = console();
            on = b != nullptr && b->messageWaiting();
        });
        return on;
    }

    void insertDiskette(const std::string& path) override
    {
        s_.executeTokens({"attach", "diskette0", path, s_.definition_.disketteReadOnly ? "ro" : "rw"});
    }

    void ejectDiskette() override
    {
        if (s_.machine_) s_.executeTokens({"eject", "diskette0"});
    }

    void iplFromDisk() override
    {
        if (microcode()) {
            // The machine stays: it holds what the CSP setup kept outside
            // the disk image.
            ejectDiskette();
            s_.executeTokens({"set", "diskette0", "writable"});
            panelLoad(1, "0000");
            return;
        }
        if (s_.monitor_ && s_.monitor_->executionActive()) s_.executeTokens({"stop"});
        s_.executeTokens({"reset", "--yes"});
        s_.executeTokens({"set", "machine", "ipl-source", "disk"});
        // SSP writes label record 3 of every diskette a licensed-program
        // install reads, so from this IPL on the drive is writable.  The
        // flat images are the cache's own conversions, rewritten from the
        // downloads by every installation.
        s_.executeTokens({"set", "diskette0", "writable"});
        if (!s_.definition_.diskettePath.empty()) s_.executeTokens({"detach", "diskette0"});
        s_.executeTokens({"ipl"});
    }

    void panelLoad(int function, const std::string& data) override
    {
        if (!microcode()) throw MonitorError("autoinstall: the panel Load needs the microcode CSP");
        if (s_.monitor_->executionActive()) s_.executeTokens({"stop"});
        // The function clears the keyed data, and 2 and 3 need the key.
        s_.executeTokens({"set", "panel", "key", "service"});
        s_.executeTokens({"set", "panel", "function", std::to_string(function)});
        s_.executeTokens({"set", "panel", "data", data});
        s_.executeTokens({"press", "panel", "load"});
    }

    // Cancelled: stop and release the machine and empty the drive.
    void release()
    {
        if (s_.monitor_ && s_.monitor_->executionActive()) s_.executeTokens({"stop"});
        if (s_.machine_) s_.executeTokens({"reset", "--yes"});
        if (!s_.definition_.diskettePath.empty()) s_.executeTokens({"detach", "diskette0"});
    }

    void powerOff() override
    {
        // Power off: the machine stops, the drive is emptied and the
        // constructed machine is released, so the next `ipl` is a cold one.
        if (s_.monitor_ && s_.monitor_->executionActive()) s_.executeTokens({"stop"});
        if (s_.machine_) s_.executeTokens({"eject", "diskette0"});
        s_.executeTokens({"reset", "--yes"});
    }

    install::MachineCondition condition() override
    {
        install::MachineCondition c;
        if (!s_.machine_) return c;
        c.constructed = true;
        c.running = s_.monitor_ && s_.monitor_->executionActive();
        std::vector<std::string> checks;
        onGuest([this, &checks, &c] {
            checks = s_.machine_->state.copyCheckHistory();
            c.stopReason = s_.machine_->msp().stopReason();
            if (auto* mc = microcode()) {
                c.src = fmt::format("{:04X}", mc->core().registers().src());
                // The panel card can ask for the power-off by itself.
                c.cspStop = mc->powerOffRequested() ? processors::microcode::CspStop::PowerOff : mc->state().stop;
            }
        });
        c.checks = static_cast<int>(checks.size());
        if (!checks.empty()) {
            // "cycle=.. class=.. kind=..\ndetail=...\n": the kind and detail.
            const std::string& last = checks.back();
            const std::size_t kind = last.find("kind=");
            const std::size_t detail = last.find("detail=");
            if (kind != std::string::npos) c.lastCheck = last.substr(kind + 5, last.find('\n', kind) - kind - 5);
            if (detail != std::string::npos) {
                // The detail runs on over indented lines that carry the cause.
                std::string text = last.substr(detail + 7);
                while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
                std::string joined;
                for (char ch : text) {
                    if (ch == '\n') ch = ' ';
                    if (ch == ' ' && !joined.empty() && joined.back() == ' ') continue;
                    joined += ch;
                }
                if (joined.size() > 400) joined = joined.substr(0, 400) + "...";
                c.lastCheck += ": " + joined;
            }
        }
        return c;
    }

    double now() override
    {
        using namespace std::chrono;
        return duration<double>(steady_clock::now().time_since_epoch()).count();
    }

    void pause(int milliseconds) override { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }

    void progress(const std::string& line) override
    {
        host::print("autoinstall: {}\n", line);
        host::OperatorIo::current().flush();
    }

    void step(int number, int count, const std::string& text) override
    {
        if (!text.empty()) stepText_ = text;
        advance(number, count);
    }

    // The preparation, before the first numbered step.
    void prepare(const std::string& text)
    {
        cancellation().check();
        stepText_ = text;
        advance(0, 0);
    }

private:
    void advance(int number, int count)
    {
        host::TaskProgress p;
        p.step = number;
        p.steps = count;
        p.text = stepText_;
        host::OperatorIo::current().taskAdvanced(p);
    }

    template <class F>
    void onGuest(F work)
    {
        if (!s_.machine_ || !s_.monitor_) return;
        s_.monitor_->runOnGuestThread(work);
    }

    // nullptr on a native CSP and without a machine.
    processors::microcode::MicrocodeControlProcessor* microcode()
    {
        if (!s_.machine_) return nullptr;
        return dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(&s_.machine_->controlProcessor());
    }

    host::WorkstationBackend* console()
    {
        for (auto& st : s_.machine_->stations())
            if (st->backend().isConsoleAttachment()) return &st->backend();
        return nullptr;
    }

    SimulatorSession& s_;
    std::string stepText_;
};

namespace {

install::MediaCache autoInstallMedia(AutoInstallTarget& target, const install::ReleaseDefinition& d,
                                     const std::string& cache, bool offline)
{
    target.progress(fmt::format("{}; media cache {}", d.title, cache));
    const auto say = [&target](const std::string& line) { target.progress(line); };
    return install::MediaCache(cache, offline ? nullptr : install::networkFetcher(say, cancellation()), say,
                               &cancellation());
}

// Media work with autoinstall's name on what goes wrong.
template <class F>
void mediaStep(const install::ReleaseDefinition& d, const bool& machineReset, F work)
{
    try {
        work();
    } catch (const host::Cancelled&) {
        throw host::Cancelled(fmt::format("autoinstall {}: cancelled before the installation started{}", d.id,
                                          machineReset ? "; the machine is reset" : ""));
    } catch (const host::TaskError& e) {
        throw MonitorError(std::string("autoinstall: ") + e.what(), e.failure());
    } catch (const std::exception& e) {
        throw MonitorError(std::string("autoinstall: ") + e.what(), std::string(e.what()));
    }
}

}  // namespace

std::string SimulatorSession::autoinstallCacheFolder() const
{
    if (!definition_.autoinstallCache.empty()) return definition_.autoinstallCache;
    try {
        return host::HostFile::userCacheDirectory().u8string();
    } catch (const std::exception& e) {
        throw MonitorError(std::string(e.what()) + "; choose a folder with 'set autoinstall cache <dir>'");
    }
}

void SimulatorSession::setAutoinstall(const Args& a)
{
    if (a.size() != 4 || !eq(a[2], "cache")) throw MonitorError("set autoinstall cache <dir>|default");
    if (eq(a[3], "default")) definition_.autoinstallCache.clear();
    else definition_.autoinstallCache = fs::absolute(fs::u8path(resolvePath(a[3]))).lexically_normal().u8string();
    host::print("autoinstall cache {}\n", autoinstallCacheFolder());
}

void SimulatorSession::autoinstall(const Args& a)
{
    const char* usage = "usage: autoinstall list | autoinstall media <release> | autoinstall programs <release> | "
                        "autoinstall check <release> [--verbose] | "
                        "autoinstall <release> [--yes] [--offline] [--download-only] [--verbose] [--check]";
    Args words;
    bool yes = false, force = false, offline = false, verbose = false, downloadOnly = false, check = false;
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (eq(a[i], "--yes")) yes = true;
        else if (eq(a[i], "--force")) force = true;
        else if (eq(a[i], "--offline")) offline = true;
        else if (eq(a[i], "--verbose")) verbose = true;
        else if (eq(a[i], "--check")) check = true;
        else if (eq(a[i], "--download-only")) downloadOnly = true;
        else if (a[i].rfind("--", 0) == 0) throw MonitorError("unknown option '" + a[i] + "'; " + usage);
        else words.push_back(a[i]);
    }
    if (words.size() == 2 && eq(words[0], "media")) {
        // What the cache must hold, for an operator who fills it by hand.
        const install::ReleaseDefinition& d = releaseFor(words[1], force);
        for (const install::MediaFile& f : install::requiredFiles(d))
            host::print("{} {} {} {}\n", f.name, f.sha256, f.bytes, f.url);
        host::print("cache folder: {}\n", (fs::u8path(autoinstallCacheFolder()) / "downloads").u8string());
        host::print("disk size: {}\n", megabytes(newDiskBytes(d)));
        return;
    }
    if (words.size() == 2 && eq(words[0], "programs")) {
        // The licensed programs the release installs after SSP, and the
        // ones it cannot, with the reason.
        const install::ReleaseDefinition& d = releaseFor(words[1], force);
        if (d.programs.empty()) host::print("{} installs the base SSP only\n", d.id);
        for (const install::LicensedProgram& p : d.programs)
            if (p.skipped.empty())
                host::print("installs  {}{}\n", p.name, p.substitution.empty() ? "" : ": " + p.substitution);
        for (const install::LicensedProgram& p : d.programs)
            if (!p.skipped.empty()) host::print("skips     {}: {}\n", p.name, p.skipped);
        return;
    }
    if (words.size() == 2 && eq(words[0], "check")) {
        checkInstalled(releaseFor(words[1], force), verbose, offline);
        return;
    }
    if (words.size() != 1) throw MonitorError(usage);

    if (eq(words[0], "list")) {
        std::size_t idWidth = 2, titleWidth = 5;
        for (const install::ReleaseDefinition* d : install::workingReleases()) {
            idWidth = std::max(idWidth, d->id.size());
            titleWidth = std::max(titleWidth, d->title.size());
        }
        host::print("{:<{}} | {:<{}} | {}\n", "id", idWidth, "title", titleWidth, "programs");
        for (const install::ReleaseDefinition* d : install::workingReleases()) {
            std::size_t skipped = 0;
            for (const install::LicensedProgram& p : d->programs) skipped += p.skipped.empty() ? 0 : 1;
            host::print("{:<{}} | {:<{}} | {} installed, {} skipped\n", d->id, idWidth, d->title, titleWidth,
                       d->programs.size() - skipped, skipped);
        }
        host::print("programs: installed after SSP; 'autoinstall programs <release>' lists them and the skips\n");
        host::print("media cache: {}\n", autoinstallCacheFolder());
        return;
    }

    const install::ReleaseDefinition& d = releaseFor(words[0], force);
    AutoInstallTarget target(*this);
    if (downloadOnly) {
        install::MediaCache media = autoInstallMedia(target, d, autoinstallCacheFolder(), offline);
        mediaStep(d, false, [&] {
            media.prepare(d);
            for (const std::string& item : d.firmware) {
                const firmware::RosImage& r = firmwareItem(item);
                if (usableFirmware(item).empty()) media.file(r.download, firmware::firmwareLabel(r));
            }
        });
        target.progress(fmt::format("{}: the media are in the cache", d.title));
        return;
    }
    checkInstallable(d, "", force);

    // ---- confirmation, as `create` asks it
    AutoInstallRequest request;
    request.release = d.id;
    request.offline = offline;
    request.force = force;
    request.verbose = verbose;
    request.checkPrograms = check;
    const std::string disk = definition_.volumePath;
    request.eraseDisk = holdsData(disk);
    request.resetMachine = machineConstructed();
    std::vector<std::string> consequences;
    if (request.eraseDisk) consequences.push_back("disk0 (" + disk + ") holds data, which will be erased");
    if (request.resetMachine)
        consequences.push_back(std::string("the machine is ") +
                               (monitor_ && monitor_->executionActive() ? "running" : "constructed") +
                               " and will be reset");
    const std::string cspChange = autoInstallCspChange(d);
    if (!consequences.empty() && !cspChange.empty()) consequences.push_back(cspChange);
    if (!consequences.empty() && !yes) {
        std::string what;
        for (std::size_t i = 0; i < consequences.size(); ++i) what += (i ? "; " : "") + consequences[i];
        if (!confirm(what + ". Continue?",
                     what + ": not done; use 'autoinstall " + d.id +
                         " --yes' to confirm from a command file or piped input")) {
            host::print("autoinstall cancelled\n");
            return;
        }
    }
    installRelease(d, request);
}

std::unique_ptr<install::InstallTarget> SimulatorSession::autoInstallTarget()
{
    return std::make_unique<AutoInstallTarget>(*this);
}

// The full path of the disk to install on; empty when there is none.
std::string SimulatorSession::autoInstallDisk(const std::string& named) const
{
    if (named.empty()) return definition_.volumePath;
    return fs::absolute(fs::u8path(resolvePath(named))).lexically_normal().u8string();
}

// Throws MonitorError when the release cannot be installed on this machine
// and disk.  A named disk may be missing: the installation creates it.
void SimulatorSession::checkInstallable(const install::ReleaseDefinition& d, const std::string& namedDisk,
                                        bool force) const
{
    if (d.status == install::ReleaseStatus::Blocked && !force) unknownRelease(d.id);
    if (microcodeCsp(d) && d.setup.empty())
        throw MonitorError(fmt::format("{} has no CSP setup steps yet and cannot be installed", d.id));
    if (!configuration::ModelTable::isKnown(d.model) ||
        !configuration::CspTypeTable::supportsModel(d.cspType, d.model))
        throw MonitorError(fmt::format("{} needs machine model {}, which is not supported", d.title, d.model));

    // ---- the fixed disk
    const std::string disk = autoInstallDisk(namedDisk);
    if (disk.empty())
        throw MonitorError(fmt::format("autoinstall: no fixed disk is attached; create one: create disk0 {}.img {}",
                                       d.id == "r5.1" ? std::string("ssp51") : "ssp-" + d.id,
                                       megabytes(newDiskBytes(d))),
                           "no fixed disk is attached");
    if (namedDisk.empty() && (definition_.volumeOverlay || definition_.volumeReadOnly))
        throw MonitorError(fmt::format("disk0 ({}) is attached {} and would not keep the install; attach disk0 {} rw",
                                       disk, definition_.volumeOverlay ? "as an overlay" : "read-only", disk));
    std::error_code ec;
    if (namedDisk.empty() || fs::exists(fs::u8path(disk), ec)) {
        const long long diskBytes = static_cast<long long>(fs::file_size(fs::u8path(disk), ec));
        if (ec) throw MonitorError("cannot read disk0 (" + disk + "): " + ec.message());
        checkDiskSize(d, disk, diskBytes);
    }

    // ---- the machine, as the installation will set it
    configuration::EmulatorConfig machine = definition_;
    chooseReleaseMachine(machine, d);
    machine.applyDefaultStationsIfNoneDeclared();
    for (const configuration::ConfigProblem& p : configuration::checkDefinition(machine))
        if (!p.onlyStopsIpl) throw MonitorError(p.message);
    // On a TWX1 cable the console is a real terminal, which SIM/36 cannot type at.
    if (microcodeCsp(d) && machine.twx1Bus(0))
        throw MonitorError(fmt::format("{} needs the console on bus 0; use 'set terminal twx1 0 off'", d.id));
    for (const std::string& item : d.firmware) checkConfiguredFirmware(item);
    for (const install::StationRequirement& need : d.stations) {
        bool found = false;
        for (const configuration::StationConfig& s : machine.stations)
            if (s.id() == need.id && eq(s.role, need.role.c_str())) found = true;
        if (!found)
            throw MonitorError(fmt::format("{} needs a {} station at {} ({}); add it: set station {} role {}", d.title,
                                           need.role, need.id, need.why, need.id, need.role),
                               fmt::format("{} needs a {} station at {}", d.title, need.role, need.id));
    }
}

// "csp type microcode -> advanced36" when the release needs the other kind of
// CSP than the one configured; empty when it does not.
std::string SimulatorSession::autoInstallCspChange(const install::ReleaseDefinition& d) const
{
    if (configuration::CspTypeTable::kindOf(d.cspType) == definition_.cspKind()) return {};
    return fmt::format("csp type {} -> {}", definition_.cspType, d.cspType);
}

// A configured firmware path is the only one looked at, so a bad one is an error.
void SimulatorSession::checkConfiguredFirmware(const std::string& item) const
{
    const firmware::RosImage& r = firmwareItem(item);
    const std::string configured = firmwarePath(r.item);
    if (configured.empty()) return;
    const firmware::RosLookup found = firmware::FirmwareLocator("").locate(r, configured);
    if (!found.found()) throw MonitorError(found.problem);
}

// The full path of a file for the item that is there and usable: the
// configured one, the one in the current folder, or the bitsavers copy in the
// user's firmware folder.  Empty when there is none.
std::string SimulatorSession::usableFirmware(const std::string& item) const
{
    const firmware::RosImage& r = firmwareItem(item);
    const auto full = [](const std::string& path) {
        return fs::absolute(fs::u8path(path)).lexically_normal().u8string();
    };
    const std::string configured = firmwarePath(r.item);
    const firmware::RosLookup found = firmware::FirmwareLocator(".").locate(r, configured);
    if (found.found()) return full(found.path);
    if (!configured.empty()) return {};
    try {
        const firmware::RosLookup saved = firmware::FirmwareLocator(firmware::userFirmwareFolder()).locate(r, "");
        if (saved.hashMatches()) return full(saved.path);
    } catch (const std::runtime_error&) {
        // The host names no home folder, so nothing is saved there.
    }
    return {};
}

// Item -> full path for everything the release needs, fetched through `media`
// into the user's firmware folder when there is no usable file.
std::map<std::string, std::string> SimulatorSession::releaseFirmware(const install::ReleaseDefinition& d,
                                                                     install::MediaCache& media) const
{
    std::map<std::string, std::string> paths;
    for (const std::string& item : d.firmware) {
        checkConfiguredFirmware(item);
        std::string path = usableFirmware(item);
        if (path.empty())
            path = firmware::downloadFirmware(firmwareItem(item), firmware::userFirmwareFolder(), media,
                                              [](const std::string& line) { host::print("autoinstall: {}\n", line); });
        paths[item] = path;
    }
    return paths;
}

// Sets the machine the release needs: the CSP, the model, their defaults and
// the firmware paths.
void SimulatorSession::setReleaseMachine(const install::ReleaseDefinition& d,
                                         const std::map<std::string, std::string>& firmwarePaths)
{
    requireConfigurable();
    const std::string cspChange = autoInstallCspChange(d);
    if (!cspChange.empty()) host::print("autoinstall: {}\n", cspChange);
    if (d.mainStorageKb != 0) host::print("autoinstall: main storage {}K\n", d.mainStorageKb);
    if (const int dropped = chooseReleaseMachine(definition_, d))
        host::print("main storage {}K is not a {} size; using its largest, {}K\n", dropped, definition_.model,
                    definition_.maxMainStorageKb());
    for (const auto& [item, path] : firmwarePaths) executeTokens({"set", "firmware", item, path});
    publishView();
}

AutoInstallPlan SimulatorSession::planAutoInstall(const std::string& release, const std::string& disk) const
{
    const install::ReleaseDefinition& d = releaseFor(release, false);
    AutoInstallPlan plan;
    const std::string cache = autoinstallCacheFolder();
    for (const install::MediaFile& f : d.files) plan.files.push_back({f.name, install::MediaCache::holds(cache, f)});
    for (const std::string& item : d.firmware) {
        const install::MediaFile& f = firmwareItem(item).download;
        plan.files.push_back({f.name, install::MediaCache::holds(cache, f) || !usableFirmware(item).empty()});
    }
    plan.diskBytes = newDiskBytes(d);
    plan.cspChange = autoInstallCspChange(d);
    plan.machineReset = machineConstructed();
    plan.machineRunning = monitor_ && monitor_->executionActive();
    plan.disk = autoInstallDisk(disk);
    std::error_code ec;
    plan.diskExists = !plan.disk.empty() && fs::exists(fs::u8path(plan.disk), ec);
    try {
        checkInstallable(d, disk, false);
        if (plan.diskExists) {
            plan.diskErased = holdsData(plan.disk);
            // This session's own machine holds its disk too, until the reset.
            std::string why;
            if (!machineConstructed() && storage::BlankMedia::inUse(plan.disk, why))
                plan.problem = "the disk is in use by another emulator (" + why + ")";
        }
    } catch (const MonitorError& e) {
        plan.problem = e.failure().reason;
    }
    return plan;
}

AutoInstallResult SimulatorSession::autoInstall(const AutoInstallRequest& request)
{
    const install::ReleaseDefinition& d = releaseFor(request.release, request.force);
    checkInstallable(d, request.disk, request.force);
    const std::string disk = autoInstallDisk(request.disk);
    std::error_code ec;
    if (!request.eraseDisk && fs::exists(fs::u8path(disk), ec) && holdsData(disk))
        throw MonitorError("disk0 (" + disk + ") holds data; it was not erased");
    if (!request.resetMachine && machineConstructed())
        throw MonitorError("a machine is constructed; it was not reset");
    return installRelease(d, request);
}

// The installation, once everything it needs was agreed to.
AutoInstallResult SimulatorSession::installRelease(const install::ReleaseDefinition& d,
                                                   const AutoInstallRequest& request)
{
    host::OperatorIo& io = host::OperatorIo::current();
    host::InstallReport report;
    report.release = d.id;
    report.disk = autoInstallDisk(request.disk);
    io.installBegan(d.id);
    try {
        AutoInstallResult result = runInstallation(d, request);
        report.installed = result.installed;
        report.skipped = result.skipped;
        report.damage = d.damage;
        io.installEnded(report);
        return result;
    } catch (const host::Cancelled&) {
        report.end = host::TaskEnd::Cancelled;
        io.installEnded(report);
        throw;
    } catch (const host::TaskError& e) {
        report.end = host::TaskEnd::Failed;
        report.failure = e.failure();
        io.installEnded(report);
        throw;
    } catch (const std::exception& e) {
        report.end = host::TaskEnd::Failed;
        report.failure.reason = e.what();
        io.installEnded(report);
        throw;
    }
}

AutoInstallResult SimulatorSession::runInstallation(const install::ReleaseDefinition& d,
                                                    const AutoInstallRequest& request)
{
    // ---- media: download (one file at a time) and verify, then convert
    AutoInstallTarget target(*this);
    install::MediaCache media = autoInstallMedia(target, d, autoinstallCacheFolder(), request.offline);
    std::map<std::string, std::string> files;
    bool machineReset = false;
    std::map<std::string, std::string> firmwarePaths;
    mediaStep(d, machineReset, [&] {
        files = media.download(d);
        firmwarePaths = releaseFirmware(d, media);
    });
    AutoInstallResult result;
    host::runTask(host::TaskKind::Install, d.title, [&] {
        std::map<std::string, std::string> volumes;
        mediaStep(d, machineReset, [&] {
            target.prepare("converting the diskettes");
            // The machine of an installation that failed still has a converted
            // diskette open, and Windows does not replace an open file.
            if (machineConstructed()) {
                if (monitor_ && monitor_->executionActive()) executeTokens({"stop"});
                executeTokens({"reset", "--yes"});
                machineReset = true;
            }
            volumes = media.convert(d, files);
        });
        result = installFromMedia(d, request, target, volumes, firmwarePaths);
    });
    return result;
}

AutoInstallResult SimulatorSession::installFromMedia(const install::ReleaseDefinition& d,
                                                     const AutoInstallRequest& request, AutoInstallTarget& target,
                                                     const std::map<std::string, std::string>& volumes,
                                                     const std::map<std::string, std::string>& firmwarePaths)
{
    // ---- the machine and its disk
    AutoInstallResult result;
    result.disk = autoInstallDisk(request.disk);
    const std::string& disk = result.disk;
    bool erased = false;
    try {
        target.prepare("preparing the disk");
        // The machine first: what it refuses leaves the disk as it was.
        setReleaseMachine(d, firmwarePaths);
        std::error_code ec;
        if (!request.disk.empty()) {
            if (fs::exists(fs::u8path(disk), ec)) {
                executeTokens({"attach", "disk0", disk, "rw"});
            } else {
                // With the slot empty `create` has nothing to ask.
                if (!definition_.volumePath.empty()) executeTokens({"detach", "disk0"});
                executeTokens({"create", "disk0", disk, megabytes(newDiskBytes(d))});
            }
        }
        if (request.eraseDisk && holdsData(disk)) {
            // As `create` does it: never under another emulator, and replaced
            // in one step by a blank image of the same size.
            const long long diskBytes = static_cast<long long>(fs::file_size(fs::u8path(disk), ec));
            if (ec) throw MonitorError("cannot read disk0 (" + disk + "): " + ec.message());
            std::string why;
            if (storage::BlankMedia::inUse(disk, why))
                throw MonitorError("disk0 (" + disk + ") is in use by another emulator (" + why +
                                   "); it was not erased");
            try {
                storage::BlankMedia::writeDisk(disk, diskBytes, true);
                erased = true;
            } catch (const std::exception& e) {
                throw MonitorError("cannot erase disk0 (" + disk + "): " + e.what());
            }
            target.progress(fmt::format("erased disk0 ({}, {} bytes)", disk, diskBytes));
        }
        target.prepare("starting the installation");
    } catch (const host::Cancelled&) {
        throw host::Cancelled(fmt::format("autoinstall {}: cancelled before the installation started{}", d.id,
                                          erased ? "; the disk is erased" : ""));
    }
    const std::string& first = d.setup.empty() ? d.iplVolume : d.setup.volume;
    executeTokens({"set", "machine", "ipl-type", "attend"});
    if (d.setup.empty()) executeTokens({"set", "machine", "ipl-source", "diskette"});
    // The setup's own test writes to its first diskette.
    executeTokens({"attach", "diskette0", volumes.at(d.volume(first)->key), d.setup.empty() ? "ro" : "rw"});
    target.progress(fmt::format("IPL from volume {} (model {})", first, d.model));
    if (d.setup.empty()) {
        executeTokens({"ipl"});
    } else {
        executeTokens({"ipl", "pause"});
        target.panelLoad(3, d.setup.option);
    }

    const auto started = std::chrono::steady_clock::now();
    install::InstallEngine engine(d, target, volumes);
    engine.setVerbose(request.verbose);
    engine.setCheckPrograms(request.checkPrograms);
    engine.setCancellation(&cancellation());
    const install::InstallFailure failure = engine.run();
    result.minutes =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count() / 60.0;
    if (failure.cancelled) {
        target.release();
        throw host::Cancelled(fmt::format("autoinstall {}: cancelled at {}; the disk is incomplete", d.id,
                                          stepNumber(failure.step)));
    }
    if (failure.failed) {
        const std::string screen = quotedScreen(failure.screen);
        throw MonitorError(fmt::format("autoinstall {} stopped after {:.1f} minutes at {}\n  {}\n  W1:\n{}  hint: {}",
                                       d.id, result.minutes, failure.step, failure.reason, screen, failure.hint),
                           host::TaskFailure{failure.reason, failure.step, failure.hint});
    }
    result.installed = engine.installedPrograms();
    for (const install::VolumeSource& v : d.volumes)
        if (!v.allowBadReason.empty())
            result.workarounds.push_back("volume " + v.key + " used with damaged sectors: " + v.allowBadReason);
    for (const std::string& w : engine.workarounds()) result.workarounds.push_back(w);
    for (const install::LicensedProgram& p : d.programs)
        if (!p.skipped.empty()) result.skipped.push_back(p.name + " (" + p.skipped + ")");

    target.progress(fmt::format("{} installed on {} in {:.1f} minutes: {}", d.title, disk, result.minutes,
                                d.successDescription));
    if (d.shutdown.empty()) {
        target.progress("the machine is running and W1 is signed on; 'save config <file>' keeps this setup");
        return result;
    }
    for (const std::string& w : result.workarounds) target.progress("workaround: " + w);
    for (const std::string& name : result.installed) target.progress("installed: " + name);
    for (const install::LicensedProgram& p : d.programs)
        if (p.skipped.empty() && !p.substitution.empty())
            target.progress("substitution: " + p.name + ": " + p.substitution);
    for (const std::string& name : result.skipped) target.progress("skipped: " + name);
    target.progress(fmt::format("done: {} licensed programs installed and the system powered off; 'ipl' starts it",
                                result.installed.size()));
    if (microcodeCsp(d)) target.progress("'save config <file>' keeps this setup");
    return result;
}

// `autoinstall check <release>`: the licensed-program checks of
// `autoinstall --check`, on a system the release already installed (the
// disk attached in any mode; an overlay keeps the check's library off the
// image).  The machine IPLs from the disk attended, the console answers the
// IPL sign-on as the installation's last one did, and the engine runs the
// success check, the program checks and the shutdown: the same steps, the
// same expected messages, the same failure report.
void SimulatorSession::checkInstalled(const install::ReleaseDefinition& release, bool verbose, bool offline)
{
    const install::ReleaseDefinition* d = &release;
    if (definition_.volumePath.empty())
        throw MonitorError("autoinstall check: no fixed disk is attached; use 'attach disk0 <image>'");
    AutoInstallTarget target(*this);
    std::map<std::string, std::string> firmwarePaths;
    if (microcodeCsp(*d)) {
        std::error_code ec;
        const auto diskBytes = static_cast<long long>(fs::file_size(fs::u8path(definition_.volumePath), ec));
        if (ec) throw MonitorError("cannot read disk0 (" + definition_.volumePath + "): " + ec.message());
        checkDiskSize(*d, definition_.volumePath, diskBytes);
        install::MediaCache media = autoInstallMedia(target, *d, autoinstallCacheFolder(), offline);
        mediaStep(*d, false, [&] { firmwarePaths = releaseFirmware(*d, media); });
    }
    if (machineConstructed()) {
        if (monitor_ && monitor_->executionActive()) executeTokens({"stop"});
        executeTokens({"reset", "--yes"});
    }
    // A native system keeps the model the operator or the disk chose.
    if (microcodeCsp(*d) || !autoInstallCspChange(*d).empty()) setReleaseMachine(*d, firmwarePaths);
    executeTokens({"set", "machine", "ipl-source", "disk"});
    executeTokens({"set", "machine", "ipl-type", "attend"});
    target.progress(fmt::format("checking the licensed programs of {} on {}", d->title, definition_.volumePath));
    host::runTask(host::TaskKind::Install, d->title, [&] {
        executeTokens({"ipl"});
        const auto started = std::chrono::steady_clock::now();
        install::InstallEngine engine(*d, target, {});
        engine.setVerbose(verbose);
        engine.setCancellation(&cancellation());
        const install::InstallFailure failure = engine.runChecks();
        const auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
        if (failure.cancelled) {
            target.release();
            throw host::Cancelled(fmt::format("autoinstall check {}: cancelled at {}", d->id, stepNumber(failure.step)));
        }
        if (failure.failed) {
            const std::string screen = quotedScreen(failure.screen);
            throw MonitorError(fmt::format("autoinstall check {} failed after {} s at {}\n  {}\n  W1:\n{}  hint: {}", d->id,
                                           seconds, failure.step, failure.reason, screen, failure.hint),
                               host::TaskFailure{failure.reason, failure.step, failure.hint});
        }
        target.progress(fmt::format("check passed: {} in {} s; the system is powered off",
                                    d->successDescription, seconds));
    });
}

}  // namespace sim36::monitor
