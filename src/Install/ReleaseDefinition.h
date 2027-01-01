// The releases `autoinstall` can install, as data compiled into the binary.
//
// One ReleaseDefinition per release says everything the installer needs:
// what it is, which machine it wants, where its media come from (each file
// pinned by SHA-256 and size), which archive member is which volume, the
// operator steps of the installation, and how to tell it worked.  The step
// engine (InstallEngine) executes the steps; nothing here is code.
//
// The definitions hold only public facts: bitsavers URLs, hashes, volume
// keys and the short prompt and message texts the steps wait for.  No IBM
// software is part of SIM/36; the media are fetched from bitsavers when the
// operator asks for an installation.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace sim36::install {

enum class ReleaseStatus {
    Works,     // the definition reaches its success check on SIM/36 today
    Blocked,   // not proven, `blockedBy` says why: not listed, and only `--force` installs it
};

// One file fetched from the network.
struct MediaFile {
    std::string name;     // the file's name in the cache (the URL's last component)
    std::string url;
    std::string sha256;   // 64 lower-case hex digits
    long long bytes = 0;
};

// One diskette of the installation.
struct VolumeSource {
    // What SSP asks for: a volume sequence number as the "Insert diskette:
    // NN of MM" prompt prints it ("02"; compared as a number), or a volume
    // label ("DSKT12") for a microcode or other labelled request.
    std::string key;
    std::string file;      // MediaFile::name
    // The ImageDisk member inside a ZIP file; empty when `file` is the .IMD
    // itself.
    std::string member;
    // Empty: unreadable or data-error sectors stop the installation.  Else
    // the reason they are accepted (zero-filled / kept as read) for this
    // volume, shown to the operator.
    std::string allowBadReason;
};

enum class StepKind {
    WaitScreen,      // wait until W1 shows `text` (visible text), steady
    WaitStopped,     // wait until the guest stops the machine by itself
    Send,            // press `text` (Enter, PF1..PF24, Clear, Help, RollUp, RollDown, SysReq, Attn)
    Answer,          // type `value` into the first input field after the label `text`
    TypeAtCursor,    // type `text` into the input field under the cursor
    InsertVolume,    // insert the volume whose key is `text`
    EjectDiskette,   // remove the diskette
    IplFromDisk,     // reset the machine and IPL from the fixed disk
    // On each CNFIGSSP programming-support panel, type '+' after every item
    // of every licensed program the definition installs, then press Enter;
    // done when W1 shows `text` (the configuration member menu).
    SelectPrograms,
    // In console mode: read the console's message log until W1 shows `text`,
    // with an Enter whenever the message-waiting light is on.
    ReadMessages,
    PowerOff,        // stop the machine, as the operator powers it off after STOP SYSTEM
    // Microcode CSP only: press Load on the control panel, with function
    // `text` ("1" IPL, "2" Reload, "3" IPL diagnostic diskette) and data
    // `value` (four hex digits).  The machine is reset in place and IPLs.
    // The step does not touch the drive: an InsertVolume or EjectDiskette
    // before it does.  It ends when the machine runs again; it does not wait
    // for a screen.
    PanelLoad,
    // Microcode CSP only: wait until the system reference code `text` (four
    // upper-case hex digits) has stayed up for the engine's verdict time,
    // whether the machine runs or is stopped.  A machine stopped with
    // another code fails at once, as does the timeout.
    WaitSrc,
};

struct Step {
    StepKind kind = StepKind::WaitScreen;
    std::string text;
    std::string value;
    int timeoutSeconds = 0;   // WaitScreen / WaitStopped / WaitSrc / ReadMessages
    std::string what;         // the progress line; empty for none
};

// A key the engine presses whenever W1 shows `when`, whatever step is
// running (e.g. Enter on a date warning).
struct Responder {
    Responder(std::string w, std::string k, std::string t = "", bool latest = false)
        : when(std::move(w)), key(std::move(k)), type(std::move(t)), onlyLatest(latest) {}
    std::string when;
    std::string key;
    std::string type;   // typed into the field under the cursor first ("1" = retry); empty for none
    // A question a procedure writes into the rolling Input-Output display:
    // answered only while it is the last line written, because the answered
    // line stays on the screen as later output rolls it up.
    bool onlyLatest = false;
};

