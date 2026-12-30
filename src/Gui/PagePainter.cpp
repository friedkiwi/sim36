#include "Gui/PagePainter.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "Host/PrinterPdf.h"

namespace sim36::gui {

namespace {

int round(double v) { return static_cast<int>(std::lround(v)); }

COLORREF colour(host::PrinterColor c) { return RGB(c.r, c.g, c.b); }

// The font the PDF output uses, for this program only; Consolas without it.
const wchar_t* printerFace()
{
    static const bool loaded = [] {
        std::string searched;
        const std::string file = host::findPrinterFont(searched);
        return !file.empty() && AddFontResourceExW(widen(file).c_str(), FR_PRIVATE, nullptr) > 0;
    }();
    return loaded ? L"IBM Plex Mono" : L"Consolas";
}

HFONT font(const wchar_t* face, double height, int family)
{
    LOGFONTW f{};
    f.lfHeight = -std::max(1, round(height));
    f.lfWeight = FW_NORMAL;
    f.lfCharSet = DEFAULT_CHARSET;
    f.lfOutPrecision = OUT_TT_PRECIS;
    f.lfQuality = ANTIALIASED_QUALITY;
    f.lfPitchAndFamily = static_cast<BYTE>(family);
    lstrcpynW(f.lfFaceName, face, LF_FACESIZE);
    return CreateFontIndirectW(&f);
}

void fill(HDC dc, double x, double y, double width, double height, host::PrinterColor c)
{
    // Edges are rounded, not sizes: neighbours meet.
    const RECT r{round(x), round(y), round(x + width), round(y + height)};
    // Not the DC brush: a printer's spool file can lose its colour.
    HBRUSH brush = CreateSolidBrush(colour(c));
    FillRect(dc, &r, brush);
    DeleteObject(brush);
}

void drawShape(HDC dc, const PagePlacement& at, const host::PrinterFormShape& s)
{
    using Kind = host::PrinterFormShape::Kind;
    const double x = at.x + s.x * at.scaleX;
    const double y = at.y + s.y * at.scaleY;
    switch (s.kind) {
    case Kind::Band: fill(dc, x, y, s.width * at.scaleX, s.height * at.scaleY, s.fill); break;
    case Kind::Rule: {
        // Straight across or straight down.
        const double thickX = std::max(1.0, s.lineWidth * at.scaleX);
        const double thickY = std::max(1.0, s.lineWidth * at.scaleY);
        if (s.width > 0) fill(dc, x, y - thickY / 2, s.width * at.scaleX, thickY, s.stroke);
        else fill(dc, x - thickX / 2, y, thickX, s.height * at.scaleY, s.stroke);
        break;
    }
    case Kind::Label: {
        SetTextColor(dc, colour(s.fill));
        const std::wstring label = widen(s.text);
        ExtTextOutW(dc, round(x), round(y), 0, nullptr, label.c_str(), static_cast<UINT>(label.size()), nullptr);
        break;
    }
    case Kind::Hole: {
        HPEN pen = CreatePen(PS_SOLID, std::max(1, round(s.lineWidth * at.scaleX)), colour(s.stroke));
        HBRUSH brush = CreateSolidBrush(colour(s.fill));
        HGDIOBJ penBefore = SelectObject(dc, pen);
        HGDIOBJ brushBefore = SelectObject(dc, brush);
        const double rx = s.radius * at.scaleX;
        const double ry = s.radius * at.scaleY;
        Ellipse(dc, round(x - rx), round(y - ry), round(x + rx) + 1, round(y + ry) + 1);
        SelectObject(dc, penBefore);
        SelectObject(dc, brushBefore);
        DeleteObject(pen);
        DeleteObject(brush);
        break;
    }
    }
}

}  // namespace

void paintPrinterPage(HDC dc, const PagePlacement& at, const host::PrinterDocument& document, std::size_t page)
{
    const host::PrinterForm& form = document.form;
    const int saved = SaveDC(dc);
    SetBkMode(dc, TRANSPARENT);
    fill(dc, at.x, at.y, form.width * at.scaleX, form.height * at.scaleY, {255, 255, 255});

    const auto shapes = host::printerFormShapes(form, document.palette);
    const auto label = std::find_if(shapes.begin(), shapes.end(), [](const host::PrinterFormShape& s) {
        return s.kind == host::PrinterFormShape::Kind::Label;
    });
    const float labelSize = label == shapes.end() ? 1.0F : label->fontSize;
    HFONT scale = font(L"Arial", labelSize * at.scaleY, VARIABLE_PITCH | FF_SWISS);
    SelectObject(dc, scale);
    SetTextAlign(dc, TA_CENTER | TA_BASELINE);
    for (const host::PrinterFormShape& s : shapes) drawShape(dc, at, s);

    HFONT type = font(printerFace(), form.fontSize * at.scaleY, FIXED_PITCH | FF_MODERN);
    SelectObject(dc, type);
    SetTextAlign(dc, TA_LEFT | TA_BASELINE);
    SetTextColor(dc, RGB(0, 0, 0));
    if (page < document.pages.size())
        for (const host::PrinterLine& line : document.pages[page].lines) {
            const std::wstring wide = widen(line.text);
            // Each column where the form has it, whatever the font's width.
            std::vector<int> advance;
            const double left = at.x + line.x * at.scaleX;
            const double pitch = form.columnPitch * at.scaleX;
            int column = 0;
            for (wchar_t c : wide) {
                if (IS_LOW_SURROGATE(c)) {
                    advance.push_back(0);
                    continue;
                }
                advance.push_back(round(left + (column + 1) * pitch) - round(left + column * pitch));
                ++column;
            }
            ExtTextOutW(dc, round(left), round(at.y + line.baseline * at.scaleY), 0, nullptr, wide.c_str(),
                        static_cast<UINT>(wide.size()), advance.data());
        }
    RestoreDC(dc, saved);
    DeleteObject(type);
    DeleteObject(scale);
}

bool printPages(HDC dc, const std::wstring& name, const host::PrinterDocument& document,
                const std::vector<std::size_t>& pages)
{
    DOCINFOW info{};
    info.cbSize = sizeof info;
    info.lpszDocName = name.c_str();
    if (StartDocW(dc, &info) <= 0) return false;
    const PagePlacement at = placeOnPaper(document.form, GetDeviceCaps(dc, HORZRES), GetDeviceCaps(dc, VERTRES),
                                          GetDeviceCaps(dc, LOGPIXELSX), GetDeviceCaps(dc, LOGPIXELSY));
    for (std::size_t page : pages) {
        if (StartPage(dc) <= 0) {
            AbortDoc(dc);
            return false;
        }
        paintPrinterPage(dc, at, document, page);
        if (EndPage(dc) <= 0) {
            AbortDoc(dc);
            return false;
        }
    }
    return EndDoc(dc) > 0;
}

}  // namespace sim36::gui
