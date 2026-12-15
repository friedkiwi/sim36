#pragma once

#include <memory>
#include <string>

#include "Storage/TapeBackend.h"

namespace sim36::storage {

// Select by host object type: directories use the legacy folder container;
// every other path is a single-file image, AWSTAPE when it is named .aws and
// SIMH TAP otherwise.  A missing path is refused unless `create` asks for a
// blank tape, which then takes the form its name gives.
std::unique_ptr<ITapeBackend> openTapeBackend(const std::string& path, bool readOnly, std::string& reason,
                                              bool create = false);

// Create a fresh standard-labeled volume.  Directories select the legacy
// folder representation; every other path is written as a single-file
// image (AWSTAPE for .aws, SIMH TAP otherwise), created when missing.
bool initializeTape(const std::string& path, const std::string& volumeId, const std::string& ownerId,
                    std::string& reason);

}  // namespace sim36::storage
