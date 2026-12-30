#include "Gui/SrcDisplay.h"

#include <cwchar>

#include "Gui/Segments.h"
#include "Gui/Win32.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36SrcDisplay";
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
    return {segmentWidth(4, height), height};
}

void SrcDisplay::paint()
{
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window_, &ps);
    RECT r{};
    GetClientRect(window_, &r);
    const std::wstring digits = windowText(window_);
    drawSegments(dc, r, digits.empty() ? L"    " : digits);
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
