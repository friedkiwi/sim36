#include "Firmware/FirmwareDownload.h"

#include <filesystem>

#include <fmt/format.h>

#include "Firmware/FirmwareLocator.h"
#include "Host/HostFile.h"

namespace sim36::firmware {

namespace fs = std::filesystem;

FirmwareStatus firmwareStatus(const RosImage& image, const std::string& configuredPath, const std::string& folder)
{
    FirmwareStatus s;
    s.optional = image.role == FirmwareRole::PanelProgram;
    s.downloadable = !image.download.url.empty();
    if (configuredPath == "none") {
        s.state = FirmwareState::NotUsed;
        return s;
    }
    const RosLookup found = FirmwareLocator(folder).locate(image, configuredPath);
    s.path = found.path;
    std::error_code ec;
    if (found.found()) s.state = FirmwareState::Found;
    else if (fs::exists(fs::u8path(found.path), ec)) s.state = FirmwareState::Invalid;
    return s;
}

std::string firmwareLabel(const RosImage& image)
{
    return image.model + (image.role == FirmwareRole::CspRos ? " IPL ROS" : " panel program");
}

std::string userFirmwareFolder() { return (host::HostFile::userDataDirectory() / "firmware").u8string(); }

std::string downloadFirmware(const RosImage& image, const std::string& folder, install::MediaCache& cache,
                             const std::function<void(const std::string& line)>& say)
{
    const FirmwareLocator locator(folder);
    // Look before downloading: the file there may make it pointless.
    const RosLookup there = locator.locate(image, "");
    if (there.hashMatches()) return there.path;
    if (there.source != RosSource::Missing)
        throw FirmwareError(fmt::format("{} exists and is not the bitsavers copy; move it away to replace it",
                                        there.path));
    return locator.fetch(image, cache, say);
}

}  // namespace sim36::firmware
