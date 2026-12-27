// `firmware`: the IPL ROS files a hardware CSP loads at power-on.
//
//   firmware [status] [<model>]          what is found where, and whether it is the bitsavers copy
//   firmware fetch <model>|all [--offline]
//                                        download from bitsavers (through the autoinstall media
//                                        cache) and put the intact file in the current folder
//   firmware extract <model> <file>      the same from a copy the user holds (the file, its ZIP,
//                                        the diskette as .IMD or a flat image)
//   firmware load <model> [--yes]        the power-on path a hardware CSP takes: find the file,
//                                        offer the download when it is missing, load the words
//   set firmware <model> <path>|default  configure the file's path (`save config` keeps it)
//
// The command is the only way SIM/36 downloads a ROS: `fetch` is an explicit
// request, and `load` (like the power-on of a future hardware CSP) asks first
// at the interactive prompt.  From a command file or piped input it never
// asks: it fails with the file, where to get it and where to put it, unless
// --yes says to download.  See docs/firmware.md.
#include <chrono>
#include <filesystem>

#include <fmt/format.h>

#include "Firmware/FirmwareLocator.h"
#include "Host/HostFile.h"
#include "Host/HttpDownload.h"
#include "Install/MediaCache.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"

#ifndef SIM36_VERSION
#define SIM36_VERSION "dev"
#endif

namespace sim36::monitor {

namespace fs = std::filesystem;

namespace {

bool eq(const std::string& a, const char* b) { return equalsIgnoreCase(a, b); }

std::string currentFolder()
{
    std::error_code ec;
    const fs::path here = fs::current_path(ec);
    if (ec) throw MonitorError("cannot tell the current folder: " + ec.message());
    return here.u8string();
}

const firmware::RosImage& rosFor(const std::string& model)
{
    const firmware::RosImage* r = firmware::findFirmwareItem(model);
    if (r == nullptr) {
        std::string names;
        for (const firmware::RosImage& i : firmware::rosImages()) names += (names.empty() ? "" : ", ") + i.item;
        throw MonitorError(fmt::format("no firmware file is known for '{}'; the known ones are {}", model,
                                       names));
    }
    return *r;
}

void say(const std::string& line) { fmt::print("{}\n", line); }

install::MediaCache::Fetcher networkFetcher()
{
    return [](const std::string& url, const std::string& part) {
        host::DownloadRequest request;
        request.url = url;
        request.path = part;
        request.userAgent = std::string("SIM36/") + SIM36_VERSION;
        auto last = std::chrono::steady_clock::now();
        request.progress = [&last](long long have, long long total) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last < std::chrono::seconds(5)) return;
            last = now;
            say(total > 0 ? fmt::format("  {} of {} bytes ({}%)", have, total, have * 100 / total)
                          : fmt::format("  {} bytes", have));
        };
        try {
            host::HttpDownload::fetch(request);
        } catch (const host::DownloadError& e) {
            throw install::MediaError(e.what());
        }
    };
}

}  // namespace

std::string SimulatorSession::firmwarePath(const std::string& model) const
{
    const auto it = definition_.firmwarePaths.find(model);
    return it == definition_.firmwarePaths.end() ? std::string() : it->second;
}

void SimulatorSession::setFirmware(const Args& a)
{
    if (a.size() != 4) throw MonitorError("set firmware <model> <path>|default  (5362-panel also takes none)");
    const firmware::RosImage& r = rosFor(a[2]);
    if (eq(a[3], "none")) {
        // Only an optional file can be left out: the panel program (the
        // panel's functions are then modelled).  A ROS cannot.
        if (r.role != firmware::FirmwareRole::PanelProgram)
            throw MonitorError(fmt::format("the {} cannot be left out; 'none' is for an optional file such as "
                                           "5362-panel",
                                           firmware::firmwareNoun(r)));
        definition_.firmwarePaths[r.item] = "none";
        fmt::print("firmware {}: not used; the panel's functions are modelled\n", r.item);
        return;
    }
    if (eq(a[3], "default")) {
        definition_.firmwarePaths.erase(r.item);
        fmt::print("firmware {}: {} in the current folder\n", r.item, r.fileName);
        return;
    }
    definition_.firmwarePaths[r.item] = fs::absolute(fs::u8path(resolvePath(a[3]))).lexically_normal().u8string();
    const firmware::RosLookup found = firmware::FirmwareLocator(currentFolder()).locate(r, firmwarePath(r.item));
    fmt::print("firmware {}: {}\n", r.item, found.describe());
}

firmware::RosLoad SimulatorSession::requireRos(const std::string& model, bool yes)
{
    const firmware::RosImage& r = rosFor(model);
    const firmware::FirmwareLocator locator(currentFolder());
    install::MediaCache cache(autoinstallCacheFolder(), networkFetcher(), say);
    auto ask = [&](const std::string& question) {
        if (yes) {
            say(question + " yes (--yes)");
            return true;
        }
        if (!sourceDirectories_.empty() || inputRedirected())
            throw MonitorError(locator.missingMessage(r) +
                               fmt::format(". Not downloaded: no one was asked, as input is a command file or a "
                                           "pipe; 'firmware load {} --yes' or 'firmware fetch {}' says yes",
                                           r.item, r.item));
        return confirm(question, "");
    };
    try {
        return locator.require(r, firmwarePath(r.item), ask, cache, say);
    } catch (const firmware::FirmwareError& e) {
        throw MonitorError(e.what());
    }
}

