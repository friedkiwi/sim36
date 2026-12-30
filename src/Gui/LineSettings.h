// The advanced settings of a communications line: a dialog over a copy of
// the draft.
#pragma once

#include <string>

#include "Gui/Model/ConfigDraft.h"
#include "Gui/Win32.h"

namespace sim36::gui {

// The settings the dialog shows.
extern const char* const kLineSettings[4];

// True when the draft was changed.
bool editLineSettings(HWND owner, ConfigDraft& draft, const std::string& line, bool readOnly);

}  // namespace sim36::gui
