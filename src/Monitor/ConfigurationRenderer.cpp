#include "Monitor/ConfigurationRenderer.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

#include <fmt/format.h>

#include "Configuration/SettingRules.h"
#include "Monitor/CommandRegistry.h"

namespace sim36::monitor {

using configuration::EmulatorConfig;
using configuration::StationConfig;

namespace {

const char* onOff(bool v) { return v ? "on" : "off"; }
std::string displayPath(const std::string& v) { return v.empty() ? "(none)" : v; }

bool pathOutput(const std::string& output) { return configuration::settings::outputTakesPath(output); }

std::string fixedDiskMode(const EmulatorConfig& c)
{
    return c.volumeOverlay ? "overlay" : c.volumeReadOnly ? "readonly" : "writable";
}

std::string absolutePath(const std::string& path)
{
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(path, ec);
    if (ec) return path;
    return p.lexically_normal().string();
}

std::vector<StationConfig> sorted(const EmulatorConfig& c)
{
    std::vector<StationConfig> s = c.stations;
    std::stable_sort(s.begin(), s.end(), [](const StationConfig& a, const StationConfig& b) {
        return a.port != b.port ? a.port < b.port : a.address < b.address;
    });
    return s;
}

}  // namespace

std::string ConfigurationRenderer::renderHuman(const EmulatorConfig& c, bool latched)
{
    std::string w;
    auto line = [&](const std::string& s) { w += s; w += '\n'; };
    line(fmt::format("configuration {}", latched ? "latched" : "editable"));
    line("machine:");
    line(fmt::format("  model                  {}", c.model));
    if (!equalsIgnoreCase(c.cspType, c.model))
        line(fmt::format("  csp type               {} ({})", c.cspType,
                         configuration::cspKindName(c.cspKind())));
    line(fmt::format("  memory                 {}K [{}]", c.installedStorageKb(),
                     c.mainStorageKb != 0 ? "set" : "model maximum"));
    line(fmt::format("  task work area         {} sectors", c.taskWorkAreaSectors));
    line(fmt::format("  IPL type               {}", c.iplType));
    line(fmt::format("  IPL source             {}", c.iplSourceName));
    line(fmt::format("  IPL option             {:04X}", c.iplOption));

    w += renderDevices(c);

    line("terminal:");
    if (c.terminalGui) line(fmt::format("  gui                    {}", onOff(*c.terminalGui)));
    line(fmt::format("  multiplex              {}", onOff(c.stationMultiplex)));
    line(fmt::format("  multiplex listen       {}:{}", c.multiplexHost, c.multiplexPort));
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; bus++)
        if (c.twx1Bus(bus))
            line(fmt::format("  twx1 {} listen          {}", bus, c.twx1[static_cast<std::size_t>(bus)].endpoint()));
    line(fmt::format("  auto-signon            {}", onOff(c.listenerAutoSignOn)));

    line("stations:");
    std::vector<StationConfig> stations = sorted(c);
    if (stations.empty()) {
        line("  none defined; IPL uses the default topology");
        return w;
    }
    for (const StationConfig& s : stations) {
        std::string description = fmt::format("  {:<3} role={} device-code={}",
                                              s.id(), s.role, s.deviceCode);
        if (s.isPrinter()) {
            description += " output=";
            description += pathOutput(s.printerOutput)
                ? s.printerOutput + " " + s.printerOutputPath : s.printerOutput;
            if (s.printerOutput == "pdfout" || s.printerOutput == "tray") description += " paper=" + s.printerPaper;
        }
        if (s.access != configuration::StationAccess::Default)
            description += fmt::format(" access={}", configuration::stationAccessName(s.access));
        // The multiplexer replaces only display listeners.  Printer TN5250
        // endpoints remain active and should still be reported.
        const bool listens = s.access == configuration::StationAccess::Listener ||
                             (c.followsMultiplexSwitch(s) && !c.stationMultiplex);
        if (!s.isConsole() && s.listenPort != 0 && (s.isPrinter() || listens))
            description += fmt::format(" listen={}:{}", s.listenHost, s.listenPort);
        line(description);
    }
    return w;
}

