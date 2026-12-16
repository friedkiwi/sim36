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
#include <vector>

namespace sim36::install {

enum class ReleaseStatus {
    Works,     // the definition reaches its success check on SIM/36 today
    Blocked,   // a known emulator gap stops it; `blockedBy` names the item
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
    Send,            // press `text` (Enter, PF1..PF24, Clear, Help, RollUp, RollDown)
    Answer,          // type `value` into the first input field after the label `text`
    TypeAtCursor,    // type `text` into the input field under the cursor
    InsertVolume,    // insert the volume whose key is `text`
    EjectDiskette,   // remove the diskette
    IplFromDisk,     // reset the machine and IPL from the fixed disk
};

struct Step {
    StepKind kind = StepKind::WaitScreen;
    std::string text;
    std::string value;
    int timeoutSeconds = 0;   // WaitScreen / WaitStopped
    std::string what;         // the progress line; empty for none
};

// A key the engine presses whenever W1 shows `when`, whatever step is
// running (e.g. Enter on a date warning).
struct Responder {
    std::string when;
    std::string key;
};

struct StationRequirement {
    std::string id;     // "0.1"
    std::string role;   // "printer"
    std::string why;
};

struct ReleaseDefinition {
    std::string id;             // what the operator types: "51"
    std::string title;          // "System/36 SSP 5.1 (5727-SS6, 5.25-inch)"
    std::string release;        // "5"
    std::string modification;   // "1"
    std::string model;          // `set machine model` value
    long long minimumDiskBytes = 0;
    std::vector<StationRequirement> stations;
    // The sign-on date (MMDDYY) the steps type, where the release needs a
    // particular one; "{date}" in a step value stands for it.
    std::string iplDate;
    ReleaseStatus status = ReleaseStatus::Works;
    std::string blockedBy;      // for Blocked: the item(s) and where they are being fixed

    std::vector<MediaFile> files;
    std::vector<VolumeSource> volumes;
    std::string iplVolume;      // the key of the volume IPLed from
    // SYS-nnnn messages the installation is expected to show; any other one
    // on W1 stops it.
    std::vector<std::string> expectedMessages;
    std::vector<Responder> responders;
    std::vector<Step> steps;
    // Run after the steps; the release works when these pass.
    std::vector<Step> successCheck;
    std::string successDescription;   // "MAIN menu; STATUS USERS answers SYS-5590"

    const VolumeSource* volume(const std::string& key) const;
    const MediaFile* file(const std::string& name) const;
};

const std::vector<ReleaseDefinition>& releases();
const ReleaseDefinition* findRelease(const std::string& id);
const char* statusName(ReleaseStatus s);

// The `set machine model` names a definition may use.
const std::vector<std::string>& definitionModels();

// Whether two volume keys name the same volume: numbers compare as numbers
// ("2" and "02"), labels exactly (case-insensitively).
bool sameVolumeKey(const std::string& a, const std::string& b);

// Problems with a definition: a step or the IPL naming a volume with no
// source, a volume naming an unknown file, a bad hash, an unknown model, an
// unsafe archive member name.  Empty when consistent.
std::vector<std::string> checkDefinition(const ReleaseDefinition& d);

}  // namespace sim36::install
