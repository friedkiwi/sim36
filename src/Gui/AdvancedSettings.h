// The Advanced settings dialogs of the Configuration tab: those of a
// communications line and those of all stations.  Each works on a copy of
// the draft.
#pragma once

#include <string>
#include <vector>

#include "Gui/Model/ConfigDraft.h"
#include "Gui/Win32.h"

namespace sim36::gui {

// The settings the dialogs show.
std::vector<ConfigDraft::Field> advancedLineSettings(const std::string& line);
std::vector<ConfigDraft::Field> advancedStationSettings();

// True when OK was chosen.
bool editLineSettings(HWND owner, ConfigDraft& draft, const std::string& line, bool readOnly);
bool editStationSettings(HWND owner, ConfigDraft& draft, bool readOnly);

}  // namespace sim36::gui
