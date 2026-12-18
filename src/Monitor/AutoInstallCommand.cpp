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

#include "Configuration/ModelTable.h"
#include "Host/ConsoleDisplay.h"
#include "Host/HostFile.h"
#include "Host/HttpDownload.h"
#include "Host/StationBackend.h"
#include "Install/InstallEngine.h"
#include "Install/MediaCache.h"
#include "Install/ReleaseDefinition.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/BlankMedia.h"
#include "Storage/Ebcdic.h"

#ifndef SIM36_VERSION
#define SIM36_VERSION "dev"
#endif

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

}  // namespace

// The machine as the step engine sees it.  Every call reads the session's
// current machine, because the IPL from disk replaces it.
class AutoInstallTarget : public install::InstallTarget {
public:
    explicit AutoInstallTarget(SimulatorSession& s) : s_(s) {}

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
        });
        return invited;
    }

    void insertDiskette(const std::string& path) override { s_.executeTokens({"diskette", "insert", path}); }

    void ejectDiskette() override
    {
        if (s_.machine_) s_.executeTokens({"diskette", "eject"});
    }

    void iplFromDisk() override
    {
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

    void powerOff() override
    {
        // Power off: the machine stops, the drive is emptied and the
        // constructed machine is released, so the next `ipl` is a cold one.
        if (s_.monitor_ && s_.monitor_->executionActive()) s_.executeTokens({"stop"});
        if (s_.machine_) s_.executeTokens({"diskette", "eject"});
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
        fmt::print("autoinstall: {}\n", line);
        std::fflush(stdout);
    }

private:
    template <class F>
    void onGuest(F work)
    {
        if (!s_.machine_ || !s_.monitor_) return;
        s_.monitor_->runOnGuestThread(work);
    }

    host::WorkstationBackend* console()
    {
        for (auto& st : s_.machine_->stations())
            if (st->backend().isConsoleAttachment()) return &st->backend();
        return nullptr;
    }

    SimulatorSession& s_;
};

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
    fmt::print("autoinstall cache {}\n", autoinstallCacheFolder());
}

