#include "Host/PrinterPages.h"

#include <utility>

namespace sim36::host {
namespace {

std::vector<std::vector<std::string>> pagesOf(const std::string& text, std::size_t rows)
{
    std::vector<std::vector<std::string>> pages(1);
    std::string line;
    bool afterFormFeed = false;
    auto finishLine = [&] {
        pages.back().push_back(line);
        line.clear();
        if (pages.back().size() == rows) pages.emplace_back();
    };
    for (char ch : text) {
        if (ch == '\f') {
            if (!line.empty()) finishLine();
            if (!pages.back().empty()) pages.emplace_back();
            afterFormFeed = true;
        } else if (ch == '\n') {
            if (afterFormFeed) afterFormFeed = false;
            else finishLine();
        } else if (ch != '\r') {
            afterFormFeed = false;
            line += ch;
        }
    }
    if (!line.empty()) finishLine();
    if (pages.size() > 1 && pages.back().empty()) pages.pop_back();
    return pages;
}

std::size_t utf8Length(unsigned char lead)
{
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1; // a stray continuation or invalid byte is one column
}

}  // namespace

PrinterPalette printerPalette(const std::string& paper)
{
    if (paper == "blue") return {{65, 182, 255}, {214, 239, 255}};
    if (paper == "gray") return {{200, 200, 200}, {230, 230, 230}};
    if (paper == "orange") return {{219, 182, 99}, {255, 221, 146}};
    if (paper == "white") return {{220, 220, 220}, {255, 255, 255}};
    return {{99, 182, 99}, {219, 250, 219}};
}

std::vector<PrinterFormShape> printerFormShapes(const PrinterForm& form, const PrinterPalette& palette)
{
    using Kind = PrinterFormShape::Kind;
    constexpr float kTop = 72.0F;       // the printable body starts six lines down
    constexpr float kBand = 36.0F;      // three lines
    constexpr float kMargin = 40.0F;    // the bands' left and right edge
    std::vector<PrinterFormShape> shapes;
    auto add = [&shapes](Kind kind, float x, float y) -> PrinterFormShape& {
        PrinterFormShape shape;
        shape.kind = kind;
        shape.x = x;
        shape.y = y;
        return shapes.emplace_back(std::move(shape));
    };
    auto rule = [&](float x, float y, float width, float height, float lineWidth) {
        PrinterFormShape& s = add(Kind::Rule, x, y);
        s.width = width;
        s.height = height;
        s.lineWidth = lineWidth;
        s.stroke = palette.dark;
    };
    auto label = [&](int number, float x, float y) {
        PrinterFormShape& s = add(Kind::Label, x, y);
        s.text = std::to_string(number);
        s.fontSize = 7.0F;
        s.fill = palette.dark;
    };

    for (int band = 0; band < 10; ++band) {
        PrinterFormShape& s = add(Kind::Band, kMargin, kTop + static_cast<float>(band) * 2 * kBand);
        s.width = form.width - 2 * kMargin;
        s.height = kBand;
        s.fill = palette.light;
    }
    rule(30.0F, kTop, form.width - 60.0F, 0, 0.7F);
    rule(30.0F, form.height - 0.5F, form.width - 60.0F, 0, 0.7F);
    for (int division = 0; division <= 20; ++division)
        rule(kMargin, kTop + static_cast<float>(division) * kBand, form.width - 2 * kMargin, 0, 0.7F);
    for (float x : {29.5F, kMargin, form.width - kMargin, form.width - 29.5F})
        rule(x, kTop, 0, form.height - 0.5F - kTop, 0.5F);
    // The scales count lines at 6 and at 8 to the inch.
    for (int row = 0; row < 60; ++row) label(row + 1, 35.0F, kTop + static_cast<float>(row * 12) + 9.0F);
    for (int row = 0; row < 80; ++row) label(row + 1, form.width - 35.0F, kTop + static_cast<float>(row * 9) + 7.0F);
    // The feed holes stay grey on every paper.
    for (int hole = 0; hole < 22; ++hole)
        for (float x : {20.0F, form.width - 20.0F}) {
            PrinterFormShape& s = add(Kind::Hole, x, 18.0F + static_cast<float>(hole) * kBand);
            s.radius = hole == 0 || hole == 21 ? 6.5F : 5.5F;
            s.lineWidth = 0.75F;
            s.fill = {230, 230, 230};
            s.stroke = {200, 200, 200};
        }
    return shapes;
}

std::string printerColumns(const std::string& line, int columns, bool& truncated)
{
    truncated = false;
    std::size_t at = 0;
    for (int column = 0; at < line.size(); ++column) {
        if (column == columns) {
            truncated = true;
            return line.substr(0, at);
        }
        std::size_t length = utf8Length(static_cast<unsigned char>(line[at]));
        for (std::size_t n = 1; n < length; ++n)
            if (at + n >= line.size() || (static_cast<unsigned char>(line[at + n]) & 0xC0) != 0x80) {
                length = n;
                break;
            }
        at += length;
    }
    return line;
}

PrinterDocument layoutPrinterText(const std::string& text, const std::string& paper)
{
    PrinterDocument document;
    document.paper = paper;
    document.palette = printerPalette(paper);
    const PrinterForm& form = document.form;
    for (const auto& lines : pagesOf(text, static_cast<std::size_t>(form.rows))) {
        PrinterPage page;
        for (std::size_t row = 0; row < lines.size(); ++row) {
            if (lines[row].empty()) continue;
            bool truncated = false;
            PrinterLine line;
            line.row = static_cast<int>(row);
            line.x = form.left;
            line.baseline = form.firstBaseline + static_cast<float>(row) * form.rowPitch;
            line.text = printerColumns(lines[row], form.columns, truncated);
            if (truncated) ++document.truncatedLines;
            page.lines.push_back(std::move(line));
        }
        document.pages.push_back(std::move(page));
    }
    return document;
}

}  // namespace sim36::host
