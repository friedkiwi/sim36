// Machine > Station Configuration: the display and the keys of the station
// tabs, for all stations or for one.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "Gui/Model/StationSettings.h"
#include "Gui/Win32.h"

namespace sim36::gui {

// `stations`: port.address and the name of the tab.  Starts with `station`,
// "" for all.  True when `profiles` was changed.
bool editStations(HWND owner, StationProfiles& profiles, const std::vector<std::pair<std::string, std::wstring>>& stations,
                  const std::string& station);

}  // namespace sim36::gui