void SimulatorSession::autoinstall(const Args& a)
{
    const char* usage = "autoinstall list | autoinstall media <release> | autoinstall programs <release> | "
                        "autoinstall check <release> [--verbose] | "
                        "autoinstall <release> [--yes] [--force] [--offline] [--download-only] [--verbose] [--check]";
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
        const install::ReleaseDefinition* d = install::findRelease(words[1]);
        if (d == nullptr) throw MonitorError("unknown release '" + words[1] + "'; 'autoinstall list' shows them");
        for (const install::MediaFile& f : d->files)
            fmt::print("{} {} {} {}\n", f.name, f.sha256, f.bytes, f.url);
        fmt::print("cache folder: {}\n", (fs::u8path(autoinstallCacheFolder()) / "downloads").u8string());
        return;
    }
    if (words.size() == 2 && eq(words[0], "programs")) {
        // The licensed programs the release installs after SSP, and the
        // ones it cannot, with the reason.
        const install::ReleaseDefinition* d = install::findRelease(words[1]);
        if (d == nullptr) throw MonitorError("unknown release '" + words[1] + "'; 'autoinstall list' shows them");
        if (d->programs.empty()) fmt::print("{} installs the base SSP only\n", d->id);
        for (const install::LicensedProgram& p : d->programs)
            if (p.skipped.empty())
                fmt::print("installs  {}{}\n", p.name, p.substitution.empty() ? "" : ": " + p.substitution);
        for (const install::LicensedProgram& p : d->programs)
            if (!p.skipped.empty()) fmt::print("skips     {}: {}\n", p.name, p.skipped);
        return;
    }
    if (words.size() == 2 && eq(words[0], "check")) {
        checkInstalled(words[1], verbose);
        return;
    }
    if (words.size() != 1) throw MonitorError(usage);

    if (eq(words[0], "list")) {
        std::size_t idWidth = 2, titleWidth = 5;
        for (const install::ReleaseDefinition& d : install::releases()) {
            idWidth = std::max(idWidth, d.id.size());
            titleWidth = std::max(titleWidth, d.title.size());
        }
        fmt::print("{:<{}} | {:<{}} | {:<7} | {}\n", "id", idWidth, "title", titleWidth, "status", "programs");
        for (const install::ReleaseDefinition& d : install::releases()) {
            std::size_t skipped = 0;
            for (const install::LicensedProgram& p : d.programs) skipped += p.skipped.empty() ? 0 : 1;
            fmt::print("{:<{}} | {:<{}} | {:<7} | {} installed, {} skipped\n", d.id, idWidth, d.title, titleWidth,
                       d.status == install::ReleaseStatus::Works ? std::string("works") : "blocked: " + d.blockedBy,
                       d.programs.size() - skipped, skipped);
        }
        fmt::print("programs: the licensed programs installed after SSP; 'autoinstall programs <release>' names "
                   "them, and why each skipped one is skipped\n");
        fmt::print("media cache: {}\n", autoinstallCacheFolder());
        return;
    }

    const install::ReleaseDefinition* d = install::findRelease(words[0]);
    if (d == nullptr) {
        std::string ids;
        for (const install::ReleaseDefinition& r : install::releases()) ids += (ids.empty() ? "" : ", ") + r.id;
        throw MonitorError("unknown release '" + words[0] + "'; 'autoinstall list' shows them: " + ids);
    }
    // ---- media: download (one file at a time), verify, convert
    AutoInstallTarget target(*this);
    auto prepareMedia = [&]() {
    const std::string cache = autoinstallCacheFolder();
    target.progress(fmt::format("{}; media cache {}", d->title, cache));
    install::MediaCache::Fetcher fetcher;
    if (!offline) {
        fetcher = [&target](const std::string& url, const std::string& part) {
            host::DownloadRequest request;
            request.url = url;
            request.path = part;
            request.userAgent = std::string("SIM36/") + SIM36_VERSION;
            auto last = std::chrono::steady_clock::now();
            request.progress = [&target, &last](long long have, long long total) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last < std::chrono::seconds(5)) return;
                last = now;
                target.progress(total > 0 ? fmt::format("  {} of {} bytes ({}%)", have, total, have * 100 / total)
                                          : fmt::format("  {} bytes", have));
            };
            try {
                host::HttpDownload::fetch(request);
            } catch (const host::DownloadError& e) {
                throw install::MediaError(e.what());
            }
        };
    }
    install::MediaCache media(cache, fetcher, [&target](const std::string& line) { target.progress(line); });
    std::map<std::string, std::string> volumes;
    try {
        volumes = media.prepare(*d);
    } catch (const std::exception& e) {
        throw MonitorError(std::string("autoinstall: ") + e.what());
    }
    return volumes;
    };
    if (downloadOnly) {
        prepareMedia();
        target.progress(fmt::format("{}: the media are in the cache", d->title));
        return;
    }

    if (d->status == install::ReleaseStatus::Blocked && !force)
        throw MonitorError(fmt::format("{} does not install on this SIM/36 yet: {}. 'autoinstall {} --force' tries it "
                                       "anyway and stops where it fails.",
                                       d->title, d->blockedBy, d->id));
    if (!configuration::ModelTable::isKnown(d->model) ||
        !configuration::CspTypeTable::supportsModel(definition_.cspType, d->model))
        throw MonitorError(fmt::format("{} needs machine model {}, which this SIM/36 cannot run yet", d->title, d->model));

    // ---- the fixed disk
    const std::string disk = definition_.volumePath;
    if (disk.empty())
        throw MonitorError(fmt::format("autoinstall installs on disk0, and no fixed disk is attached. Create one "
                                       "first, for example: create disk0 {}.img {}",
                                       d->id == "r5.1" ? std::string("ssp51") : "ssp-" + d->id,
                                       megabytes(d->minimumDiskBytes)));
    if (definition_.volumeOverlay || definition_.volumeReadOnly)
        throw MonitorError(fmt::format("disk0 ({}) is attached {}; the installation would not be kept. Attach it "
                                       "read-write: attach disk0 {} rw",
                                       disk, definition_.volumeOverlay ? "as an overlay" : "read-only", disk));
    std::error_code ec;
    const long long diskBytes = static_cast<long long>(fs::file_size(fs::u8path(disk), ec));
    if (ec) throw MonitorError("cannot read disk0 (" + disk + "): " + ec.message());
    if (diskBytes < d->minimumDiskBytes)
        throw MonitorError(fmt::format("disk0 ({}) holds {} bytes; {} needs at least {} ({}). Create a larger one: "
                                       "create disk0 {} {} --yes",
                                       disk, diskBytes, d->title, d->minimumDiskBytes, megabytes(d->minimumDiskBytes),
                                       disk, megabytes(d->minimumDiskBytes)));
    for (const install::StationRequirement& need : d->stations) {
        configuration::EmulatorConfig probe;
        probe.stations = definition_.stations;
        probe.applyDefaultStationsIfNoneDeclared();
        bool found = false;
        for (const configuration::StationConfig& s : probe.stations)
            if (s.id() == need.id && eq(s.role, need.role.c_str())) found = true;
        if (!found)
            throw MonitorError(fmt::format("{} needs a {} station at {} ({}). Add it: set station {} role {}", d->title,
                                           need.role, need.id, need.why, need.id, need.role));
    }

    // ---- confirmation, as `create` asks it
    const bool constructed = machineConstructed();
    const bool running = monitor_ && monitor_->executionActive();
    const bool data = holdsData(disk);
    std::vector<std::string> consequences;
    if (data) consequences.push_back("disk0 (" + disk + ") holds data, which will be erased");
    if (constructed)
        consequences.push_back(std::string("the machine is ") + (running ? "running" : "constructed") +
                               " and will be reset");
    if (!consequences.empty() && !yes) {
        std::string what;
        for (std::size_t i = 0; i < consequences.size(); ++i) what += (i ? "; " : "") + consequences[i];
        if (!confirm(what + ". Continue?",
                     what + ": not done; use 'autoinstall " + d->id +
                         " --yes' to confirm from a command file or piped input")) {
            fmt::print("autoinstall cancelled\n");
            return;
        }
    }

    const std::map<std::string, std::string> volumes = prepareMedia();

    // ---- the machine
    if (constructed) {
        if (running) executeTokens({"stop"});
        executeTokens({"reset", "--yes"});
    }
    if (data) {
        // As `create` does it: never under another emulator, and replaced
        // in one step by a blank image of the same size.
        std::string why;
        if (storage::BlankMedia::inUse(disk, why))
            throw MonitorError("disk0 (" + disk + ") is in use by another emulator (" + why + "); it was not erased");
        try {
            storage::BlankMedia::writeDisk(disk, diskBytes, true);
        } catch (const std::exception& e) {
            throw MonitorError("cannot erase disk0 (" + disk + "): " + e.what());
        }
        target.progress(fmt::format("erased disk0 ({}, {} bytes)", disk, diskBytes));
    }
    executeTokens({"set", "machine", "model", d->model});
    executeTokens({"set", "machine", "ipl-source", "diskette"});
    executeTokens({"set", "machine", "ipl-type", "attend"});
    executeTokens({"attach", "diskette0", volumes.at(d->volume(d->iplVolume)->key), "ro"});
    target.progress(fmt::format("IPL from volume {} (model {})", d->iplVolume, d->model));
    executeTokens({"ipl"});

    const auto started = std::chrono::steady_clock::now();
    install::InstallEngine engine(*d, target, volumes);
    engine.setVerbose(verbose);
    engine.setCheckPrograms(check);
    const install::InstallFailure failure = engine.run();
    const auto minutes =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count() / 60.0;
    if (failure.failed) {
        const std::string screen = quotedScreen(failure.screen);
        throw MonitorError(fmt::format("autoinstall {} stopped after {:.1f} minutes at {}\n  {}\n  W1:\n{}  hint: {}",
                                       d->id, minutes, failure.step, failure.reason, screen, failure.hint));
    }
    target.progress(fmt::format("{} installed on {} in {:.1f} minutes: {}", d->title, disk, minutes,
                                d->successDescription));
    if (d->shutdown.empty()) {
        target.progress("the machine is running and W1 is signed on; 'save config <file>' keeps this setup");
        return;
    }
    for (const install::VolumeSource& v : d->volumes)
        if (!v.allowBadReason.empty()) target.progress("workaround: volume " + v.key + " used with damaged sectors: " + v.allowBadReason);
    for (const std::string& w : engine.workarounds()) target.progress("workaround: " + w);
    const std::vector<std::string> installed = engine.installedPrograms();
    for (const std::string& name : installed) target.progress("installed: " + name);
    for (const install::LicensedProgram& p : d->programs)
        if (p.skipped.empty() && !p.substitution.empty())
            target.progress("substitution: " + p.name + ": " + p.substitution);
    for (const install::LicensedProgram& p : d->programs)
        if (!p.skipped.empty()) target.progress("skipped: " + p.name + " (" + p.skipped + ")");
    target.progress(fmt::format("done: {} licensed programs installed, the system was stopped with STOP SYSTEM and "
                                "powered off; it is ready for IPL from disk0 ('ipl'); 'save config <file>' keeps "
                                "this setup",
                                installed.size()));
}

