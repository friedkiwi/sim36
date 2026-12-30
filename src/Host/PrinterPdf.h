#pragma once

#include <string>

#include "Host/PrinterPages.h"

namespace sim36::host {

// Render decoded line-printer text on classic fanfold paper. The output is
// written directly to path, which should be a private .part file that the
// caller publishes atomically after this returns.
//
// The form is 132 columns wide, as the line printers it imitates were.  A
// line longer than that is cut at column 132 the way such a printer drops
// what it cannot reach; columns are counted in UTF-8 code points, so a
// multi-byte character is never split.  truncatedLines reports how many
// lines lost text, so the caller can say so once per job.
bool writePrinterPdf(const std::string& path, const std::string& text,
                     const std::string& paper, std::string& error);
bool writePrinterPdf(const std::string& path, const std::string& text,
                     const std::string& paper, std::string& error, int& truncatedLines);

// The same from a laid out document.
bool writePrinterPdf(const std::string& path, const PrinterDocument& laidOut, std::string& error);

// The bundled font the PDF renderer needs.  It is looked for beside the
// executable (the build tree and the installed package both put it in
// fonts/ there), one level above it (a bin/ layout), then relative to the
// working directory.  Empty, with every place searched in `searched`, when
// none has it.
std::string findPrinterFont(std::string& searched);

}  // namespace sim36::host
