// What Media > New offers, and the commands it gives.
#pragma once

#include <string>

#include "Storage/BlankMedia.h"

namespace sim36::gui {

// The size a diskette type is known by, in K.
long long disketteKilobytes(const storage::BlankMedia::DisketteFormat& format);

// The operator has already agreed to what these replace.
std::string createDisketteCommand(const std::string& path, const storage::BlankMedia::DisketteFormat& format);
std::string createTapeCommand(const std::string& path, const std::string& volume);

}  // namespace sim36::gui