// `autoinstall check <release>`: the licensed-program checks of
// `autoinstall --check`, on a system the release already installed (the
// disk attached in any mode; an overlay keeps the check's library off the
// image).  The machine IPLs from the disk attended, the console answers the
// IPL sign-on as the installation's last one did, and the engine runs the
// success check, the program checks and the shutdown: the same steps, the
// same expected messages, the same failure report.
void SimulatorSession::checkInstalled(const std::string& id, bool verbose)
{
    const install::ReleaseDefinition* d = install::findRelease(id);
    if (d == nullptr) throw MonitorError("unknown release '" + id + "'; 'autoinstall list' shows them");
    if (definition_.volumePath.empty())
        throw MonitorError("autoinstall check signs on to the system on disk0, and no fixed disk is attached");
    if (machineConstructed()) {
        if (monitor_ && monitor_->executionActive()) executeTokens({"stop"});
        executeTokens({"reset", "--yes"});
    }
    AutoInstallTarget target(*this);
    executeTokens({"set", "machine", "ipl-source", "disk"});
    executeTokens({"set", "machine", "ipl-type", "attend"});
    target.progress(fmt::format("checking the licensed programs of {} on {}", d->title, definition_.volumePath));
    executeTokens({"ipl"});
    const auto started = std::chrono::steady_clock::now();
    install::InstallEngine engine(*d, target, {});
    engine.setVerbose(verbose);
    const install::InstallFailure failure = engine.runChecks();
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
    if (failure.failed) {
        const std::string screen = quotedScreen(failure.screen);
        throw MonitorError(fmt::format("autoinstall check {} failed after {} s at {}\n  {}\n  W1:\n{}  hint: {}", d->id,
                                       seconds, failure.step, failure.reason, screen, failure.hint));
    }
    target.progress(fmt::format("check passed: {} in {} s; the system was stopped with STOP SYSTEM and powered off",
                                d->successDescription, seconds));
}

}  // namespace sim36::monitor
