// What Media > New offers, and the commands it gives.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "Storage/BlankMedia.h"

namespace sim36::gui {

// The size a diskette type is known by, in K.
long long disketteKilobytes(const storage::BlankMedia::DisketteFormat& format);

// The diskette types with a use of their own.  `create` has more.
std::vector<storage::BlankMedia::DisketteFormat> offeredDiskettes();
enum class DisketteUse { Save, Exchange, BasicExchange };
DisketteUse disketteUse(const storage::BlankMedia::DisketteFormat& format);
// The index of the type the drive of this model saves on.
std::size_t defaultDiskette(const std::vector<storage::BlankMedia::DisketteFormat>& offered, const std::string& model);

// The operator has already agreed to what these replace.
std::string createDisketteCommand(const std::string& path, const storage::BlankMedia::DisketteFormat& format);
std::string createTapeCommand(const std::string& path, const std::string& volume);

}  // namespace sim36::gui