std::string ConfigurationRenderer::renderDevices(const EmulatorConfig& c)
{
    std::string w;
    auto line = [&](const std::string& s) { w += s; w += '\n'; };
    line("media:");
    line(fmt::format("  disk0                  {}  {}", displayPath(c.volumePath), fixedDiskMode(c)));
    if (c.diskettePath.empty())
        line("  diskette0              (none)");
    else
        line(fmt::format("  diskette0              {}  {}", c.diskettePath,
                         c.disketteReadOnly ? "readonly" : "writable"));
    if (!c.tape || c.tape->path.empty())
        line("  tape0                  (none)");
    else
        line(fmt::format("  tape0                  {}  {}", c.tape->path,
                         c.tape->readOnly ? "readonly" : "writable"));

    line("communications:");
    if (c.commLines.empty())
        line("  (no lines)");
    for (const configuration::CommLineConfig& l : c.commLines) {
        line(fmt::format("  {:<22} {}  2609 CMN{:02d} EIA-232/V.24  {}", l.id(), l.protocol, l.line,
                         l.snusnu ? "snusnu " + l.effectiveUrl() + (l.snusnuUrl.empty() ? " (default)" : "")
                                  : std::string("nothing connected")));
        if (!l.snusnu) continue;
        line(fmt::format("    credential           {}", l.describeToken()));
        line(fmt::format("    CA file              {}",
                         l.snusnuCaFile.empty() ? "(platform trust store)" : l.snusnuCaFile));
        line(fmt::format("    local CP             {}",
                         l.snusnuLocalCp.empty() ? "(from the guest's XID3)" : l.snusnuLocalCp));
        const std::string partner = l.effectivePartner();
        line(fmt::format("    partner              {}{}", partner.empty() ? "none (answer only)" : partner,
                         l.snusnuPartner.empty() ? " (default)" : ""));
    }
    return w;
}

std::string ConfigurationRenderer::renderMachine(const EmulatorConfig& c)
{
    const configuration::MachineModel& m = c.machineModel();
    std::string w;
    auto line = [&](const std::string& s) { w += s; w += '\n'; };
    line(fmt::format("machine model {}: {}", m.name, m.machineType));
    line(fmt::format("  {}", m.description));
    if (c.modelOrigin == configuration::ModelOrigin::Default && c.modelEvidence.empty())
        line("  chosen by              not set; the next IPL detects it from the media");
    else
        line(fmt::format("  chosen by              {}{}", configuration::modelOriginName(c.modelOrigin),
                         c.modelEvidence.empty() ? "" : " (" + c.modelEvidence + ")"));
    line(fmt::format("  system identity        {:02X} (0850 and 08BD, UDT system entry customize[0])",
                     m.systemIdentity));
    line(fmt::format("  hosted M36             {} (08E0 bit 80 {})", m.hostedM36 ? "yes" : "no",
                     m.hostedM36 ? "set" : "clear"));
    if (m.hostedM36)
        line(fmt::format("  host processor         model {}, feature {:04X}, {} (08E2, 08E6, 0A88)",
                         c.hostModel, c.hostProcessorFeature, c.hostProcessorModel));
    else
        line("  host processor         none (08E2..08E7 and 0A88..0A8A not written)");
    line(fmt::format("  main storage           {}K{} (0841, 0843, 0852: {:04X} 2K pages); sizes {}",
                     c.installedStorageKb(), c.mainStorageKb != 0 ? " [set]" : "",
                     c.installedStorageKb() / 2, configuration::ModelTable::storageSizesText(c.model)));
    line(fmt::format("  microcode volumes      {}", m.microcodeVolumes));
    line(fmt::format("  diskette               {}", m.diskette));
    line(fmt::format("  SSP                    {}", m.note));
    line(fmt::format("  csp type               {} ({})", c.cspType, configuration::cspKindName(c.cspKind())));
    if (c.cspKind() == configuration::CspKind::Microcode)
        line(fmt::format("  csp attachments        {}", c.cspAttachments));
    line("models:");
    for (const configuration::MachineModel& e : configuration::ModelTable::all()) {
        std::string aliases;
        for (const char* a : e.aliases) aliases += (aliases.empty() ? " (also " : ", ") + std::string(a);
        if (!aliases.empty()) aliases += ")";
        line(fmt::format("  {:<10} {:02X}  {}{}", e.name, e.systemIdentity, e.machineType, aliases));
    }
    return w;
}

