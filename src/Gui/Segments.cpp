#include "Gui/Segments.h"

#include <array>

namespace sim36::gui {

namespace {

constexpr COLORREF kBack = RGB(24, 4, 6), kLit = RGB(255, 40, 32), kDark = RGB(58, 12, 14);

// Segments a to g, from bit 0: the top, clockwise, then the middle.
constexpr std::array<unsigned char, 16> kSegments = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07,
                                                     0x7F, 0x6F, 0x77, 0x7C, 0x39, 0x5E, 0x79, 0x71};

// In a cell 24 wide and 40 high, each a bar with pointed ends.
constexpr int kCellWidth = 24, kCellHeight = 40, kGap = 8, kMargin = 7;
constexpr POINT kBars[7][6] = {
    {{3, 2}, {5, 0}, {19, 0}, {21, 2}, {18, 5}, {6, 5}},
    {{22, 3}, {24, 5}, {24, 17}, {22, 19}, {19, 16}, {19, 6}},
    {{22, 21}, {24, 23}, {24, 35}, {22, 37}, {19, 34}, {19, 24}},
    {{3, 38}, {6, 35}, {18, 35}, {21, 38}, {19, 40}, {5, 40}},
    {{2, 21}, {5, 24}, {5, 34}, {2, 37}, {0, 35}, {0, 23}},
    {{2, 3}, {5, 6}, {5, 16}, {2, 19}, {0, 17}, {0, 5}},
    {{3, 20}, {6, 17}, {18, 17}, {21, 20}, {18, 23}, {6, 23}},
};
constexpr int kSlant = 6;
constexpr int kHeight = 2 * kMargin + kCellHeight;
// Drawn larger and scaled down, which smooths the edges.
constexpr int kOversample = 4;

constexpr int widthOf(int digits) { return 2 * kMargin + digits * kCellWidth + (digits - 1) * kGap + kSlant; }

unsigned segmentsOf(wchar_t c)
{
    if (c >= L'0' && c <= L'9') return kSegments[static_cast<std::size_t>(c - L'0')];
    if (c >= L'A' && c <= L'F') return kSegments[static_cast<std::size_t>(c - L'A' + 10)];
    switch (c) {
    case L'~': return 0x01;
    case L'-': return 0x40;
    case L'_': return 0x08;
    case L'=': return 0x48;
    default: return 0;
    }
}

}  // namespace

int segmentWidth(int digits, int height) { return MulDiv(height, widthOf(digits), kHeight); }

void drawSegments(HDC dc, const RECT& r, const std::wstring& digits)
{
    const int count = static_cast<int>(digits.size());
    const int across = r.right - r.left, down = r.bottom - r.top;
    if (count == 0 || across <= 0 || down <= 0) return;
    const int width = across * kOversample, height = down * kOversample;
    HDC large = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
    if (large != nullptr && bitmap != nullptr) {
        HGDIOBJ oldBitmap = SelectObject(large, bitmap);
        HGDIOBJ oldBrush = SelectObject(large, GetStockObject(DC_BRUSH));
        HGDIOBJ oldPen = SelectObject(large, GetStockObject(NULL_PEN));
        SetDCBrushColor(large, kBack);
        PatBlt(large, 0, 0, width, height, PATCOPY);
        for (int digit = 0; digit < count; digit++) {
            const unsigned lit = segmentsOf(digits[static_cast<std::size_t>(digit)]);
            for (unsigned bar = 0; bar < 7; bar++) {
                POINT points[6];
                for (int i = 0; i < 6; i++) {
                    const POINT at = kBars[bar][i];
                    const int x = kMargin + digit * (kCellWidth + kGap) + at.x + (kCellHeight - at.y) * kSlant / kCellHeight;
                    points[i] = {MulDiv(x, width, widthOf(count)), MulDiv(kMargin + at.y, height, kHeight)};
                }
                SetDCBrushColor(large, (lit >> bar & 1U) != 0 ? kLit : kDark);
                Polygon(large, points, 6);
            }
        }
        const int mode = SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, r.left, r.top, across, down, large, 0, 0, width, height, SRCCOPY);
        SetStretchBltMode(dc, mode);
        SelectObject(large, oldPen);
        SelectObject(large, oldBrush);
        SelectObject(large, oldBitmap);
    }
    if (bitmap != nullptr) DeleteObject(bitmap);
    if (large != nullptr) DeleteDC(large);
}

}  // namespace sim36::gui
