#include "Configuration/ConfigCheck.h"

#include <map>
#include <set>

#include <fmt/format.h>

#include "Configuration/SettingRules.h"
#include "Devices/DeviceCodes.h"
#include "Host/SnusnuLink.h"
#include "Monitor/CommandRegistry.h"

namespace sim36::configuration {

namespace {

using Problems = std::vector<ConfigProblem>;

void report(Problems& out, ConfigField field, std::string message)
{
    out.push_back({std::move(field), std::move(message), false});
}

// Report a rule's refusal, if there is one.
void refuse(Problems& out, ConfigField field, const std::string& refusal, const std::string& prefix = {})
{
    if (!refusal.empty()) report(out, std::move(field), prefix + refusal);
}

// ---- what stops an IPL

void checkMachine(const EmulatorConfig& c, Problems& out)
{
    if (!ModelTable::isKnown(c.model)) {
        report(out, ConfigField::machine("model"),
               fmt::format("unknown model '{}'; known models are {}", c.model,
                           settings::joinChoices(ModelTable::known(), ", ")));
        refuse(out, ConfigField::machine("csp-type"), settings::cspTypeRefusal(c.cspType));
    } else {
        if (c.mainStorageKb != 0)
            refuse(out, ConfigField::machine("storage"), settings::storageRefusal(c.model, c.mainStorageKb));
        const std::string unknown = settings::cspTypeRefusal(c.cspType);
        refuse(out, ConfigField::machine("csp-type"), unknown);
        if (unknown.empty() && !CspTypeTable::supportsModel(c.cspType, c.model))
            report(out, ConfigField::machine("csp-type"),
                   fmt::format("CSP type {} does not support machine model {}", c.cspType, c.model));
    }
    refuse(out, ConfigField::machine("ipl-type"), settings::iplTypeRefusal(c.iplType));
}

// There is one virtual printer implementation.  PB is therefore its device
// identity, implied by the role rather than an independent model-selection
// knob.  Keep accepting explicit PB in old files, but do not claim to
// emulate another physical printer personality.
bool printerCodeRefused(const StationConfig& s)
{
    return s.isPrinter() && s.deviceCodeGiven && !devices::DeviceCodes::isPrinterRoleCode(s.deviceCode);
}

void checkPrinterOutput(const StationConfig& s, Problems& out)
{
    const std::string station = "station " + s.id();
    const ConfigField field = ConfigField::station(s, "output");
    const settings::PrinterOutput* output = settings::findPrinterOutput(s.printerOutput);
    if (output == nullptr) {
        report(out, field, station + " printer output must be " + settings::joinChoices(settings::printerOutputNames()));
        return;
    }
    if (!s.isPrinter()) {
        if (s.printerOutput != "tn5250" || !s.printerOutputPath.empty())
            report(out, field, station + " is not a printer but has printer output configured");
        return;
    }
    if (output->takesPath() && s.printerOutputPath.empty())
        report(out, field, station + " " + s.printerOutput + " output needs a path");
    if (s.printerOutput == "pdfout") {
        // Every PDF needs the bundled font; a missing one would fail
        // the first job, long after the configuration looked fine.
        std::string searched;
        if (settings::pdfFontMissing(searched))
            report(out, field, station + " pdfout output needs fonts/IBMPlexMono-Regular.ttf; not found in " + searched);
    }
    if (!output->takesPath() && !s.printerOutputPath.empty())
        report(out, field, station + " has an output path but does not use a file output");
    if (s.printerOutput != "tn5250" && s.listenPort != 0)
        report(out, ConfigField::station(s, "listen"),
               station + " cannot have both a local printer output and a TN5250 listener");
}

// Every station's device code has to be one SSP knows, because SSP
// resolves it in a table of its own and a code that is not in it leaves
// the station unmatched.
void checkDeviceCode(const StationConfig& s, Problems& out)
{
    if (printerCodeRefused(s)) return;   // reported already
    const std::string code = s.isPrinter() ? devices::DeviceCodes::kPrinterRoleCode : s.deviceCode;
    devices::DeviceCodes::Entry e;
    if (!devices::DeviceCodes::tryLookup(code, e))
        report(out, ConfigField::station(s, "device-code"), fmt::format(
            "station {}: SSP does not know device_code {}; display codes: {}; printer codes: {}",
            s.id(), code, devices::DeviceCodes::knownCodes(false), devices::DeviceCodes::knownCodes(true)));
    else if (e.isPrinter() != s.isPrinter())
        report(out, ConfigField::station(s, "device-code"), fmt::format(
            "station {} is a {} but device_code {} is a {} code", s.id(), s.isPrinter() ? "printer" : "display",
            code, e.isPrinter() ? "printer" : "display"));
}

void checkStations(const EmulatorConfig& c, Problems& out)
{
    // SC21-9052 page 2-16: "The system console must be placed at work
    // station address 0."  A machine with no console never finishes IPL.
    StationConfig console;
    if (c.console() == nullptr)
        report(out, ConfigField::station(console, "role"), "a console is required at station 0.0");
    for (const StationConfig& s : c.stations)
        if (s.isPrinter() && s.isConsole())
            report(out, ConfigField::station(s, "role"),
                   "station 0.0 cannot be a printer; it is the system console");
    for (const StationConfig& s : c.stations)
        if (printerCodeRefused(s))
            report(out, ConfigField::station(s, "device-code"),
                   fmt::format("station {}: a printer's device_code must be PB, not {}", s.id(), s.deviceCode));

    for (const StationConfig& s : c.stations) {
        checkPrinterOutput(s, out);
        if (!settings::isPrinterPaper(s.printerPaper))
            report(out, ConfigField::station(s, "paper"),
                   "station " + s.id() + " printer paper must be " + settings::joinChoices(settings::printerPapers()));
        checkDeviceCode(s, out);
    }

    std::set<std::string> seen;
    for (const StationConfig& s : c.stations)
        if (!seen.insert(s.id()).second) report(out, ConfigField::station(s, "id"), "duplicate station " + s.id());

    std::set<int> ports;
    for (const StationConfig& s : c.stations)
        if (s.listenPort != 0 && !ports.insert(s.listenPort).second)
            report(out, ConfigField::station(s, "listen"),
                   "two stations share TCP port " + std::to_string(s.listenPort));
}

// ---- what the commands refuse

void checkMachineSettings(const EmulatorConfig& c, Problems& out)
{
    refuse(out, ConfigField::machine("csp-attachments"), settings::cspAttachmentsRefusal(c.cspAttachments));
    refuse(out, ConfigField::machine("ipl-source"), settings::iplSourceRefusal(c.iplSourceName));
    refuse(out, ConfigField::machine("ipl-option"), settings::iplOptionRefusal(c.iplOption));
    for (const auto& [item, path] : c.firmwarePaths) {
        refuse(out, ConfigField::firmware(item), settings::firmwareItemRefusal(item));
        refuse(out, ConfigField::firmware(item), settings::firmwarePathRefusal(item, path));
    }
    // The bounds the INI reader has: each value fills a guest field.
    if (c.taskWorkAreaSectors < 0 || c.taskWorkAreaSectors > settings::kMaxTaskWorkAreaSectors)
        report(out, ConfigField::advanced("task-work-area-sectors"),
               fmt::format("task work area must be 0 to {} sectors", settings::kMaxTaskWorkAreaSectors));
    if (c.hostProcessorFeature < 0 || c.hostProcessorFeature > settings::kMaxHostProcessorFeature)
        report(out, ConfigField::advanced("host-processor-feature"),
               fmt::format("host processor feature must be hex 0 to {:X}", settings::kMaxHostProcessorFeature));
    if (c.consoleSignOnRouterKey < 0 || c.consoleSignOnRouterKey > settings::kMaxSignOnRouterKey)
        report(out, ConfigField::advanced("signon-router-key"),
               fmt::format("sign-on router key must be hex 0 to {:X}", settings::kMaxSignOnRouterKey));
}

void checkStationSettings(const StationConfig& s, Problems& out)
{
    refuse(out, ConfigField::station(s, "id"), settings::stationIdRefusal(s.port, s.address));
    refuse(out, ConfigField::station(s, "role"), settings::stationRoleRefusal(s.role));
    refuse(out, ConfigField::station(s, "access"), settings::stationAccessRefusal(s, s.access));
    refuse(out, ConfigField::station(s, "listen"), settings::stationListenRefusal(s.listenHost, s.listenPort));
}

void checkNetworkSettings(const EmulatorConfig& c, bool guiTerminals, Problems& out)
{
    if (!settings::isEndpoint(c.multiplexHost, c.multiplexPort, 1))
        report(out, ConfigField::multiplex(), "set terminal multiplex listen needs host:port");
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; ++bus) {
        const Twx1Config& t = c.twx1[static_cast<std::size_t>(bus)];
        if (t.enabled()) refuse(out, ConfigField::twx1(bus), settings::twx1ListenRefusal(t.host, t.port));
    }

