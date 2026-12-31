// The panic dump's one dialog: what happened, how to get there again, and
// where to save the dump.
#pragma once

#include <optional>

#include "Gui/Win32.h"
#include "Host/OperatorIo.h"

namespace sim36::gui {

std::optional<host::FaultReport> askPanicDump(HWND owner);

}  // namespace sim36::gui
