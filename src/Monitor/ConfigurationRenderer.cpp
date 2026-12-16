#include "Monitor/ConfigurationRenderer.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <stdexcept>

#include <fmt/format.h>

#include "Monitor/CommandRegistry.h"

namespace sim36::monitor {

using configuration::EmulatorConfig;
using configuration::StationConfig;

namespace {

const char* onOff(bool v) { return v ? "on" : "off"; }
std::string displayPath(const std::string& v) { return v.empty() ? "(none)" : v; }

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

    w += renderDevices(c);

    line("terminal:");
    line(fmt::format("  multiplex              {}", onOff(c.stationMultiplex)));
    line(fmt::format("  multiplex listen       {}:{}", c.multiplexHost, c.multiplexPort));
    line(fmt::format("  auto-signon            {}", onOff(c.listenerAutoSignOn)));

    line("stations:");
    std::vector<StationConfig> stations = sorted(c);
    if (stations.empty()) {
        line("  (none explicitly defined; the default topology is applied at IPL)");
        return w;
    }
    for (const StationConfig& s : stations) {
        std::string description = fmt::format("  {:<3} role={} device-code={}",
                                              s.id(), s.role, s.deviceCode);
        if (s.isPrinter()) {
            description += " output=";
            description += (s.printerOutput == "file" || s.printerOutput == "txtout" || s.printerOutput == "pdfout")
                ? s.printerOutput + " " + s.printerOutputPath : s.printerOutput;
            if (s.printerOutput == "pdfout") description += " paper=" + s.printerPaper;
        }
        // The multiplexer replaces only display listeners.  Printer TN5250
        // endpoints remain active and should still be reported.
        if (!s.isConsole() && s.listenPort != 0 && (s.isPrinter() || !c.stationMultiplex))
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
        line(fmt::format("    partner              {}",
                         l.snusnuPartner.empty() ? "(none: answer only)" : l.snusnuPartner));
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
        line("  chosen by              nothing yet: no model is set, so the next IPL detects it from the media");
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
    line("models:");
    for (const configuration::MachineModel& e : configuration::ModelTable::all()) {
        std::string aliases;
        for (const char* a : e.aliases) aliases += (aliases.empty() ? " (also " : ", ") + std::string(a);
        if (!aliases.empty()) aliases += ")";
        line(fmt::format("  {:<10} {:02X}  {}{}", e.name, e.systemIdentity, e.machineType, aliases));
    }
    return w;
}

std::string ConfigurationRenderer::renderReplay(const EmulatorConfig& c)
{
    std::string w;
    auto line = [&](const std::string& s) { w += s; w += '\n'; };
    // Only a model the operator chose is configuration; a detected one is
    // detected again from whatever media the next IPL finds.
    if (c.modelExplicit()) line(fmt::format("set machine model {}", quoteArgument(c.model)));
    line(fmt::format("set machine csp-type {}", quoteArgument(c.cspType)));
    if (c.mainStorageKb != 0) line(fmt::format("set machine storage {}K", c.mainStorageKb));
    line(fmt::format("set machine task-work-area-sectors {}", c.taskWorkAreaSectors));
    line(fmt::format("set machine host-model {}", quoteArgument(c.hostModel)));
    line(fmt::format("set machine host-processor-feature {:04X}", c.hostProcessorFeature));
    line(fmt::format("set machine host-processor-model {}", quoteArgument(c.hostProcessorModel)));
    line(fmt::format("set machine ipl-type {}", quoteArgument(c.iplType)));
    line(fmt::format("set machine ipl-source {}", quoteArgument(c.iplSourceName)));
    line(fmt::format("set machine listener-auto-signon {}", onOff(c.listenerAutoSignOn)));
    line(fmt::format("set machine signon-use-router {}", onOff(c.consoleSignOnUseRouter)));
    line(fmt::format("set machine signon-statement {}", onOff(c.consoleSignOnStatement)));
    line(fmt::format("set machine signon-request {}", onOff(c.consoleSignOnRequest)));
    line(fmt::format("set machine signon-router-key {:X}", c.consoleSignOnRouterKey));
    line(fmt::format("set machine ws-interactive {}", onOff(c.wsInteractive)));

    // Set the endpoint before enabling the listener: the opposite order
    // transiently binds the default port.
    line(fmt::format("set terminal multiplex listen {}",
                     quoteArgument(c.multiplexHost + ":" + std::to_string(c.multiplexPort))));
    line(fmt::format("set terminal multiplex {}", onOff(c.stationMultiplex)));

    const std::string diskMode = fixedDiskMode(c);
    if (!c.volumePath.empty())
        line(fmt::format("attach disk0 {} {}", quoteArgument(absolutePath(c.volumePath)), diskMode));
    else
        line(fmt::format("set disk0 {}", diskMode));

    if (!c.diskettePath.empty())
        line(fmt::format("attach diskette0 {} {}", quoteArgument(absolutePath(c.diskettePath)),
                         c.disketteReadOnly ? "ro" : "rw"));
    else
        line(fmt::format("set diskette0 {}", c.disketteReadOnly ? "readonly" : "writable"));

    if (c.tape) {
        if (!c.tape->path.empty())
            line(fmt::format("attach tape0 {} {}", quoteArgument(absolutePath(c.tape->path)),
                             c.tape->readOnly ? "ro" : "rw"));
        else
            line(fmt::format("set tape0 {}", c.tape->readOnly ? "readonly" : "writable"));
    }

    // The machine has line 1 unless told otherwise, so a definition without
    // it says so first.
    if (c.findCommLine(configuration::CommLineConfig::kDefaultLine) == nullptr)
        line(fmt::format("set line{} none", configuration::CommLineConfig::kDefaultLine));
    for (const configuration::CommLineConfig& l : c.commLines)
        line(fmt::format("set line{} {}", l.line, quoteArgument(l.protocol)));

    if (!c.autoinstallCache.empty())
        line(fmt::format("set autoinstall cache {}", quoteArgument(absolutePath(c.autoinstallCache))));

    for (const StationConfig& s : sorted(c)) {
        line(fmt::format("set station {} role {}", s.id(), quoteArgument(s.role)));
        if (!s.isPrinter())
            line(fmt::format("set station {} device-code {}", s.id(), quoteArgument(s.deviceCode)));
        line(fmt::format("set station {} signon-at-ipl {}", s.id(), onOff(s.signOnAtIpl)));
        if (s.isPrinter()) {
            if (s.printerOutput == "file" || s.printerOutput == "txtout" || s.printerOutput == "pdfout")
                line(fmt::format("set station {} output {} {}", s.id(), s.printerOutput,
                                 quoteArgument(absolutePath(s.printerOutputPath))));
            else
                line(fmt::format("set station {} output {}", s.id(), s.printerOutput));
            if (s.printerPaper != "green")
                line(fmt::format("set station {} paper {}", s.id(), s.printerPaper));
        }
        if (s.listenPort != 0)
            line(fmt::format("set station {} listen {}", s.id(),
                             quoteArgument(s.listenHost + ":" + std::to_string(s.listenPort))));
    }

    // Communications lines.  A credential source (env:/file:) is a reference
    // and is saved; a credential typed at the prompt never is.
    for (const configuration::CommLineConfig& l : c.commLines) {
        if (!l.snusnu) continue;
        line(fmt::format("set {} snusnu {}", l.id(), l.snusnuUrl.empty() ? std::string("on")
                                                                        : quoteArgument(l.snusnuUrl)));
        if (!l.snusnuTokenSource.empty())
            line(fmt::format("set {} snusnu-token {}", l.id(), quoteArgument(l.snusnuTokenSource)));
        else if (l.snusnuToken && !l.snusnuToken->empty())
            line(fmt::format("# {}: the router credential was typed at the prompt and is not saved", l.id()));
        if (!l.snusnuCaFile.empty())
            line(fmt::format("set {} snusnu-ca-file {}", l.id(), quoteArgument(absolutePath(l.snusnuCaFile))));
        if (!l.snusnuLocalCp.empty()) line(fmt::format("set {} snusnu-cp {}", l.id(), l.snusnuLocalCp));
        if (!l.snusnuPartner.empty()) line(fmt::format("set {} snusnu-partner {}", l.id(), l.snusnuPartner));
    }
    return w;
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
