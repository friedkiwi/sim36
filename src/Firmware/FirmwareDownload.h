// What a GUI's firmware page needs: the state of each file for the path
// configured now, and a download of one file into a folder of its choice.
#pragma once

#include <functional>
#include <string>

#include "Firmware/FirmwareExtract.h"
#include "Firmware/FirmwareTable.h"
#include "Host/OperatorIo.h"
#include "Install/MediaCache.h"

namespace sim36::firmware {

enum class FirmwareState {
    Found,     // usable, also when it is not the bitsavers copy
    Missing,
    Invalid,   // there, but unreadable or of the wrong size
    NotUsed,   // an optional file configured as `none`
};

struct FirmwareStatus {
    FirmwareState state = FirmwareState::Missing;
    std::string path;           // the file, or where it is looked for; empty for NotUsed
    bool optional = false;      // the emulator runs without it
    bool downloadable = false;  // the firmware table has a URL for it
};

// `configuredPath` is what `set firmware <item>` takes: a path, `none`, or
// empty for the well-known name in `folder`.
FirmwareStatus firmwareStatus(const RosImage& image, const std::string& configuredPath, const std::string& folder);

// The download task's label: "5362 IPL ROS", "5362 panel program".
std::string firmwareLabel(const RosImage& image);

// Where a GUI saves firmware: `firmware` in the per-user data folder.
// Not created; throws std::runtime_error when the host names no home folder.
std::string userFirmwareFolder();

// Download `image` through `cache` into `folder` and return the file's
// path.  A bitsavers copy already there is returned as it is; any other file
// of that name is left alone and is an error.  Throws FirmwareError (its
// failure() is the text for a dialog) or host::Cancelled.
std::string downloadFirmware(const RosImage& image, const std::string& folder, install::MediaCache& cache,
                             const std::function<void(const std::string& line)>& say = {});

}  // namespace sim36::firmware
