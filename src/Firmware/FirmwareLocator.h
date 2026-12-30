// Finding, fetching and loading a model's IPL ROS.
//
// Lookup order, the same for every caller:
//
//   1. the path configured for the model (`set firmware <model> <path>`);
//      when one is configured it is the only place looked at, and a missing
//      or unusable file there is an error, never a silent fall-back;
//   2. the well-known file name (FirmwareTable) in the folder, which is the
//      current folder;
//   3. otherwise the ROS is missing.  require() then asks its caller whether
//      to download it from bitsavers into the folder; the caller asks the
//      user, and a non-interactive caller answers no unless the user gave an
//      explicit yes.  Nothing here touches the network unless asked to.
//
// Verification policy:
//   - the size must be the pinned size: a file of another size cannot hold
//     the ROS at the pinned byte range, and is refused;
//   - a SHA-256 that differs from the bitsavers copy's is accepted with a
//     note: a user may hold another revision of the ROM, or their own dump.
//     The CSP's self-test is the judge of a damaged copy.
//   - what fetch() and installFrom() write must match the pinned hash: they
//     produce the bitsavers file, so anything else is refused and nothing is
//     written.
//
// The folder only ever receives the intact file under its well-known name,
// written to a temporary name and renamed into place.  An existing file of
// that name is never overwritten.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Firmware/FirmwareExtract.h"
#include "Firmware/FirmwareTable.h"
#include "Install/MediaCache.h"

namespace sim36::firmware {

enum class RosSource {
    Configured,   // the path configured for the model
    Folder,       // the well-known name in the folder
    Missing,      // neither: `path` is where fetch() would put it
};

const char* rosSourceName(RosSource s);

struct RosLookup {
    const RosImage* image = nullptr;
    RosSource source = RosSource::Missing;
    std::string path;           // the file found, or where it belongs
    long long bytes = -1;       // its size; -1 when there is no file
    std::string sha256;         // its SHA-256, when it has the pinned size
    // Why the file cannot be used (a configured path that does not exist, a
    // wrong size); empty when it can, or when it is simply missing.
    std::string problem;

    bool found() const { return source != RosSource::Missing && problem.empty(); }
    bool hashMatches() const { return found() && image != nullptr && sha256 == image->fileSha256; }
    // One line: where, size, and whether the hash is the bitsavers copy's.
    std::string describe() const;
};

// What the CSP loads: `words` go to control storage from `loadAddress` on.
struct RosLoad {
    uint16_t loadAddress = 0;
    std::vector<uint16_t> words;
    RosLookup lookup;
};

class FirmwareLocator {
public:
    using Progress = std::function<void(const std::string& line)>;
    // Asked when the ROS is missing; true means "download it now".  It
    // answers false, or throws, when the user cannot or does not say yes.
    using Ask = std::function<bool(const std::string& question)>;

    // `folder`: where the well-known files live and fetch() writes (the
    // current folder).
    explicit FirmwareLocator(std::string folder);

    const std::string& folder() const { return folder_; }

    // Steps 1 and 2.  Never throws for a missing or bad file: the result
    // says what was found.
    RosLookup locate(const RosImage& image, const std::string& configuredPath) const;

    // The ROS words of a found file (big-endian words of the pinned byte
    // range).  Throws FirmwareError when the lookup found nothing usable.
    static RosLoad load(const RosLookup& lookup);

    // The error text for a ROS that is not there: the file, its size, where
    // to get it, where to put it and the commands that do it.
    std::string missingMessage(const RosImage& image) const;

    // Download the file (or its container) through `cache` -- the autoinstall
    // media cache: https only, a .part file continued, size and SHA-256
    // checked before it is kept -- then extract the intact file into the
    // folder.  A cache that already holds the verified download needs no
    // network.  Returns the file's path.  Throws FirmwareError, or
    // host::Cancelled.
    std::string fetch(const RosImage& image, install::MediaCache& cache, const Progress& progress) const;

    // The same from a file the user holds: the ROS file itself, its ZIP, the
    // diskette as .IMD or a flat image (see extractFromLocal).
    std::string installFrom(const RosImage& image, const std::string& source, const Progress& progress) const;

    // The power-on path a hardware CSP takes: locate(); when missing, ask
    // and fetch(); then load().  A configured path that is not usable is an
    // error at once (no download would change it).  Throws FirmwareError.
    RosLoad require(const RosImage& image, const std::string& configuredPath, const Ask& ask,
                    install::MediaCache& cache, const Progress& progress) const;

private:
    std::string place(const RosImage& image, const std::vector<uint8_t>& intact, const std::string& source,
                      const Progress& progress) const;

    std::string folder_;
};

}  // namespace sim36::firmware
