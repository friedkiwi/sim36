// Decoded printer text laid out on the fanfold form: which page a line is
// on and where it stands.  The PDF writer draws this layout, and so does
// anything else that shows or prints a job, so they all agree.
#pragma once

#include <string>
#include <vector>

namespace sim36::host {

// The printable width of the form, in columns.
constexpr int kPrinterPdfColumns = 132;

struct PrinterColor {
    int r = 0;
    int g = 0;
    int b = 0;
};

// The form's own colours: `dark` for its rules and margin scales, `light`
// for its bands.  The stock is white and the text black.
struct PrinterPalette {
    PrinterColor dark;
    PrinterColor light;
};

// Measures are in points (1/72 inch) from the top left corner of the form.
struct PrinterForm {
    float width = 1044.0F;         // 14.5 inches
    float height = 792.0F;         // 11 inches
    int columns = kPrinterPdfColumns;
    int rows = 66;
    float left = 43.0F;            // the left edge of column 1
    float firstBaseline = 12.0F;   // the baseline of row 1
    float columnPitch = 6.0F;      // 12 characters an inch
    float rowPitch = 12.0F;        // 6 lines an inch
    float fontSize = 10.0F;        // of the bundled font
};

struct PrinterLine {
    int row = 0;                   // 0-based
    float x = 0;                   // the left edge of the first column
    float baseline = 0;
    std::string text;              // UTF-8, one code point a column
};

struct PrinterPage {
    std::vector<PrinterLine> lines;   // lines with text only, top to bottom
};

struct PrinterDocument {
    PrinterForm form;
    std::string paper = "green";
    PrinterPalette palette;
    std::vector<PrinterPage> pages;   // at least one
    int truncatedLines = 0;           // lines cut at the form's last column
};

// One element of the form's own printing: bands, rules, margin scales and
// feed holes.  y grows downwards, as everywhere here.
struct PrinterFormShape {
    enum class Kind {
        Band,    // filled with `fill`: x, y, width, height
        Rule,    // a line in `stroke`: from x, y by width, height
        Label,   // `text` in `fill`, centred on x, its baseline at y
        Hole     // a circle around x, y: `fill` with a `stroke` edge
    };
    Kind kind = Kind::Band;
    float x = 0, y = 0;
    float width = 0, height = 0;
    float radius = 0;
    float lineWidth = 0;
    float fontSize = 0;   // of a sans serif font
    PrinterColor fill;
    PrinterColor stroke;
    std::string text;
};

// The shapes of an empty form in drawing order, on white stock.
std::vector<PrinterFormShape> printerFormShapes(const PrinterForm& form, const PrinterPalette& palette);

PrinterPalette printerPalette(const std::string& paper);

// Lay out text as PrinterBackend::renderTextDataStream returns it.
PrinterDocument layoutPrinterText(const std::string& text, const std::string& paper);

// The first `columns` UTF-8 code points of line; truncated says whether
// anything was left out.  A malformed byte counts as one column.
std::string printerColumns(const std::string& line, int columns, bool& truncated);

}  // namespace sim36::host
