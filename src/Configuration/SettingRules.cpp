#include "Configuration/SettingRules.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include "Configuration/IplSourceTable.h"
#include "Firmware/FirmwareTable.h"
#include "Host/PrinterPdf.h"
#include "Host/SnusnuProtocol.h"
#include "Monitor/CommandRegistry.h"

namespace sim36::configuration::settings {

using monitor::equalsIgnoreCase;

std::string joinChoices(const std::vector<std::string>& values, const std::string& last)
{
    std::string text;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i > 0) text += i + 1 == values.size() ? last : ", ";
        text += values[i];
    }
    return text;
}

const std::vector<PrinterOutput>& printerOutputs()
{
    static const std::vector<PrinterOutput> table = {
        {"tn5250", "", "a TN5250 printer client"},
        {"console", "", "text on the console"},
        {"file", "<path>", "one file with the raw data stream"},
        {"txtout", "<folder>", "a text file for each job"},
        {"pdfout", "<folder>", "a PDF file for each job"},
        {"tray", "<folder>", "every job kept, for viewing and printing"},
    };
    return table;
}

const PrinterOutput* findPrinterOutput(const std::string& name)
{
    for (const PrinterOutput& o : printerOutputs())
        if (name == o.name) return &o;
    return nullptr;
}

bool outputTakesPath(const std::string& name)
{
    const PrinterOutput* o = findPrinterOutput(name);
    return o != nullptr && o->takesPath();
}

std::vector<std::string> printerOutputNames()
{
    std::vector<std::string> names;
    for (const PrinterOutput& o : printerOutputs()) names.emplace_back(o.name);
    return names;
}

std::string pathOutputUsage()
{
    std::vector<std::string> names;
    for (const PrinterOutput& o : printerOutputs())
        if (o.takesPath()) names.emplace_back(o.name);
    return fmt::format("{}", fmt::join(names, "|"));
}

std::string printerOutputForms()
{
    std::vector<std::string> forms;
    for (const PrinterOutput& o : printerOutputs())
        forms.push_back(o.takesPath() ? fmt::format("{} {}", o.name, o.argument) : std::string(o.name));
    return joinChoices(forms);
}

const std::vector<std::string>& printerPapers()
{
    static const std::vector<std::string> table = {"green", "blue", "gray", "orange", "white"};
    return table;
}

bool isPrinterPaper(const std::string& paper)
{
    const std::vector<std::string>& papers = printerPapers();
    return std::find(papers.begin(), papers.end(), paper) != papers.end();
}

bool isStationRole(const std::string& role)
{
    const std::vector<std::string>& roles = StationConfig::roles();
    return std::any_of(roles.begin(), roles.end(), [&role](const std::string& r) { return equalsIgnoreCase(r, role); });
}

// The port bound is not cosmetic: the controller packs it as
// ((port & 7) << 4), so port 8 would alias onto port 0.
bool isStationId(int port, int address) { return port >= 0 && port <= 7 && address >= 0 && address <= 6; }

bool isEndpoint(const std::string& host, int port, int minPort)
{
    return !host.empty() && port >= minPort && port <= 65535;
}

bool parseEndpoint(const std::string& text, int minPort, std::string& host, int& port)
{
    const std::size_t colon = text.rfind(':');
    if (colon == std::string::npos) return false;
    const std::string digits = text.substr(colon + 1);
    if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) return false;
    // Anything too long to be a port saturates and is out of range.
    const long long n = std::min(std::strtoll(digits.c_str(), nullptr, 10), 65536LL);
    if (!isEndpoint(text.substr(0, colon), static_cast<int>(n), minPort)) return false;
    host = text.substr(0, colon);
    port = static_cast<int>(n);
    return true;
}

bool pdfFontMissing(std::string& searched) { return host::findPrinterFont(searched).empty(); }

std::string storageRefusal(const std::string& model, int kb)
{
    if (ModelTable::isStorageSize(model, kb)) return {};
    return fmt::format("model {} does not take {}K of main storage; it takes {}", model, kb,
                       ModelTable::storageSizesText(model));
}

std::string cspTypeRefusal(const std::string& type)
{
    return CspTypeTable::isKnown(type) ? std::string() : fmt::format("unknown CSP type '{}'", type);
}

std::string cspAttachmentsRefusal(const std::string& value)
{
    if (CspAttachmentTable::find(value) != nullptr) return {};
    return fmt::format("csp-attachments must be {}, not '{}'", joinChoices(CspAttachmentTable::known(), " or "), value);
}

