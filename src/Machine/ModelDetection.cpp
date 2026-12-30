#include "Machine/ModelDetection.h"

#include <algorithm>
#include <exception>
#include <fmt/format.h>

#include "Configuration/ModelTable.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"

namespace sim36::machine {

using configuration::ModelOrigin;
using configuration::ModelTable;
using processors::controlstorage::As36ControlStorageProcessor;
using processors::controlstorage::GuestLowStorage;

UdtIdentity identifyUnitDefinitionTable(const std::vector<uint8_t>& udt)
{
    UdtIdentity out;
    if (static_cast<int>(udt.size()) < GuestLowStorage::kUdtPersistedBytes) return out;
    if (udt[GuestLowStorage::kUdtDeviceId] != GuestLowStorage::kUdtSystemEntry) return out;
    out.identity = udt[GuestLowStorage::kUdtSystemCustomize1];
    const configuration::MachineModel* m = ModelTable::forSystemIdentity(out.identity);
    if (m == nullptr) return out;
    out.found = true;
    out.model = m->name;
    out.emulatorWritten = GuestLowStorage::isEmulatorUnitDefinitionTable(udt.data(), static_cast<int>(udt.size()));
    return out;
}

std::string modelForIplDisketteOwner(const std::string& owner)
{
    // A four-digit prefix is the program number (5727) or, on R4 media,
    // the feature number (6001); the product code follows it.
    std::string product = owner;
    if (product.size() >= 4 && std::all_of(product.begin(), product.begin() + 4,
                                           [](char c) { return c >= '0' && c <= '9'; }))
        product.erase(0, 4);
    if (product.rfind("SS1", 0) == 0) return "5360";
    if (product.rfind("SS6", 0) == 0) return "5364";
    return {};
}

namespace {

std::string trimmed(std::string s)
{
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// The table as the volume holds it: the primary copy, else the mirror, which
// an 8-inch generation leaves zero until the next IPL rewrites it.
UdtIdentity readVolumeTable(const std::string& path, int& sector)
{
    UdtIdentity none;
    if (path.empty()) return none;
    try {
        storage::DiskBackend disk(path, storage::VolumeMode::ReadOnly);
        for (int base : {As36ControlStorageProcessor::kUdtSector, As36ControlStorageProcessor::kUdtMirrorSector}) {
            if (base + As36ControlStorageProcessor::kUdtPersistedSectors > disk.sectorCount()) continue;
            std::vector<uint8_t> udt(static_cast<std::size_t>(GuestLowStorage::kUdtPersistedBytes));
            bool ok = true;
            for (int i = 0; ok && i < As36ControlStorageProcessor::kUdtPersistedSectors; i++)
                ok = disk.readSector(base + i, udt.data() + static_cast<std::ptrdiff_t>(i) *
                                                              storage::DiskBackend::kSectorBytes);
            if (!ok) continue;
            UdtIdentity id = identifyUnitDefinitionTable(udt);
            if (id.found) {
                sector = base;
                return id;
            }
        }
    } catch (const std::exception&) {
        // No evidence; the machine's own attach reports why.
    }
    return none;
}

// What the attached media say, or the CSP type's default model.
ModelDetection detectFromMedia(const configuration::EmulatorConfig& cfg)
{
    ModelDetection d;
    int sector = 0;
    const UdtIdentity table = readVolumeTable(cfg.volumePath, sector);
    if (table.found && !table.emulatorWritten) {
        d.model = table.model;
        d.origin = ModelOrigin::UnitDefinitionTable;
        d.evidence = fmt::format("system identity {:02X} in the table at sector {}", table.identity, sector);
        return d;
    }

    if (cfg.loadsFromDiskette() && !cfg.diskettePath.empty()) {
        std::string why;
        auto diskette = storage::DisketteBackend::open(cfg.diskettePath, true, why);
        if (diskette) {
            const std::string& owner = diskette->geometry().ownerId();
            std::string model = modelForIplDisketteOwner(owner);
            if (!model.empty()) {
                d.model = model;
                d.origin = ModelOrigin::IplDiskette;
                d.evidence = fmt::format("volume {} owner {}", trimmed(diskette->geometry().volumeId()), trimmed(owner));
                return d;
            }
        }
    }

    if (table.found) {
        d.model = table.model;
        d.origin = ModelOrigin::EmulatorTable;
        d.evidence = fmt::format("system identity {:02X} in the table at sector {}", table.identity, sector);
        return d;
    }

    d.model = configuration::CspTypeTable::defaultModel(cfg.cspType);
    d.origin = ModelOrigin::Default;
    d.evidence = "nothing attached identifies the machine";
    return d;
}

}  // namespace

ModelDetection detectMachineModel(const configuration::EmulatorConfig& cfg)
{
    ModelDetection d;
    if (cfg.modelExplicit()) {
        d.model = cfg.model;
        d.origin = ModelOrigin::Explicit;
        return d;
    }
    d = detectFromMedia(cfg);
    // The microcode CSP runs its own models only, whatever the media say.
    if (!configuration::CspTypeTable::supportsModel(cfg.cspType, d.model)) {
        d.evidence = fmt::format("the media say {}, which csp type {} does not run", d.model, cfg.cspType);
        d.model = configuration::CspTypeTable::defaultModel(cfg.cspType);
        d.origin = ModelOrigin::Default;
    }
    return d;
}

}  // namespace sim36::machine
