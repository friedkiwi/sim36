#include "Configuration/ModelTable.h"

#include <fmt/format.h>

#include "Configuration/ConfigError.h"
#include "Monitor/CommandRegistry.h"
#include "Processors/Microcode/CspFamily.h"

namespace sim36::configuration {

namespace {

struct CspEntry {
    const char* name;
    CspKind kind;
    const char* variant;
    const char* defaultModel;
    const char* description;
};

// The machine types and the identity each presents to SSP.
//
// System identity (guest 0x0850 and 0x08BD, the UDT system entry's
// customize[0]).  Every value is read back out of SSP's own code:
//
//   R3 MSPID +3086..30CE   8E -> DSKT24 (5360), 8F -> DSKT02 (5362),
//                          anything else -> DSKT12 (5364).
//   R4 MSPID +41A8..41FA   8F -> DSKT01-03, 8D -> DSKT11/12, 8E keeps the
//                          module's assembled default DSKT21/22/24, anything
//                          else -> DSKT41-43.
//   R5.0/R5.1/5.1 MSPID    the same select at 7044B7..70450A: 8F -> DSKT01-03,
//                          8D -> DSKT11/12, 8C -> DSKT41/42/44,
//                          8B -> DSKT61/62, 8E or anything else keeps the
//                          assembled default DSKT21/22/24.  8E and 8C also set
//                          the same three option flags, so both are 5360s.
//   5.1 (5727-SS6) MSPID 156E and #MSNIP 1769 accept only 8D or 8B: that
//                          release is for the 5.25-inch 5363 and 5364.  89
//                          ends with SVC 22 MIC 00EF (SYS-0239 Invalid SSP).
//   7.5 tests 08BD against 89 (and 8A) to recognise an Advanced/36; #MSTWA
//                          issues its pre-A/36 control-storage call
//                          (transient 18) only when 08BD is not 89.
//   The A/36 machine object's power-on copies the 65-byte system
//                          entry from a constant template, so every
//                          Advanced/36, whatever its host, presents 89; a DUMP
//                          MAIN of a running machine reads 08BD = 89.
//
// 8A is tested by 5.1 (grouped with 8E/8D/8B) and by 7.5 (paired with 89),
// but no surviving medium or manual names its machine, so no model here
// presents it.
//
// Microcode selectors (MachineModel::microcodeSelectors): the attachment
// map the control storage IPL leaves at main storage 0E00, which SSP's
// functional-microcode link tests (R4 MSPID +43E5..43FC links a module only
// when 0E00[its directory selector] is FF).  Each value is the selector byte
// the microcode diskettes give the attachment's own modules:
//   0F      the work station and printer IOCH ($WS1), every machine;
//   41, 51  the 5360's 21ED disk IOCH ($FD3, $NUFL) and diskette IOS
//           ($NUIL); 40 and 50 are the 200 MB disk and the magazine
//           diskette, the 5360's other pair;
//   42      the 5362's disk IOCH ($FD3A).  A real 5362 links it only for
//           its 30 MB drive on B0 and links 43 ($FD3B, on A0) for a larger
//           drive; SIM/36's disk answers either way, so 42 stands for every
//           size but 60 MB, whose UDT record brings 43 in its place
//           (GuestLowStorage::DiskRecords);
//   44      the 5.25-inch machines' disk IOCH ($FD7, $NUPL1).
// With these and the identity byte (the selector of the identity's own
// modules, such as R2's 8F set) the link resolves every reference: R1
// DIAG24 and R3 DSKT24 with 0F 41 51, R2 and R3-R5 DSKT02/03 with 0F 42 8F,
// 5.1 DSKT12 and the 5363's DSKT61/62 with 0F 44.  The Stage 3 5360 has the
// 5360's attachments: R5 with the DIAG41-44 set (DSKT44) links with 0F 41 51.
// These sets come from the link tables and the runs; the $IPL code that
// fills the map is only partly decoded (docs/microcode.md).
// MSPID marks the work station controller bases (0E, 0A) itself, from 0850
// and 0849.
//
// Main storage.  The IPL tells SSP how much main storage there is in the
// size block at 0840: 0841..0842 and 0843..0844 hold the number of 2K pages
// (S/36 rightmost-byte fields 0842 and 0844), 0852 repeats it, and
// 0845..0846 is that count less 32, the pages of the user area.  SSP 5.1's
// CNFIGSSP proposes a configuration member's main storage size from
// 0841..0842: $CNWD3 +1ADE `MVC q=01 $31E5,$0842` takes the page count,
// and the loop at +1AE4..+1AF0 adds 2K per page into the zoned K value
// the "Specify main storage size in K-bytes" field shows.  An Advanced/36
// presents 0x1000 pages (8192K), a literal in the A/36 host's IPL code that a DUMP MAIN of a real
// Advanced/36 reads back; SSP 5.1's own validation accepts 0128-7168 on any
// model, so a 5364 shown 8192K had its own proposal refused.
//
// The sizes each System/36 type was sold with are SA21-9436-5 (System/36
// Functions Reference, June 1987) Figure 1-1 and page 1-29: 5360 128K
// standard, 256K-1024K, 2048K and 3072K-7168K in 1024K steps as features
// (7168K needs the 5360 Model D, which sizes its storage with the MCR rather
// than the CCR); 5362 128K standard, up to 2048K; 5364 1024K standard, 256K
// discontinued, nothing else.  The Advanced/36 models present only the
// 8192K its host's IPL code sets, whatever the host has.
//
// The 5363's sizes are UNKNOWN: no source found.  It postdates SA21-9436-5;
// its maintenance manual (SY31-9054-1), reference codes (SY31-9055-1) and
// problem determination guide (SC21-9684-0) name the main storage card but
// not its sizes; SSP 5.1 tests identity 8B only in #MSNIP's machine check
// and MSPID's microcode select, never beside the size block.  So the 5363
// keeps the 8192K every model presented before, and `set machine storage`
// takes any 2K-page multiple from 128K (the smallest System/36 main
// storage, SA21-9436-5 p. 1-29) to 8192K.
const std::vector<MachineModel>& models()
{
    static const std::vector<MachineModel> table = {
        {"advanced36", {}, "AS/400 Advanced/36 (M36)",
         "the Advanced/36 machine hosted by an AS/400; SIM/36's default",
         0x89, true,
         // 08E2 "150", 08E6/08E7 2270 and 0A88 "440": DUMP MAIN of a running
         // M36 on a 9401-150, matching the AS/400's own resource detail.
         "150", 0x2270, "440",
         8192, "none: the CSP is native code", "host diskette (9331)",
         "SSP 7.5; refused by SSP 5.1 (5727-SS6)"},
        {"9402-236", {"236"}, "AS/400 Advanced 36 9402 Model 236",
         "the 1994 Advanced/36 system unit, processor #2100",
         0x89, true,
         // SA21-9656-01 4.2: the Model 236 processor is #2100.  0A88 was
         // only measured on a 9401-150 host.
         "236", 0x2100, "440",
         8192, "none: the CSP is native code", "host diskette (9331)",
         "SSP 7.5; refused by SSP 5.1 (5727-SS6)"},
        {"9402-436", {"436"}, "AS/400 Advanced 36 9402 Model 436",
         "the 1995 Advanced/36 system unit, base processor #2102",
         0x89, true,
         // SA21-9656-01 4.2: base processor #2102, optional #2104/#2106.
         "436", 0x2102, "440",
         8192, "none: the CSP is native code", "host diskette (9331)",
         "SSP 7.5; refused by SSP 5.1 (5727-SS6)"},
        {"5360", {"5360-s1", "5360-s2", "5360-d"}, "IBM 5360 System Unit",
         "the original System/36 before Stage 3 (DIAG2x microcode line)",
         0x8E, false, "", 0, "",
         7168, "DSKT21, DSKT22, DSKT24 (DSKT24 at R3)", "8-inch",
         "8E: R3 MSPID asks for DSKT24; R4 and R5 MSPID keep the assembled DSKT21/22/24",
         {0x0F, 0x41, 0x51}},
        {"5360-s3", {}, "IBM 5360 System Unit, Stage 3",
         "the Stage 3 5360 processor (DIAG41-44 microcode line)",
         0x8C, false, "", 0, "",
         7168, "DSKT41, DSKT42, DSKT44 (R4: DSKT41-43)", "8-inch",
         "8C: R5 MSPID asks for DSKT41/42/44; R4 maps it to DSKT41-43; R3 predates it",
         {0x0F, 0x41, 0x51}},
        {"5362", {}, "IBM 5362 System Unit",
         "the deskside System/36",
         0x8F, false, "", 0, "",
         2048, "DSKT01, DSKT02, DSKT03", "8-inch",
         "8F: R3, R4 and R5 MSPID ask for the 5362 DSKT01-03 set",
         {0x0F, 0x42}},
        {"5363", {}, "IBM 5363 System Unit",
         "the 1987 deskside System/36 with 5.25-inch diskettes",
         0x8B, false, "", 0, "",
         8192, "DSKT61, DSKT62", "5.25-inch",
         "8B: 5.1 MSPID 156E accepts it; R5/5.1 MSPID ask for DSKT61/62",
         {0x0F, 0x44}},
        {"5364", {}, "IBM 5364 System Unit",
         "the PC-attached System/36 with 5.25-inch diskettes",
         0x8D, false, "", 0, "",
         1024, "DSKT11, DSKT12", "5.25-inch",
         "8D: 5.1 MSPID 156E accepts it; R3-R5.1 MSPID ask for DSKT11/12",
         {0x0F, 0x44}},
    };
    return table;
}

struct StorageEntry {
    const char* model;
    std::vector<int> sizesKb;   // empty: unknown, see ModelTable::kUnknownStorage*
};

// Indexed by canonical model name; the comment above models() cites them.
const std::vector<StorageEntry>& storageSizes()
{
    static const std::vector<StorageEntry> table = {
        {"advanced36", {8192}},
        {"9402-236", {8192}},
        {"9402-436", {8192}},
        {"5360", {128, 256, 384, 512, 768, 1024, 2048, 3072, 4096, 5120, 6144, 7168}},
        {"5360-s3", {128, 256, 384, 512, 768, 1024, 2048, 3072, 4096, 5120, 6144, 7168}},
        {"5362", {128, 256, 384, 512, 768, 1024, 2048}},
        {"5363", {}},   // unknown: no source found
        {"5364", {256, 1024}},
    };
    return table;
}

const std::vector<CspEntry>& cspTypes()
{
    static const std::vector<CspEntry> table = {
        {"advanced36", CspKind::Virtual, "virtual", "advanced36", "the Advanced/36 control processor"},
        // Runs IBM's own CSP microcode, starting with the model's IPL ROS,
        // on the models the microcode CSP's family switch carries.
        {"microcode", CspKind::Microcode, "microcode", "5362", "runs the model's own microcode"},
    };
    return table;
}

const CspEntry* findCspEntry(const std::string& type)
{
    for (const CspEntry& e : cspTypes())
        if (monitor::equalsIgnoreCase(type, e.name)) return &e;
    return nullptr;
}

const CspEntry& getCsp(const std::string& type)
{
    const CspEntry* e = findCspEntry(type);
    if (e != nullptr) return *e;
    std::string names;
    for (const CspEntry& c : cspTypes()) {
        if (!names.empty()) names += ", ";
        names += c.name;
    }
    throw ConfigError("csp_type", 0, fmt::format("unknown CSP type '{}'; known types are {}", type, names));
}

}  // namespace

const char* cspKindName(CspKind kind) { return kind == CspKind::Virtual ? "virtual" : "microcode"; }

int backingStorageBytes(CspKind kind, int installedBytes)
{
    switch (kind) {
    case CspKind::Virtual:
        // A real Advanced/36 dump is 16 MB even though SSP exposes 8 MB of
        // main storage.  The extra backing is the host's CSP address space
        // and translated-page store, not installed storage.
        return 16 * 1024 * 1024;
    case CspKind::Microcode:
        // No host CSP address space sits behind main storage: it is backed
        // exactly as installed.
        break;
    }
    return installedBytes;
}

const std::vector<MachineModel>& ModelTable::all() { return models(); }

const MachineModel* ModelTable::find(const std::string& model)
{
    for (const MachineModel& e : models()) {
        if (monitor::equalsIgnoreCase(model, e.name)) return &e;
        for (const char* alias : e.aliases)
            if (monitor::equalsIgnoreCase(model, alias)) return &e;
    }
    return nullptr;
}

const MachineModel& ModelTable::get(const std::string& model)
{
    const MachineModel* e = find(model);
    if (e != nullptr) return *e;
    std::string names;
    for (const MachineModel& m : models()) {
        if (!names.empty()) names += ", ";
        names += m.name;
    }
    throw ConfigError("model", 0, fmt::format("unknown model '{}'; known models are {}", model, names));
}

bool ModelTable::isKnown(const std::string& model) { return find(model) != nullptr; }

std::vector<std::string> ModelTable::known()
{
    std::vector<std::string> names;
    for (const MachineModel& e : models()) names.emplace_back(e.name);
    return names;
}

std::string ModelTable::canonicalName(const std::string& model) { return get(model).name; }
int ModelTable::maxStorageKb(const std::string& model) { return get(model).maxStorageKb; }

const std::vector<int>& ModelTable::storageSizesKb(const std::string& model)
{
    const std::string name = canonicalName(model);
    for (const StorageEntry& e : storageSizes())
        if (name == e.model) return e.sizesKb;
    throw ConfigError("model", 0, fmt::format("model '{}' has no main storage sizes", name));
}

bool ModelTable::storageSizesKnown(const std::string& model) { return !storageSizesKb(model).empty(); }

bool ModelTable::isStorageSize(const std::string& model, int kb)
{
    if (!storageSizesKnown(model))
        return kb % kUnknownStorageStepKb == 0 && kb >= kUnknownStorageMinKb && kb <= kUnknownStorageMaxKb;
    for (int size : storageSizesKb(model))
        if (size == kb) return true;
    return false;
}

std::string ModelTable::storageSizesText(const std::string& model)
{
    if (!storageSizesKnown(model))
        return fmt::format("any multiple of {}K from {}K to {}K",
                           kUnknownStorageStepKb, kUnknownStorageMinKb, kUnknownStorageMaxKb);
    const std::vector<int>& sizes = storageSizesKb(model);
    std::string text;
    for (std::size_t i = 0; i < sizes.size(); i++) {
        if (i > 0) text += i + 1 == sizes.size() ? " or " : ", ";
        text += fmt::format("{}K", sizes[i]);
    }
    return text;
}

uint8_t ModelTable::systemCustomize1(const std::string& model) { return get(model).systemIdentity; }
const MachineModel* ModelTable::forSystemIdentity(uint8_t identity)
{
    for (const auto& m : all())
        if (m.systemIdentity == identity) return &m;
    return nullptr;
}

std::string ModelTable::noteFor(const std::string& model) { return get(model).note; }

// The machines whose SSP drives its communications lines with the MLCA form
// of SVC 44 (the IOB eye, +07 protocol, +0A/+0B command and modifier).
//   5360, 5362: the MLCA itself; its CSP-side interface ($MLIN, $MEIN) is on
//     the 5360's DIAG2x/DIAG4x microcode and the 5362's DSKT02.
//   5363, 5364: SSP 5.1 (5727-SS6) carries the same line modules (#SDIT,
//     #SDLC, #SDRI, #SDAT) as 5727-SS1 R5.1, byte for byte but for the SVC
//     opcode (FC for F4), so it builds and issues the same IOBs.  Their
//     adapter code is x86 on the 5364's console PC or the 5363's IOP ($MDIN,
//     $MBIN and @MEPS on DSKT12/DSKT62), but @MEPS dispatches on the same
//     +0A/+0B commands as the 5360's MLCA.  Below SVC 44 the adapter does
//     not matter, so the same model answers.
bool ModelTable::hasMlca(const std::string& model)
{
    const MachineModel* m = find(model);
    if (m == nullptr) return false;
    const std::string name = m->name;
    return name == "5360" || name == "5360-s3" || name == "5362" || name == "5363" || name == "5364";
}

bool CspTypeTable::isKnown(const std::string& type) { return findCspEntry(type) != nullptr; }

std::vector<std::string> CspTypeTable::known()
{
    std::vector<std::string> names;
    for (const CspEntry& e : cspTypes()) names.emplace_back(e.name);
    return names;
}

CspKind CspTypeTable::kindOf(const std::string& type) { return getCsp(type).kind; }
std::string CspTypeTable::variantOf(const std::string& type) { return getCsp(type).variant; }
std::string CspTypeTable::defaultModel(const std::string& type) { return getCsp(type).defaultModel; }
std::string CspTypeTable::describe(const std::string& type) { return getCsp(type).description; }

const std::vector<CspAttachments>& CspAttachmentTable::all()
{
    static const std::vector<CspAttachments> table = {
        {"default", "the model's standard attachments", true, false},
        {"slca-e", "the standard attachments and the communications line card", true, true},
        {"none", "nothing", false, false},
    };
    return table;
}

const CspAttachments* CspAttachmentTable::find(const std::string& name)
{
    for (const CspAttachments& a : all())
        if (monitor::equalsIgnoreCase(name, a.name)) return &a;
    return nullptr;
}

std::vector<std::string> CspAttachmentTable::known()
{
    std::vector<std::string> names;
    for (const CspAttachments& a : all()) names.emplace_back(a.name);
    return names;
}

// The virtual CSP implements the architected contract, which is the same on
// every machine type; only the identity it presents differs.  The microcode
// CSP runs one model's own microcode, so it supports the models its family
// switch knows.
bool CspTypeTable::supportsModel(const std::string& type, const std::string& model)
{
    if (!ModelTable::isKnown(model)) return false;
    const CspEntry* e = findCspEntry(type);
    if (e == nullptr) return false;
    switch (e->kind) {
    case CspKind::Virtual: return true;
    case CspKind::Microcode: return processors::microcode::CspFamily::supportsModel(ModelTable::canonicalName(model));
    }
    return false;
}

}  // namespace sim36::configuration