std::string iplTypeRefusal(const std::string& type)
{
    std::string normalized;
    if (IplSourceTable::tryNormalizeType(type, normalized)) return {};
    return "IPL type must be attend/attended or unattend/unattended";
}

std::string iplSourceRefusal(const std::string& source)
{
    std::vector<std::string> quoted;
    for (const IplSourceTable::Choice& c : IplSourceTable::choices()) {
        if (equalsIgnoreCase(source, c.name)) return {};
        quoted.push_back(fmt::format("'{}'", c.name));
    }
    return "IPL source must be " + joinChoices(quoted);
}

std::string iplOptionRefusal(int option)
{
    return option >= 0 && option <= kMaxIplOption ? std::string() : "IPL option is four hex digits, 0000 to FFFF";
}

std::string stationIdRefusal(int port, int address)
{
    return isStationId(port, address) ? std::string()
                                      : "station needs port.address, with port 0-7 and address 0-6";
}

std::string stationRoleRefusal(const std::string& role)
{
    return isStationRole(role) ? std::string() : "station role is " + joinChoices(StationConfig::roles());
}

std::string stationAccessRefusal(const StationConfig& s, StationAccess access)
{
    if (access == StationAccess::Default) return {};
    if (s.isPrinter()) return "station " + s.id() + " is a printer; access is for displays";
    if (s.isConsole() && access == StationAccess::Listener)
        return "station " + s.id() + " is the console and has no listener; use gui, multiplex or default";
    return {};
}

std::string stationListenRefusal(const std::string& host, int port)
{
    return isEndpoint(host, port, 0) ? std::string() : "listen needs host:port or off";
}

std::string twx1ListenRefusal(const std::string& host, int port)
{
    return isEndpoint(host, port, 1) ? std::string() : "twx1: listen needs host:port";
}

std::string lineProtocolRefusal(const std::string& protocol)
{
    return CommLineConfig::isProtocol(protocol) ? std::string()
                                                : "line protocol must be 'sdlc', or 'none' to remove the line";
}

std::string tokenSourceRefusal(const std::string& source)
{
    // The value may be a credential put in the wrong place: it is not repeated.
    if (!CommLineConfig::isTokenReference(source)) return "snusnu-token must be env:NAME or file:PATH";
    if (source == "env:") return "snusnu-token env: needs a variable name";
    if (source == "file:") return "snusnu-token file: needs a path";
    return {};
}

std::string caFileRefusal(const std::string& path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) ? std::string() : fmt::format("CA file {} not found", path);
}

std::string snaNameRefusal(const std::string& key, const std::string& value, std::string& name)
{
    const bool nameAlone = key == "snusnu-cp";
    host::SnaName parsed;
    if (key == "snusnu-partner") {
        std::string word;
        for (char c : value) word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        if (word == CommLineConfig::kNoSnusnuPartner || word == "default") {
            name = word == "default" ? std::string() : word;
            return {};
        }
    }
    if (host::SnaName::parse(value, parsed)) {
        name = parsed.qualified();
        return {};
    }
    std::string upper;
    for (char c : value) upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    if (nameAlone && host::SnaName::validPart(upper)) {
        name = upper;   // joins the NETID the concentrator assigns to the token
        return {};
    }
    return key + (nameAlone ? " needs NETID.NAME or NAME" : " needs NETID.NAME") +
           ", each part 1-8 characters A-Z 0-9 @ # $";
}

std::string firmwareItemRefusal(const std::string& item)
{
    if (firmware::findFirmwareItem(item) != nullptr) return {};
    std::vector<std::string> names;
    for (const firmware::RosImage& i : firmware::rosImages()) names.push_back(i.item);
    return fmt::format("no firmware file is known for '{}'; the known ones are {}", item, joinChoices(names, ", "));
}

std::string firmwarePathRefusal(const std::string& item, const std::string& path)
{
    const firmware::RosImage* image = firmware::findFirmwareItem(item);
    // Only the panel program can be left out: the panel's functions are then
    // modelled.  A ROS cannot.
    if (image == nullptr || !equalsIgnoreCase(path, "none") || image->role == firmware::FirmwareRole::PanelProgram)
        return {};
    return fmt::format("the {} is required; 'none' is only for an optional file", firmware::firmwareNoun(*image));
}

}  // namespace sim36::configuration::settings
