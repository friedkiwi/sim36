#include "Gui/SrcDisplay.h"

#include <array>
#include <cwchar>

#include "Gui/Win32.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36SrcDisplay";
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
constexpr int kWidth = 2 * kMargin + 4 * kCellWidth + 3 * kGap + 6;   // 6 for the slant
constexpr int kHeight = 2 * kMargin + kCellHeight;
// Drawn larger and scaled down, which smooths the edges.
constexpr int kOversample = 4;

}  // namespace

SrcDisplay::SrcDisplay(HWND parent)
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, nullptr, instance(), this);
}

void SrcDisplay::show(int code)
{
    if (code == code_) return;
    code_ = code;
    wchar_t digits[8] = L"";
    if (code >= 0) std::swprintf(digits, 8, L"%04X", static_cast<unsigned>(code) & 0xFFFFU);
    SetWindowTextW(window_, digits);   // for screen readers
    InvalidateRect(window_, nullptr, FALSE);
}

SIZE SrcDisplay::size() const
{
    const int height = scaled(window_, 28);
    return {MulDiv(height, kWidth, kHeight), height};
}

void SrcDisplay::paint()
{
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window_, &ps);
    RECT r{};
    GetClientRect(window_, &r);
    const int width = r.right * kOversample, height = r.bottom * kOversample;
    HDC large = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
    if (large != nullptr && bitmap != nullptr) {
        HGDIOBJ oldBitmap = SelectObject(large, bitmap);
        HGDIOBJ oldBrush = SelectObject(large, GetStockObject(DC_BRUSH));
        HGDIOBJ oldPen = SelectObject(large, GetStockObject(NULL_PEN));
        SetDCBrushColor(large, kBack);
        PatBlt(large, 0, 0, width, height, PATCOPY);
        for (int digit = 0; digit < 4; digit++) {
            const unsigned lit = code_ < 0 ? 0U : kSegments[static_cast<unsigned>(code_) >> (12 - 4 * digit) & 0xFU];
            for (unsigned bar = 0; bar < 7; bar++) {
                POINT points[6];
                for (int i = 0; i < 6; i++) {
                    const POINT at = kBars[bar][i];
                    const int x = kMargin + digit * (kCellWidth + kGap) + at.x + (kCellHeight - at.y) * 6 / kCellHeight;
                    points[i] = {MulDiv(x, width, kWidth), MulDiv(kMargin + at.y, height, kHeight)};
                }
                SetDCBrushColor(large, (lit >> bar & 1U) != 0 ? kLit : kDark);
                Polygon(large, points, 6);
            }
        }
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, 0, 0, r.right, r.bottom, large, 0, 0, width, height, SRCCOPY);
        SelectObject(large, oldPen);
        SelectObject(large, oldBrush);
        SelectObject(large, oldBitmap);
    }
    if (bitmap != nullptr) DeleteObject(bitmap);
    if (large != nullptr) DeleteDC(large);
    EndPaint(window_, &ps);
}

LRESULT CALLBACK SrcDisplay::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<SrcDisplay*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_PAINT && self != nullptr && self->window_ != nullptr) {
        self->paint();
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    return DefWindowProcW(window, message, wp, lp);
}

}  // namespace sim36::gui
