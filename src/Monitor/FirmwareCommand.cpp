// The IPL ROS files a hardware CSP loads at power-on.
//
//   show firmware [<model>]              what is found where, and whether it is the bitsavers copy
//   fetch firmware <model>|all [--offline]
//                                        download from bitsavers (through the autoinstall media
//                                        cache) and put the intact file in the current folder
//   extract firmware <model> <file>      the same from a copy the user holds (the file, its ZIP,
//                                        the diskette as .IMD or a flat image)
//   load firmware <model> [--yes]        the power-on path a hardware CSP takes: find the file,
//                                        offer the download when it is missing, load the words
//   set firmware <model> <path>|default  configure the file's path (`save config` keeps it)
//
// SIM/36 never downloads a ROS unasked: `fetch` is an explicit request, and
// `load` (like the power-on of a hardware CSP) asks first
// at the interactive prompt.  From a command file or piped input it never
// asks: it fails with the file, where to get it and where to put it, unless
// --yes says to download.  See docs/firmware.md.
#include <filesystem>

#include <fmt/format.h>

#include "Firmware/FirmwareDownload.h"
#include "Firmware/FirmwareLocator.h"
#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Install/MediaCache.h"
#include "Install/MediaFetcher.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"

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

void say(const std::string& line) { host::print("{}\n", line); }

const host::CancellationToken& cancellation() { return host::OperatorIo::current().cancellation(); }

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
            throw MonitorError(fmt::format("the {} is required; 'none' is only for an optional file",
                                           firmware::firmwareNoun(r)));
        definition_.firmwarePaths[r.item] = "none";
        host::print("firmware {}: not used\n", r.item);
        return;
    }
    if (eq(a[3], "default")) {
        definition_.firmwarePaths.erase(r.item);
        host::print("firmware {}: {} in the current folder\n", r.item, r.fileName);
        return;
    }
    definition_.firmwarePaths[r.item] = fs::absolute(fs::u8path(resolvePath(a[3]))).lexically_normal().u8string();
    const firmware::RosLookup found = firmware::FirmwareLocator(currentFolder()).locate(r, firmwarePath(r.item));
    host::print("firmware {}: {}\n", r.item, found.describe());
}

firmware::FirmwareStatus SimulatorSession::firmwareStatus(const std::string& item) const
{
    const firmware::RosImage& r = rosFor(item);
    return firmware::firmwareStatus(r, firmwarePath(r.item), currentFolder());
}

std::string SimulatorSession::downloadFirmware(const std::string& item, const std::string& folder)
{
    const firmware::RosImage& r = rosFor(item);
    install::MediaCache cache(autoinstallCacheFolder(), install::networkFetcher(say, cancellation()), say,
                              &cancellation());
    try {
        return firmware::downloadFirmware(r, folder, cache, say);
    } catch (const firmware::FirmwareError& e) {
        throw MonitorError(e.what(), e.failure());
    }
}

firmware::RosLoad SimulatorSession::requireRos(const std::string& model, bool yes)
{
    const firmware::RosImage& r = rosFor(model);
    const firmware::FirmwareLocator locator(currentFolder());
    install::MediaCache cache(autoinstallCacheFolder(), install::networkFetcher(say, cancellation()), say,
                              &cancellation());
    auto ask = [&](const std::string& question) {
        if (yes) {
            say(question + " yes (--yes)");
            return true;
        }
        if (!sourceDirectories_.empty() || inputRedirected())
            throw MonitorError(locator.missingMessage(r) +
                               fmt::format("; not asked from a command file or pipe; 'load firmware {} --yes' says yes",
                                           r.item));
        return confirm(question, "");
    };
    try {
        return locator.require(r, firmwarePath(r.item), ask, cache, say);
    } catch (const firmware::FirmwareError& e) {
        throw MonitorError(e.what(), e.failure());
    }
}