namespace {

// The `set station` lines that turn `from` into `to`, applying each line's
// effect to `from` as SimulatorSession::setStation does, so that a later
// line is chosen against what the earlier ones left behind.
// A station `from` does not have yet is created by its first line, so it
// gets at least one.
void renderStationChanges(StationConfig from, const StationConfig& to, bool create, std::vector<std::string>& out)
{
    const std::size_t before = out.size();
    const std::string id = to.id();
    auto setRole = [&](const std::string& role) {
        out.push_back(fmt::format("set station {} role {}", id, ConfigurationRenderer::quoteArgument(role)));
        from.changeRole(role);
    };
    auto setOutput = [&](const std::string& output, const std::string& path) {
        if (pathOutput(output))
            out.push_back(fmt::format("set station {} output {} {}", id, output,
                                      ConfigurationRenderer::quoteArgument(absolutePath(path))));
        else
            out.push_back(fmt::format("set station {} output {}", id, output));
        from.changeOutput(output, path);
    };

    // Paper is a printer setting, but a printer turned display keeps it.
    if (to.printerPaper != from.printerPaper && !from.isPrinter()) setRole("printer");
    if (to.printerPaper != from.printerPaper) {
        out.push_back(fmt::format("set station {} paper {}", id, to.printerPaper));
        from.printerPaper = to.printerPaper;
    }
    if (to.role != from.role) setRole(to.role);

    // A printer takes a listener only while its output is tn5250.
    if (to.listenPort != from.listenPort || to.listenHost != from.listenHost) {
        if (from.isPrinter() && from.printerOutput != "tn5250") setOutput("tn5250", std::string());
        if (to.listenPort == 0 && to.listenHost == from.listenHost)
            out.push_back(fmt::format("set station {} listen off", id));
        else
            out.push_back(fmt::format("set station {} listen {}", id,
                                      ConfigurationRenderer::quoteArgument(to.listenHost + ":" +
                                                                           std::to_string(to.listenPort))));
        from.listenHost = to.listenHost;
        from.listenPort = to.listenPort;
    }
    if (from.isPrinter() &&
        (to.printerOutput != from.printerOutput || to.printerOutputPath != from.printerOutputPath))
        setOutput(to.printerOutput, to.printerOutputPath);

    if (to.deviceCode != from.deviceCode)
        out.push_back(fmt::format("set station {} device-code {}", id,
                                  ConfigurationRenderer::quoteArgument(to.deviceCode)));
    if (to.signOnAtIpl != from.signOnAtIpl)
        out.push_back(fmt::format("set station {} signon-at-ipl {}", id, onOff(to.signOnAtIpl)));
    if (to.access != from.access)
        out.push_back(fmt::format("set station {} access {}", id, configuration::stationAccessName(to.access)));
    if (create && out.size() == before)
        out.push_back(fmt::format("set station {} role {}", id, ConfigurationRenderer::quoteArgument(to.role)));
}

std::string unsavedStorageComment(int kb)
{
    return fmt::format("# main storage {}K is not a size any model takes; it is not saved", kb);
}

std::string unsavedCredentialComment(const std::string& line)
{
    return fmt::format("# {}: the router credential was typed at the prompt and is not saved", line);
}

// An empty station set is the default one: the IPL applies it.
std::vector<std::string> renderStations(const EmulatorConfig& c)
{
    std::vector<std::string> out;
    const std::vector<StationConfig> defaults = EmulatorConfig::defaultStations();
    const std::vector<StationConfig> stations = sorted(c);
    if (stations.empty() || stations == defaults) return out;
    // From a known start: a startup file begins with no stations at all,
    // an interactive session with the default ones.
    out.emplace_back("set station default");
    for (const StationConfig& d : defaults)
        if (c.findStation(d.port, d.address) == nullptr) out.push_back("remove station " + d.id());
    for (const StationConfig& s : stations) {
        StationConfig from;
        from.port = s.port;
        from.address = s.address;
        bool create = true;
        for (const StationConfig& d : defaults)
            if (d.port == s.port && d.address == s.address) {
                from = d;
                create = false;
            }
        renderStationChanges(from, s, create, out);
    }
    return out;
}

}  // namespace