// A licensed program, optional part of SSP or SSP feature that the
// installation adds after the base SSP, through CNFIGSSP.
// Known damage on a diskette the release cannot do without, and the one
// symptom it causes.  When no other bitsavers copy of the volume exists, the
// installation goes past exactly that symptom (message and text both on W1)
// and says so in its summary; any other message still stops it.
struct KnownDamage {
    std::string volume;    // VolumeSource::key of the damaged diskette
    std::string message;   // the SYS-nnnn it causes
    std::string text;      // text on W1 that identifies the symptom
    std::string consequence;
};

struct LicensedProgram {
    std::string name;                 // "Utilities: DFU, WSU, SEU, SDA (5727-UT6)"
    // The CNFIGSSP item texts to mark with '+' ("Source entry utility").
    std::vector<std::string> items;
    // What SSP reports when it has installed the program ("SEU has been
    // installed"); the installation fails if one never shows.
    std::vector<std::string> installedMessages;
    // Empty: installed.  Else why it is not (missing or damaged media, a
    // feature diskette no bitsavers set holds, a dependency), shown to the
    // operator by `autoinstall list` and at the end of the installation.
    std::string skipped;
    // Empty: installed from the release's own diskette set.  Else the other
    // verified copy it is installed from, and why ("the R5 M1 diskettes from
    // the 5.25-inch SSP 5.1 set: ..."), shown with the program by
    // `autoinstall programs` and at the end of the installation.
    std::string substitution;
};

struct StationRequirement {
    std::string id;     // "0.1"
    std::string role;   // "printer"
    std::string why;
};

// The customer setup a microcode-CSP installation starts with: the machine
// IPLs from a setup diskette, which puts the CSP's microcode and the
// configuration on the blank fixed disk.  All of it is empty (a native-CSP
// release, or a Blocked one whose setup is not known) or none of it is.
//
// The caller of InstallEngine::run() starts the IPL: `volume` in the drive,
// panel Load function 3 with data `option`.  run() then does `steps`, inserts
// the release's iplVolume, presses Load for function 2 (Reload) with data
// 0000, and goes on with ReleaseDefinition::steps.  The definition lists
// neither that insert nor that Load.
//
// While `steps` run, the engine answers no volume request, presses no
// responder key and checks no SYS message; it only watches for machine checks
// and stops.  Each diskette change is an InsertVolume step and a Send Enter.
struct CspSetup {
    std::string volume;        // VolumeSource::key of the first setup diskette ("DSKT01")
    std::string option;        // the IPL option, four hex digits ("1000")
    std::vector<Step> steps;
    bool empty() const { return volume.empty() && option.empty() && steps.empty(); }
};

struct ReleaseDefinition {
    std::string id;             // what the operator types: "r5.1"
    std::string title;          // "System/36 SSP 5.1 (5727-SS6, 5.25-inch)"
    std::string release;        // "5"
    std::string modification;   // "1"
    std::string model;          // `set machine model` value
    // `set machine csp-type` value.  The release decides the CSP, as it
    // decides the model, whatever the user's configuration says.
    std::string cspType = "advanced36";
    // Main storage, in K, the release needs (`set machine storage`); 0 keeps
    // the size configured.
    int mainStorageKb = 0;
    long long minimumDiskBytes = 0;
    // The exact sizes, in bytes, disk0 may have; the first is the one a new
    // disk gets.  Empty: any size from minimumDiskBytes up.  Required for the
    // microcode CSP, which takes the drive type from the size.
    std::vector<long long> diskSizes;
    // FirmwareTable items (firmware::findFirmwareItem) the installation
    // needs and fetches when missing: {"5362"}.  Their URL and hash stay in
    // that table.  Microcode CSP only.
    std::vector<std::string> firmware;
    std::vector<StationRequirement> stations;
    // The sign-on date (MMDDYY) the steps type, where the release needs a
    // particular one; "{date}" in a step value stands for it.
    std::string iplDate;
    ReleaseStatus status = ReleaseStatus::Works;
    std::string blockedBy;      // for Blocked: the item(s) and where they are being fixed

