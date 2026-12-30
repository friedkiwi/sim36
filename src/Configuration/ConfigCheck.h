// The check of a whole machine definition: every problem, each with the
// field it belongs to.
//
// EmulatorConfig::validate (the IPL and the INI reader) reports the first of
// checkDefinition().  A UI checks its draft with checkDraft(), which adds
// what the `set` commands refuse one value at a time.  The rules themselves
// are in SettingRules.h.
//
// To add a setting: put its rule in SettingRules, call it from its command,
// and report it here from the check of the object it belongs to
// (checkMachineSettings, checkStationSettings, ...).
#pragma once

#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"

namespace sim36::configuration {

// The name of a field, stable across versions: the page a UI shows it on,
// the object, and the setting as the commands spell it.
//
//   machine/machine/model, storage, csp-type, csp-attachments, ipl-type,
//                   ipl-source, ipl-option
//   machine/firmware/<item>
//   storage/disk0/path
//   stations/<port.address>/id, role, device-code, access, listen, output, paper
//   network/multiplex/listen
//   network/twx1-<bus>/listen
//   communications/line<n>/line, protocol, snusnu, snusnu-token,
//                   snusnu-ca-file, snusnu-cp, snusnu-partner
//   advanced/machine/task-work-area-sectors, host-processor-feature,
//                   signon-router-key
struct ConfigField {
    std::string page;
    std::string object;
    std::string field;

    std::string id() const { return page + "/" + object + "/" + field; }

    static ConfigField machine(const std::string& field) { return {"machine", "machine", field}; }
    static ConfigField advanced(const std::string& field) { return {"advanced", "machine", field}; }
    static ConfigField firmware(const std::string& item) { return {"machine", "firmware", item}; }
    static ConfigField disk(const std::string& field) { return {"storage", "disk0", field}; }
    static ConfigField station(const StationConfig& s, const std::string& field) { return {"stations", s.id(), field}; }
    static ConfigField multiplex() { return {"network", "multiplex", "listen"}; }
    static ConfigField twx1(int bus) { return {"network", "twx1-" + std::to_string(bus), "listen"}; }
    static ConfigField line(const CommLineConfig& l, const std::string& field) { return {"communications", l.id(), field}; }
};
inline bool operator==(const ConfigField& a, const ConfigField& b)
{
    return a.page == b.page && a.object == b.object && a.field == b.field;
}

struct ConfigProblem {
    ConfigField field;
    std::string message;
    // The definition can be kept as it is, as the commands allow; the IPL
    // refuses it.  Only a machine without a disk is like this.
    bool onlyStopsIpl = false;
};

// What stops an IPL, in the order validate() looks.
std::vector<ConfigProblem> checkDefinition(const EmulatorConfig& c);
// checkDefinition(), then what the `set` commands would have refused.
std::vector<ConfigProblem> checkDraft(const EmulatorConfig& c, bool guiTerminals = false);

}  // namespace sim36::configuration