// Only what differs from a fresh session's definition, in an order that
// replays: the model first (it installs a hosted model's host description,
// and storage is checked against it), the multiplex endpoint before the
// multiplex switch, `set line1 none` before the line definitions, and the
// stations after the machine.
std::vector<std::string> ConfigurationRenderer::renderCommands(const EmulatorConfig& c)
{
    const EmulatorConfig fresh;
    std::vector<std::string> w;
    auto line = [&](const std::string& s) { w.push_back(s); };

    // Only a model the operator chose is configuration; a detected one is
    // detected again from whatever media the next IPL finds, so the replay
    // runs with a fresh session's model.
    EmulatorConfig replayModel;
    replayModel.model = configuration::CspTypeTable::defaultModel(c.cspType);
    if (c.modelExplicit()) {
        line(fmt::format("set machine model {}", quoteArgument(c.model)));
        replayModel.model = c.model;
        replayModel.applyModelHostDefaults();
    }
    if (c.cspType != fresh.cspType) line(fmt::format("set machine csp-type {}", quoteArgument(c.cspType)));
    if (c.cspAttachments != fresh.cspAttachments)
        line(fmt::format("set machine csp-attachments {}", quoteArgument(c.cspAttachments)));
    if (c.mainStorageKb != 0) {
        if (configuration::ModelTable::isStorageSize(replayModel.model, c.mainStorageKb)) {
            line(fmt::format("set machine storage {}K", c.mainStorageKb));
        } else {
            // A size chosen with a model and kept through `set machine model
            // auto` (or chosen for a detected model): the default model does
            // not take it, so choose it with a model that does, then go back
            // to detection.  Only unhosted models take such sizes, and they
            // leave the host description alone.
            std::string carrier;
            if (configuration::ModelTable::isStorageSize(c.model, c.mainStorageKb)) carrier = c.model;
            for (const configuration::MachineModel& m : configuration::ModelTable::all())
                if (carrier.empty() && !m.hostedM36 && configuration::ModelTable::isStorageSize(m.name, c.mainStorageKb))
                    carrier = m.name;
            if (carrier.empty() || configuration::ModelTable::get(carrier).hostedM36) {
                line(unsavedStorageComment(c.mainStorageKb));
            } else {
                line(fmt::format("set machine model {}", quoteArgument(carrier)));
                line(fmt::format("set machine storage {}K", c.mainStorageKb));
                line("set machine model auto");
            }
        }
    }
    if (c.taskWorkAreaSectors != fresh.taskWorkAreaSectors)
        line(fmt::format("set machine task-work-area-sectors {}", c.taskWorkAreaSectors));
    // The host description follows a hosted model: compare against what
    // the model line above installs, not against a model-less session.
    if (c.hostModel != replayModel.hostModel)
        line(fmt::format("set machine host-model {}", quoteArgument(c.hostModel)));
    if (c.hostProcessorFeature != replayModel.hostProcessorFeature)
        line(fmt::format("set machine host-processor-feature {:04X}", c.hostProcessorFeature));
    if (c.hostProcessorModel != replayModel.hostProcessorModel)
        line(fmt::format("set machine host-processor-model {}", quoteArgument(c.hostProcessorModel)));
    if (c.iplType != fresh.iplType) line(fmt::format("set machine ipl-type {}", quoteArgument(c.iplType)));
    if (c.iplSourceName != fresh.iplSourceName)
        line(fmt::format("set machine ipl-source {}", quoteArgument(c.iplSourceName)));
    if (c.iplOption != fresh.iplOption) line(fmt::format("set machine ipl-option {:04X}", c.iplOption));
    if (c.listenerAutoSignOn != fresh.listenerAutoSignOn)
        line(fmt::format("set machine listener-auto-signon {}", onOff(c.listenerAutoSignOn)));
    if (c.consoleSignOnUseRouter != fresh.consoleSignOnUseRouter)
        line(fmt::format("set machine signon-use-router {}", onOff(c.consoleSignOnUseRouter)));
    if (c.consoleSignOnStatement != fresh.consoleSignOnStatement)
        line(fmt::format("set machine signon-statement {}", onOff(c.consoleSignOnStatement)));
    if (c.consoleSignOnRequest != fresh.consoleSignOnRequest)
        line(fmt::format("set machine signon-request {}", onOff(c.consoleSignOnRequest)));
    if (c.consoleSignOnRouterKey != fresh.consoleSignOnRouterKey)
        line(fmt::format("set machine signon-router-key {:X}", c.consoleSignOnRouterKey));
    if (c.wsInteractive != fresh.wsInteractive) line(fmt::format("set machine ws-interactive {}", onOff(c.wsInteractive)));

    // Set the endpoint before enabling the listener: the opposite order
    // transiently binds the default port.
    if (c.multiplexHost != fresh.multiplexHost || c.multiplexPort != fresh.multiplexPort)
        line(fmt::format("set terminal multiplex listen {}",
                         quoteArgument(c.multiplexHost + ":" + std::to_string(c.multiplexPort))));
    // Before the multiplexer's switch, which would otherwise open listeners
    // that this closes again.
    if (c.terminalGui) line(fmt::format("set terminal gui {}", onOff(*c.terminalGui)));
    if (c.stationMultiplex != fresh.stationMultiplex)
        line(fmt::format("set terminal multiplex {}", onOff(c.stationMultiplex)));
    for (int bus = 0; bus < EmulatorConfig::kTwinaxBuses; bus++)
        if (c.twx1Bus(bus))
            line(fmt::format("set terminal twx1 {} listen {}", bus,
                             quoteArgument(c.twx1[static_cast<std::size_t>(bus)].endpoint())));

    // A path is never a default, so an attached medium is always written.
    const std::string diskMode = fixedDiskMode(c);
    if (!c.volumePath.empty())
        line(fmt::format("attach disk0 {} {}", quoteArgument(absolutePath(c.volumePath)), diskMode));
    else if (diskMode != fixedDiskMode(fresh))
        line(fmt::format("set disk0 {}", diskMode));

    if (!c.diskettePath.empty())
        line(fmt::format("attach diskette0 {} {}", quoteArgument(absolutePath(c.diskettePath)),
                         c.disketteReadOnly ? "ro" : "rw"));
    else if (c.disketteReadOnly != fresh.disketteReadOnly)
        line(fmt::format("set diskette0 {}", c.disketteReadOnly ? "readonly" : "writable"));

    // No tape configuration and an empty writable drive are the same drive.
    if (c.tape && !c.tape->path.empty())
        line(fmt::format("attach tape0 {} {}", quoteArgument(absolutePath(c.tape->path)),
                         c.tape->readOnly ? "ro" : "rw"));
    else if (c.tape && c.tape->readOnly != configuration::TapeConfig().readOnly)
        line(fmt::format("set tape0 {}", c.tape->readOnly ? "readonly" : "writable"));

    // The machine has line 1 unless told otherwise, so a definition without
    // it says so first.
    const configuration::CommLineConfig defaultLine;
    if (c.findCommLine(configuration::CommLineConfig::kDefaultLine) == nullptr)
        line(fmt::format("set line{} none", configuration::CommLineConfig::kDefaultLine));
    for (const configuration::CommLineConfig& l : c.commLines)
        if (l.line != configuration::CommLineConfig::kDefaultLine || l.protocol != defaultLine.protocol)
            line(fmt::format("set line{} {}", l.line, quoteArgument(l.protocol)));

    if (!c.autoinstallCache.empty())
        line(fmt::format("set autoinstall cache {}", quoteArgument(absolutePath(c.autoinstallCache))));
    for (const auto& [model, path] : c.firmwarePaths)
        line(fmt::format("set firmware {} {}", model, path == "none" ? path : quoteArgument(absolutePath(path))));

    for (const std::string& s : renderStations(c)) line(s);

    // Communications lines.  A credential source (env:/file:) is a reference
    // and is saved; a credential typed at the prompt never is.  A line whose
    // snusnu link was switched off keeps its settings, so they are written
    // and the link is then switched off again.
    for (const configuration::CommLineConfig& l : c.commLines) {
        // Anything else in the source's place is a credential.
        const bool reference = configuration::CommLineConfig::isTokenReference(l.snusnuTokenSource);
        const bool settings = !l.snusnuUrl.empty() || !l.snusnuTokenSource.empty() || !l.snusnuCaFile.empty() ||
                              !l.snusnuLocalCp.empty() || !l.snusnuPartner.empty();
        if (!l.snusnu && !settings) continue;
        line(fmt::format("set {} snusnu {}", l.id(), l.snusnuUrl.empty() ? std::string("on")
                                                                        : quoteArgument(l.snusnuUrl)));
        if (reference)
            line(fmt::format("set {} snusnu-token {}", l.id(), quoteArgument(l.snusnuTokenSource)));
        else if (l.hasToken())
            line(unsavedCredentialComment(l.id()));
        if (!l.snusnuCaFile.empty())
            line(fmt::format("set {} snusnu-ca-file {}", l.id(), quoteArgument(absolutePath(l.snusnuCaFile))));
        if (!l.snusnuLocalCp.empty()) line(fmt::format("set {} snusnu-cp {}", l.id(), l.snusnuLocalCp));
        if (!l.snusnuPartner.empty()) line(fmt::format("set {} snusnu-partner {}", l.id(), l.snusnuPartner));
        if (!l.snusnu) line(fmt::format("set {} snusnu off", l.id()));
    }

    if (w.empty()) line(std::string(kAllDefaultsComment));
    return w;
}

