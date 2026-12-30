// Machine identity and control-storage processor implementation are separate
// choices.  A virtual CSP may expose a physical model's SSP-visible identity
// even though that pairing could not exist as IBM hardware.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sim36::configuration {

// How a control storage processor is provided for a model.
enum class CspKind {
    Virtual,     // the architected contract in native code; still a CSP
    Microcode,   // interprets real CSP microcode for the model and its stage
};

const char* cspKindName(CspKind kind);   // "virtual" / "microcode"

// How many bytes of host backing a machine whose control processor is of
// this kind sets up behind `installedBytes` of main storage.
int backingStorageBytes(CspKind kind, int installedBytes);

// One System/36 machine as the guest sees it.  Every field that reaches
// guest storage is listed with the low-storage bytes it fills; the rest
// describe the machine for the operator.  ModelTable.cpp cites the evidence
// for each value.
struct MachineModel {
    const char* name;               // canonical name, what `save config` writes
    std::vector<const char*> aliases;
    const char* machineType;        // the IBM machine type and model
    const char* description;

    // The unit definition table system entry's customize[0].  The IPL copies
    // it to guest 0x0850 and 0x08BD; SSP reads both to tell the machine
    // types apart.
    uint8_t systemIdentity;

    // Guest 0x08E0 bit 0x80: set by the A/36 host's IPL code when the A/36 machine object does
    // not have the System/36 personality, i.e. on an Advanced/36 (an M36
    // hosted by an AS/400).
    bool hostedM36;

    // The host processor description at 0x08E2..0x08E7 and 0x0A88..0x0A8A.
    // Written only for a hosted machine; these are the defaults that
    // `set machine model` installs, which the host-* settings then override.
    const char* hostModel;
    int hostProcessorFeature;
    const char* hostProcessorModel;

    // The largest main storage the machine type was sold with, in K.  It is
    // also the default: an unset `set machine storage` presents it.
    int maxStorageKb;
    const char* microcodeVolumes;   // what SSP asks for at "Load functional microcode? Y"
    const char* diskette;           // the diskette drive the machine type has
    const char* note;

    // The selectors the control storage IPL marks FF in the attachment map
    // at main storage 0x0E00, besides the identity byte, so that SSP's
    // functional-microcode link selects this machine's attachment modules
    // (ModelTable.cpp gives the evidence).  Empty for the Advanced/36, whose
    // host code has no control storage microcode and whose SSP 7.5 loads #SVQLK
    // at 0x0E00.
    std::vector<uint8_t> microcodeSelectors = {};
};

class ModelTable {
public:
    static const std::vector<MachineModel>& all();
    static const MachineModel* find(const std::string& name);   // name or alias
    static const MachineModel& get(const std::string& name);    // throws ConfigError
    static bool isKnown(const std::string& model);
    static std::vector<std::string> known();                     // canonical names
    static std::string canonicalName(const std::string& model);
    static int maxStorageKb(const std::string& model);
    // The main storage sizes, in K, the machine type was sold with, in
    // ascending order; the last is maxStorageKb.  ModelTable.cpp cites them.
    // Empty for a model whose sizes are unknown (the 5363): it accepts any
    // 2K-page multiple from 128K to 8192K.
    static const std::vector<int>& storageSizesKb(const std::string& model);
    static bool storageSizesKnown(const std::string& model);
    // What a model with unknown sizes accepts: any multiple of the step.
    static constexpr int kUnknownStorageMinKb = 128;
    static constexpr int kUnknownStorageMaxKb = 8192;
    static constexpr int kUnknownStorageStepKb = 2;
    static bool isStorageSize(const std::string& model, int kb);
    // "128K, 256K or 512K", for messages.
    static std::string storageSizesText(const std::string& model);
    static uint8_t systemCustomize1(const std::string& model);
    static std::string noteFor(const std::string& model);
    // Whether the model's communications lines are on a multiline
    // communications adapter (MLCA) that SSP drives with adapter commands:
    // the 5360 (every stage) and the 5362.  The 5363 and 5364 attach theirs
    // through an adapter of another kind, and the Advanced/36 through a
    // communications IOP under the A/36 host.  False for an unknown name.
    static bool hasMlca(const std::string& model);
    // The first model, in table order, that presents this system identity;
    // null for a byte no model presents (8A, 00).
    static const MachineModel* forSystemIdentity(uint8_t identity);
};

class CspTypeTable {
public:
    static bool isKnown(const std::string& type);
    static std::vector<std::string> known();
    static CspKind kindOf(const std::string& type);
    static std::string variantOf(const std::string& type);
    static std::string describe(const std::string& type);
    static bool supportsModel(const std::string& type, const std::string& model);
    // The model a machine with this CSP has when nothing chose one.
    static std::string defaultModel(const std::string& type);
};

// What is on the microcode CSP's channel (`set machine csp-attachments`).
struct CspAttachments {
    const char* name;
    const char* description;
    bool standard;   // the model's standard attachments
    bool lineCard;   // the communications line card
};

class CspAttachmentTable {
public:
    static const std::vector<CspAttachments>& all();
    static const CspAttachments* find(const std::string& name);   // any case
    static std::vector<std::string> known();
};

}  // namespace sim36::configuration
