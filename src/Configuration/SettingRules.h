// The values a setting takes and the rules for them, one place for each.
//
// The monitor's `set` commands, the check of a whole definition
// (ConfigCheck.h), tab completion and the choices a UI offers
// (ConfigChoices.h) all read these.  A new choice is a new row in its table;
// a new rule is a function here, called from the command and from
// checkDraft().
//
// The ...Refusal functions return why a value is refused, in words that can
// follow the name of the object, or an empty string when it is taken.
#pragma once

#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"

namespace sim36::configuration::settings {

// "a, b, or c": the values with `last` before the final one.
std::string joinChoices(const std::vector<std::string>& values, const std::string& last = ", or ");

// Where a printer's output goes (`set station <id> output`).
struct PrinterOutput {
    const char* name;
    const char* argument;      // "<path>" or "<folder>"; empty when it takes none
    const char* description;

    bool takesPath() const { return argument[0] != '\0'; }
};
const std::vector<PrinterOutput>& printerOutputs();
const PrinterOutput* findPrinterOutput(const std::string& name);   // nullptr when unknown
bool outputTakesPath(const std::string& name);
std::vector<std::string> printerOutputNames();
// "file|txtout|pdfout|tray", the outputs that take a path, for a usage line.
std::string pathOutputUsage();
// "tn5250, console, file <path>, ...", as the command describes them.
std::string printerOutputForms();

const std::vector<std::string>& printerPapers();
bool isPrinterPaper(const std::string& paper);

bool isStationRole(const std::string& role);
// Both halves of a station's id are three bits, and address 7 is not used.
bool isStationId(int port, int address);

// A TCP endpoint.  `minPort` is 0 where port 0 means "off", else 1.
bool isEndpoint(const std::string& host, int port, int minPort);
// "host:port", split at the last colon.  False, and nothing stored, when it
// is not an endpoint.
bool parseEndpoint(const std::string& text, int minPort, std::string& host, int& port);

// The font every PDF needs; when it is missing, `searched` says where it was
// looked for.
bool pdfFontMissing(std::string& searched);

// Largest values of the numeric settings, from the guest fields they fill.
constexpr int kMaxTaskWorkAreaSectors = 0xFFFF;
constexpr int kMaxHostProcessorFeature = 0xFFFF;
constexpr int kMaxSignOnRouterKey = 0xFFFFFF;
constexpr int kMaxIplOption = 0xFFFF;

std::string storageRefusal(const std::string& model, int kb);
std::string cspTypeRefusal(const std::string& type);
std::string cspAttachmentsRefusal(const std::string& value);
std::string iplTypeRefusal(const std::string& type);
std::string iplSourceRefusal(const std::string& source);
std::string iplOptionRefusal(int option);
std::string stationIdRefusal(int port, int address);
std::string stationAccessRefusal(const StationConfig& s, StationAccess access);
std::string stationRoleRefusal(const std::string& role);
// The words for text that is no endpoint, too.
std::string stationListenRefusal(const std::string& host, int port);
std::string twx1ListenRefusal(const std::string& host, int port);
std::string lineProtocolRefusal(const std::string& protocol);
std::string tokenSourceRefusal(const std::string& source);
std::string caFileRefusal(const std::string& path);
// `key` is snusnu-cp, which also takes a NAME alone, or snusnu-partner,
// which also takes `none` (answer only) and `default` (kept as empty text).
// `name` gets the text the setting keeps, a name in upper case.
std::string snaNameRefusal(const std::string& key, const std::string& value, std::string& name);
std::string firmwareItemRefusal(const std::string& item);
// `path` is a file, or "none" for a file the machine can do without.
std::string firmwarePathRefusal(const std::string& item, const std::string& path);

}  // namespace sim36::configuration::settings