std::string ConfigurationRenderer::renderReplay(const EmulatorConfig& c)
{
    std::string text;
    for (const std::string& command : renderCommands(c)) text += command + '\n';
    return text;
}

bool ConfigurationRenderer::isOwnComment(const std::string& line)
{
    if (line == kAllDefaultsComment) return true;
    for (int n = configuration::CommLineConfig::kFirstLine; n <= configuration::CommLineConfig::kLastLine; ++n)
        if (line == unsavedCredentialComment("line" + std::to_string(n))) return true;
    // The one number in the storage comment, put back into it.
    const std::size_t digit = line.find_first_of("0123456789");
    return digit != std::string::npos &&
           line == unsavedStorageComment(std::atoi(line.c_str() + digit));
}

std::string ConfigurationRenderer::quoteArgument(const std::string& value)
{
    for (char ch : value)
        if (ch == '\r' || ch == '\n' || ch == '\0')
            throw std::invalid_argument("configuration values cannot contain a newline or NUL character");
    bool quote = value.empty();
    for (char ch : value)
        if (std::isspace(static_cast<unsigned char>(ch)) || ch == ';' || ch == '\'' || ch == '"' || ch == '\\')
            quote = true;
    if (!quote) return value;
    std::string out = "\"";
    for (char ch : value) {
        if (ch == '\\') out += "\\\\";
        else if (ch == '"') out += "\\\"";
        else out.push_back(ch);
    }
    out += "\"";
    return out;
}

}  // namespace sim36::monitor