    // Two listeners cannot have one endpoint.  Stations among themselves are
    // checked above.
    std::map<std::string, std::string> owners;
    if (c.multiplexerNeeded(guiTerminals))
        owners[c.multiplexHost + ":" + std::to_string(c.multiplexPort)] = "terminal multiplex";
    auto claim = [&](const ConfigField& field, const std::string& name, const std::string& endpoint) {
        const auto [at, fresh] = owners.emplace(endpoint, name);
        if (!fresh) report(out, field, fmt::format("{} and {} share {}", name, at->second, endpoint));
    };
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; ++bus)
        if (c.twx1Bus(bus))
            claim(ConfigField::twx1(bus), fmt::format("twx1 {}", bus), c.twx1[static_cast<std::size_t>(bus)].endpoint());
    const std::map<std::string, std::string> shared = owners;
    for (const StationConfig& s : c.stations) {
        const std::string endpoint = s.listenHost + ":" + std::to_string(s.listenPort);
        const auto at = shared.find(endpoint);
        if (c.stationListens(s, guiTerminals) && at != shared.end())
            report(out, ConfigField::station(s, "listen"),
                   fmt::format("station {} and {} share {}", s.id(), at->second, endpoint));
    }
}

void checkLineSettings(const CommLineConfig& l, Problems& out)
{
    const std::string prefix = l.id() + ": ";
    if (l.line < CommLineConfig::kFirstLine || l.line > CommLineConfig::kLastLine)
        report(out, ConfigField::line(l, "line"),
               fmt::format("{}line number must be {}-{}", prefix, CommLineConfig::kFirstLine, CommLineConfig::kLastLine));
    refuse(out, ConfigField::line(l, "protocol"), settings::lineProtocolRefusal(l.protocol));
    if (!l.snusnuUrl.empty())
        refuse(out, ConfigField::line(l, "snusnu"), host::validateSnusnuUrl(l.snusnuUrl), prefix);
    if (!l.snusnuTokenSource.empty())
        refuse(out, ConfigField::line(l, "snusnu-token"), settings::tokenSourceRefusal(l.snusnuTokenSource), prefix);
    if (!l.snusnuCaFile.empty())
        refuse(out, ConfigField::line(l, "snusnu-ca-file"), settings::caFileRefusal(l.snusnuCaFile), prefix);
    std::string name;
    if (!l.snusnuLocalCp.empty())
        refuse(out, ConfigField::line(l, "snusnu-cp"), settings::snaNameRefusal("snusnu-cp", l.snusnuLocalCp, name), prefix);
    if (!l.snusnuPartner.empty())
        refuse(out, ConfigField::line(l, "snusnu-partner"),
               settings::snaNameRefusal("snusnu-partner", l.snusnuPartner, name), prefix);
}

}  // namespace

std::vector<ConfigProblem> checkDefinition(const EmulatorConfig& c)
{
    Problems out;
    if (c.volumePath.empty())
        out.push_back({ConfigField::disk("path"), "[machine] volume is required", true});
    checkMachine(c, out);
    checkStations(c, out);
    return out;
}

std::vector<ConfigProblem> checkDraft(const EmulatorConfig& c, bool guiTerminals)
{
    Problems out = checkDefinition(c);
    checkMachineSettings(c, out);
    for (const StationConfig& s : c.stations) checkStationSettings(s, out);
    checkNetworkSettings(c, guiTerminals, out);
    std::set<int> lines;
    for (const CommLineConfig& l : c.commLines) {
        checkLineSettings(l, out);
        if (!lines.insert(l.line).second) report(out, ConfigField::line(l, "line"), "duplicate " + l.id());
    }
    return out;
}

}  // namespace sim36::configuration
