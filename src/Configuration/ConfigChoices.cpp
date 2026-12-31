#include "Configuration/ConfigChoices.h"

#include <fmt/format.h>

#include "Configuration/IplSourceTable.h"
#include "Configuration/ModelTable.h"
#include "Configuration/SettingRules.h"
#include "Devices/DeviceCodes.h"
#include "Storage/BlankMedia.h"
#include "Storage/DisketteBackend.h"

namespace sim36::configuration::choices {

std::vector<Choice> models()
{
    std::vector<Choice> out;
    for (const MachineModel& m : ModelTable::all()) out.push_back({m.name, m.machineType});
    return out;
}

StorageChoices storage(const std::string& model)
{
    StorageChoices s;
    s.defaultKb = ModelTable::maxStorageKb(model);
    s.sizesKb = ModelTable::storageSizesKb(model);
    if (s.sizesKb.empty()) {
        s.minKb = ModelTable::kUnknownStorageMinKb;
        s.maxKb = ModelTable::kUnknownStorageMaxKb;
        s.stepKb = ModelTable::kUnknownStorageStepKb;
    }
    return s;
}

std::vector<Choice> cspTypes(const std::string& model)
{
    std::vector<Choice> out;
    for (const std::string& type : CspTypeTable::known())
        if (CspTypeTable::supportsModel(type, model)) out.push_back({type, CspTypeTable::describe(type)});
    return out;
}

std::vector<Choice> cspTypes(const EmulatorConfig& draft)
{
    if (draft.modelExplicit()) return cspTypes(draft.model);
    std::vector<Choice> out;
    for (const std::string& type : CspTypeTable::known()) out.push_back({type, CspTypeTable::describe(type)});
    return out;
}

std::vector<Choice> cspAttachments(const std::string& cspType, const std::string& model)
{
    std::vector<Choice> out;
    if (!CspTypeTable::supportsModel(cspType, model) || CspTypeTable::kindOf(cspType) != CspKind::Microcode) return out;
    for (const CspAttachments& a : CspAttachmentTable::all()) out.push_back({a.name, a.description});
    return out;
}

std::vector<Choice> iplSources()
{
    std::vector<Choice> out;
    for (const IplSourceTable::Choice& c : IplSourceTable::choices()) out.push_back({c.name, c.description});
    return out;
}

std::vector<Choice> iplTypes()
{
    std::vector<Choice> out;
    for (const IplSourceTable::Choice& c : IplSourceTable::types()) out.push_back({c.name, c.description});
    return out;
}

std::vector<Choice> stationRoles(int port, int address)
{
    StationConfig s;
    s.port = port;
    s.address = address;
    std::vector<Choice> out;
    for (const std::string& role : StationConfig::roles()) {
        s.role = role;
        // The console is the station at 0.0 and only that one.
        if (s.isConsole() ? s.isPrinter() : role == "console") continue;
        out.push_back({role, {}});
    }
    return out;
}

std::vector<Choice> deviceCodes(bool printer)
{
    std::vector<Choice> out;
    for (const devices::DeviceCodes::Named& c : devices::DeviceCodes::list(printer))
        if (printer ? devices::DeviceCodes::isPrinterRoleCode(c.code) : !devices::DeviceCodes::isDbcsDisplay(c.code))
            out.push_back({c.code, c.description});
    return out;
}

std::vector<Choice> printerOutputs()
{
    std::vector<Choice> out;
    for (const settings::PrinterOutput& o : settings::printerOutputs()) out.push_back({o.name, o.description});
    return out;
}

std::vector<Choice> printerPapers()
{
    std::vector<Choice> out;
    for (const std::string& paper : settings::printerPapers()) out.push_back({paper, {}});
    return out;
}

std::vector<Choice> blankDisks()
{
    std::vector<Choice> out;
    for (const std::string& size : sim36::storage::BlankMedia::diskSizes()) out.push_back({size, {}});
    return out;
}

std::vector<BlankDiskette> blankDiskettes()
{
    std::vector<BlankDiskette> out;
    for (const sim36::storage::BlankMedia::DisketteFormat& f : sim36::storage::BlankMedia::disketteFormats())
        out.push_back({f.typeName(), f.dataSectorBytes,
                       fmt::format("{}-inch, {}, {}-byte sectors", f.eightInch ? "8" : "5.25",
                                   f.diskette1 ? "one-sided" : "two-sided", f.dataSectorBytes),
                       sim36::storage::DisketteBackend::sizeText(f.totalBytes())});
    return out;
}

}  // namespace sim36::configuration::choices