void SimulatorSession::firmwareCommand(const Args& a)
{
    const std::string verb = toLower(a[0]);
    const char* usage = verb == "show"      ? "show firmware [<model>]"
                        : verb == "fetch"   ? "fetch firmware <model>|all [--offline]"
                        : verb == "extract" ? "extract firmware <model> <file>"
                                            : "load firmware <model> [--yes]";
    if (a.size() < 2 || !eq(a[1], "firmware")) throw MonitorError(usage);
    Args words;
    bool yes = false, offline = false;
    for (std::size_t i = 2; i < a.size(); ++i) {
        if (eq(a[i], "--yes")) yes = true;
        else if (eq(a[i], "--offline")) offline = true;
        else if (a[i].rfind("--", 0) == 0) throw MonitorError("unknown option '" + a[i] + "'; " + usage);
        else words.push_back(a[i]);
    }
    const firmware::FirmwareLocator locator(currentFolder());

    if (verb == "show") {
        if (yes || offline || words.size() > 1) throw MonitorError(usage);
        const std::string only = words.empty() ? std::string() : words[0];
        for (const firmware::RosImage& r : firmware::rosImages()) {
            if (!only.empty()) {
                // A model shows all its files; an item such as 5362-panel only itself.
                const firmware::RosImage& sel = rosFor(only);
                const bool model = eq(only, sel.model.c_str());
                if (&r != &sel && !(model && r.model == sel.model)) continue;
            }
            if (firmwarePath(r.item) == "none") {
                host::print("{}  {:<11}  not used ('set firmware {} none')\n", r.item,
                           r.fileName, r.item);
                continue;
            }
            const firmware::RosLookup found = locator.locate(r, firmwarePath(r.item));
            if (r.role == firmware::FirmwareRole::PanelProgram)
                host::print("{}  {:<11}  the panel processor's program (optional)  {}\n", r.item, r.fileName,
                           found.describe());
            else
                host::print("{}  {:<11}  bytes {:04X}-{:04X} -> CS {:04X}-{:04X}  {}\n", r.item, r.fileName,
                           r.rosOffset, r.rosOffset + r.rosBytes - 1, r.loadAddress,
                           r.loadAddress + r.rosWords() - 1, found.describe());
        }
        host::print("lookup: the configured path, else the file in {}; 'fetch firmware <model>' downloads it\n",
                   locator.folder());
        return;
    }
    if (verb == "fetch") {
        if (words.size() != 1 || yes) throw MonitorError(usage);
        std::vector<const firmware::RosImage*> which;
        if (eq(words[0], "all"))
            for (const firmware::RosImage& r : firmware::rosImages()) which.push_back(&r);
        else
            which.push_back(&rosFor(words[0]));
        install::MediaCache cache(autoinstallCacheFolder(),
                                  offline ? nullptr : install::networkFetcher(say, cancellation()), say,
                                  &cancellation());
        for (const firmware::RosImage* r : which) {
            const firmware::RosLookup found = locator.locate(*r, "");
            if (found.found()) {
                say(fmt::format("firmware {}: {}", r->item, found.describe()));
                continue;
            }
            try {
                locator.fetch(*r, cache, say);
            } catch (const firmware::FirmwareError& e) {
                throw MonitorError(fmt::format("fetch firmware {}: {}", r->item, e.what()), e.failure());
            }
            const std::string configured = firmwarePath(r->item);
            if (!configured.empty())
                say(fmt::format("firmware {}: the configured path {} comes first; 'set firmware {} default' uses this file",
                                r->item, configured, r->item));
        }
        return;
    }
    if (verb == "extract") {
        if (words.size() != 2 || yes || offline) throw MonitorError(usage);
        const firmware::RosImage& r = rosFor(words[0]);
        try {
            locator.installFrom(r, resolvePath(words[1]), say);
        } catch (const firmware::FirmwareError& e) {
            throw MonitorError(fmt::format("extract firmware {}: {}", r.item, e.what()));
        }
        return;
    }
    if (words.size() != 1 || offline) throw MonitorError(usage);
    const firmware::RosLoad load = requireRos(words[0], yes);
    host::print("firmware {}: {} words for CS {:04X}-{:04X} from {}\n", load.lookup.image->model, load.words.size(),
               load.loadAddress, load.loadAddress + load.words.size() - 1, load.lookup.describe());
}

}  // namespace sim36::monitor
