// Machine > Station Configuration: the display and the keys of the station
// tabs.
#pragma once

#include "Gui/Model/StationSettings.h"
#include "Gui/Win32.h"

namespace sim36::gui {

// True when `settings` was changed.
bool editStations(HWND owner, StationSettings& settings);

}  // namespace sim36::gui