    std::vector<MediaFile> files;
    std::vector<VolumeSource> volumes;
    // The key of the volume SSP is loaded from: IPLed from, or with a
    // `setup` the volume of the Reload that follows it.
    std::string iplVolume;
    CspSetup setup;             // microcode CSP only
    // SYS-nnnn messages the installation is expected to show; any other one
    // on W1 stops it.
    std::vector<std::string> expectedMessages;
    std::vector<Responder> responders;
    std::vector<Step> steps;
    // The licensed programs the steps install (and those they skip).
    std::vector<LicensedProgram> programs;
    // The IPL sign-on of the installed system (the end of `steps`, after
    // its last IPL from disk): what `autoinstall check` answers first.
    std::vector<Step> signOn;
    // Run after the steps; the release works when these pass.
    std::vector<Step> successCheck;
    std::string successDescription;   // "MAIN menu; STATUS USERS answers SYS-5590"
    // Run after the success check: stop SSP and power the machine off, so
    // the disk is left consistent and ready for an IPL.
    // `autoinstall --check` only, after the success check: each installed
    // licensed program is started (SEU edits a member, RPG compiles, ...).
    std::vector<Step> programChecks;
    std::vector<KnownDamage> knownDamage;
    // For the summary: one line a damaged diskette, what the system lacks.
    std::vector<std::string> damage;
    std::vector<Step> shutdown;

    const VolumeSource* volume(const std::string& key) const;
    const MediaFile* file(const std::string& name) const;
};

// What makes a release's `-csp` variant of its base definition.
struct CspRoute {
    std::vector<MediaFile> files;       // beside the base's
    std::vector<VolumeSource> volumes;  // the setup diskettes
    CspSetup setup;
    int mainStorageKb = 0;              // ReleaseDefinition::mainStorageKb
    std::vector<long long> diskSizes;
    // The answer to "Load functional microcode?"; empty keeps the base's.
    std::string microcodeAnswer;
    // False: the sign-on of the Reload does not ask that question.
    bool microcodeQuestion = true;
    // SSP reports that the setup's microcode is another release's (SYS-3922).
    bool levelMessage = false;
    // Licensed programs this route leaves out: LicensedProgram::name, reason.
    std::vector<std::pair<std::string, std::string>> skips;
    ReleaseStatus status = ReleaseStatus::Works;
    std::string blockedBy;
};

// `base` as "<id>-csp" on the microcode 5362, with that CSP's shutdown and
// three times the step timeouts.  A volume or file of the route the base has too is shared; one
// with the same key and another source is a problem checkDefinition reports.
ReleaseDefinition withCsp(ReleaseDefinition base, const CspRoute& route);

// Every file the installation downloads: the media, then the firmware.
std::vector<MediaFile> requiredFiles(const ReleaseDefinition& d);

const std::vector<ReleaseDefinition>& releases();
const ReleaseDefinition* findRelease(const std::string& id);
// The releases that work: what `autoinstall list` and the completion show.
std::vector<const ReleaseDefinition*> workingReleases();
const char* statusName(ReleaseStatus s);

// The `set machine model` names a definition may use.
const std::vector<std::string>& definitionModels();

// Whether two volume keys name the same volume: numbers compare as numbers
// ("2" and "02"), labels exactly (case-insensitively), and a licensed
// program volume ("5727-UT6, 1") by its label and number ("5727-UT6, 01").
bool sameVolumeKey(const std::string& a, const std::string& b);
// The volume after `key` in the same set ("5727-SS6, 2" -> "5727-SS6, 3",
// "07" -> "08"); empty when the key has no number.
std::string nextVolumeKey(const std::string& key);

// Problems with a definition: a step or the IPL naming a volume with no
// source, a volume naming an unknown file, a bad hash, an unknown model, an
// unsafe archive member name, a CSP that does not run the model, a microcode
// CSP without its setup (unless Blocked), firmware or disk sizes, a size no
// 5362 has, or a native one with any microcode-only part.  Empty when
// consistent.
std::vector<std::string> checkDefinition(const ReleaseDefinition& d);

}  // namespace sim36::install
