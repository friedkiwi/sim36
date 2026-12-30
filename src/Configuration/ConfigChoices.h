// What a UI offers for each setting, read from the core's own tables, so a
// value offered is a value the commands and the IPL take.
#pragma once

#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"

namespace sim36::configuration::choices {

struct Choice {
    std::string value;         // as the setting stores it
    std::string description;   // empty when there is none
};

// Main storage of a model.  A model whose sizes are known has them in
// `sizesKb`; for another that list is empty and any multiple of `stepKb`
// from `minKb` to `maxKb` is taken.  0 in the definition is `defaultKb`.
struct StorageChoices {
    int defaultKb = 0;
    std::vector<int> sizesKb;
    int minKb = 0;
    int maxKb = 0;
    int stepKb = 0;
};

// A blank diskette `create diskette0 <file> <type> <sector-bytes>` can make.
struct BlankDiskette {
    std::string type;
    int sectorBytes = 0;
    std::string description;
    std::string size;   // in K
};

std::vector<Choice> models();
StorageChoices storage(const std::string& model);   // throws ConfigError for an unknown model
std::vector<Choice> cspTypes(const std::string& model);
// For a draft: every type while its model is not chosen, since
// EmulatorConfig::selectCspType then brings the type's own model.
std::vector<Choice> cspTypes(const EmulatorConfig& draft);
// Empty when the CSP type has no channel to attach anything to, or does not
// support the model.
std::vector<Choice> cspAttachments(const std::string& cspType, const std::string& model);
std::vector<Choice> iplSources();
std::vector<Choice> iplTypes();
// The roles a station at this id can have: 0.0 is never a printer.
std::vector<Choice> stationRoles(int port, int address);
// The codes a station can have.  For a printer that is only PB, whatever
// SSP's own table lists (devices::DeviceCodes::list).  DBCS displays are
// taken by the commands but not offered: the terminals have no DBCS.
std::vector<Choice> deviceCodes(bool printer);
// `takesPath` for a value: settings::outputTakesPath.
std::vector<Choice> printerOutputs();
std::vector<Choice> printerPapers();
std::vector<Choice> blankDisks();   // "200M", as `create disk0` takes it
std::vector<BlankDiskette> blankDiskettes();   // each type's default first

}  // namespace sim36::configuration::choices
