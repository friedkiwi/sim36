// Draws a page of a print job on its form, on the screen or a printer.
#pragma once

#include <string>
#include <vector>

#include "Gui/Model/PrinterJobs.h"
#include "Gui/Win32.h"
#include "Host/PrinterPages.h"

namespace sim36::gui {

void paintPrinterPage(HDC dc, const PagePlacement& at, const host::PrinterDocument& document, std::size_t page);

// Prints `pages` (counted from 0) on `dc`, one sheet each, as one print job.
// Any thread.  False when Windows refused.
bool printPages(HDC dc, const std::wstring& name, const host::PrinterDocument& document,
                const std::vector<std::size_t>& pages);

}  // namespace sim36::gui