void SimulatorSession::firmwareCommand(const Args& a)
{
    const char* usage = "firmware [status] [<model>] | firmware fetch <model>|all [--offline] | "
                        "firmware extract <model> <file> | firmware load <model> [--yes]";
    Args words;
    bool yes = false, offline = false;
    for (std::size_t i = 1; i < a.size(); ++i) {
        if (eq(a[i], "--yes")) yes = true;
        else if (eq(a[i], "--offline")) offline = true;
        else if (a[i].rfind("--", 0) == 0) throw MonitorError("unknown option '" + a[i] + "'; " + usage);
        else words.push_back(a[i]);
    }
    const std::string verb = words.empty() ? std::string("status") : toLower(words[0]);
    const firmware::FirmwareLocator locator(currentFolder());

    if (verb == "status" || (words.size() == 1 && firmware::findFirmwareItem(words[0]) != nullptr)) {
        if (yes || offline) throw MonitorError(usage);
        const std::string only = verb == "status" ? (words.size() == 2 ? words[1] : "") : words[0];
        if (words.size() > 2) throw MonitorError(usage);
        for (const firmware::RosImage& r : firmware::rosImages()) {
            if (!only.empty()) {
                // A model shows all its files; an item such as 5362-panel only itself.
                const firmware::RosImage& sel = rosFor(only);
                const bool model = eq(only, sel.model.c_str());
                if (&r != &sel && !(model && r.model == sel.model)) continue;
            }
            if (firmwarePath(r.item) == "none") {
                fmt::print("{}  {:<11}  not used ('set firmware {} none'); the panel is modelled\n", r.item,
                           r.fileName, r.item);
                continue;
            }
            const firmware::RosLookup found = locator.locate(r, firmwarePath(r.item));
            if (r.role == firmware::FirmwareRole::PanelProgram)
                fmt::print("{}  {:<11}  the panel processor's program (optional)  {}\n", r.item, r.fileName,
                           found.describe());
            else
                fmt::print("{}  {:<11}  bytes {:04X}-{:04X} -> CS {:04X}-{:04X}  {}\n", r.item, r.fileName,
                           r.rosOffset, r.rosOffset + r.rosBytes - 1, r.loadAddress,
                           r.loadAddress + r.rosWords() - 1, found.describe());
        }
        fmt::print("lookup: the configured path, else the file in {}; 'firmware fetch <model>' downloads a missing "
                   "one from bitsavers\n",
                   locator.folder());
        return;
    }
    if (verb == "fetch") {
        if (words.size() != 2 || yes) throw MonitorError(usage);
        std::vector<const firmware::RosImage*> which;
        if (eq(words[1], "all"))
            for (const firmware::RosImage& r : firmware::rosImages()) which.push_back(&r);
        else
            which.push_back(&rosFor(words[1]));
        install::MediaCache cache(autoinstallCacheFolder(), offline ? nullptr : networkFetcher(), say);
        for (const firmware::RosImage* r : which) {
            const firmware::RosLookup found = locator.locate(*r, "");
            if (found.found()) {
                say(fmt::format("firmware {}: {}", r->item, found.describe()));
                continue;
            }
            try {
                locator.fetch(*r, cache, say);
            } catch (const firmware::FirmwareError& e) {
                throw MonitorError(fmt::format("firmware fetch {}: {}", r->item, e.what()));
            }
            const std::string configured = firmwarePath(r->item);
            if (!configured.empty())
                say(fmt::format("firmware {}: note: the configured path {} is used before it; 'set firmware {} "
                                "default' uses the file in the current folder",
                                r->item, configured, r->item));
        }
        return;
    }
    if (verb == "extract") {
        if (words.size() != 3 || yes || offline) throw MonitorError(usage);
        const firmware::RosImage& r = rosFor(words[1]);
        try {
            locator.installFrom(r, resolvePath(words[2]), say);
        } catch (const firmware::FirmwareError& e) {
            throw MonitorError(fmt::format("firmware extract {}: {}", r.item, e.what()));
        }
        return;
    }
    if (verb == "load") {
        if (words.size() != 2 || offline) throw MonitorError(usage);
        const firmware::RosLoad load = requireRos(words[1], yes);
        fmt::print("firmware {}: {} words for CS {:04X}-{:04X} from {}\n", load.lookup.image->model,
                   load.words.size(), load.loadAddress, load.loadAddress + load.words.size() - 1,
                   load.lookup.describe());
        return;
    }
    throw MonitorError(usage);
}

}  // namespace sim36::monitor
