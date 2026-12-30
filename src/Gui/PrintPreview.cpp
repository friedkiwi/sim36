#include "Gui/PrintPreview.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include "Gui/PagePainter.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36PrintPreview";
constexpr int kMargin = 8;
// Pages up to this many pixels wide are drawn twice as large and reduced,
// which smooths the small print and the round holes.
constexpr int kSmoothWidth = 2000;

// A bitmap whose pixels can be read, top row first.
HBITMAP pixels(HDC like, int width, int height, std::uint32_t*& bits)
{
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* found = nullptr;
    HBITMAP bitmap = CreateDIBSection(like, &info, DIB_RGB_COLORS, &found, nullptr, 0);
    bits = static_cast<std::uint32_t*>(found);
    return bitmap;
}

// Each pixel of `to` is the mean of four of `from`.
void halve(const std::uint32_t* from, std::uint32_t* to, int width, int height)
{
    const std::size_t stride = static_cast<std::size_t>(width) * 2;
    for (int y = 0; y < height; ++y, from += stride)
        for (int x = 0; x < width; ++x, from += 2) {
            // Two channels at a time, with room for the sums between them.
            std::uint32_t even = 0, odd = 0;
            for (std::uint32_t p : {from[0], from[1], from[stride], from[stride + 1]}) {
                even += p & 0x00FF00FFU;
                odd += (p >> 8) & 0x00FF00FFU;
            }
            *to++ = (((even + 0x00020002U) >> 2) & 0x00FF00FFU) | ((((odd + 0x00020002U) >> 2) & 0x00FF00FFU) << 8);
        }
}

}  // namespace

PrintPreview::PrintPreview(HWND parent, int id, std::function<void()> changed) : changed_(std::move(changed))
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.style = CS_HREDRAW | CS_VREDRAW;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(WS_EX_CLIENTEDGE, kClass, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL,
                              0, 0, 0, 0, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance(), this);
    layout();
}

PrintPreview::~PrintPreview()
{
    dropImage();
    if (window_ != nullptr) SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
}

LRESULT CALLBACK PrintPreview::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<PrintPreview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    // Until CreateWindowEx returns there is nothing to lay out.
    return self != nullptr && self->window_ != nullptr ? self->handle(message, wp, lp)
                                                       : DefWindowProcW(window, message, wp, lp);
}

LRESULT PrintPreview::handle(UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_SIZE: layout(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_LBUTTONDOWN: SetFocus(window_); return 0;
    case WM_VSCROLL: scrollMessage(SB_VERT, LOWORD(wp)); return 0;
    case WM_HSCROLL: scrollMessage(SB_HORZ, LOWORD(wp)); return 0;
    case WM_KEYDOWN:
        if (key(wp)) return 0;
        break;
    case WM_MOUSEWHEEL:
        wheel_ += GET_WHEEL_DELTA_WPARAM(wp);
        while (std::abs(wheel_) >= WHEEL_DELTA) {
            const int step = wheel_ > 0 ? -1 : 1;
            scrollTo(SB_VERT, top_ + step * scaled(window_, 60));
            wheel_ += step * WHEEL_DELTA;
        }
        return 0;
    default: break;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

void PrintPreview::show(Document document, const std::wstring& note, bool keepPage)
{
    document_ = std::move(document);
    note_ = note;
    if (!keepPage) {
        page_ = 0;
        left_ = top_ = 0;
    }
    page_ = std::clamp(page_, 0, std::max(0, pages() - 1));
    dropImage();
    layout();
    changed_();
}

void PrintPreview::turnTo(int page)
{
    page = std::clamp(page, 0, std::max(0, pages() - 1));
    if (page == page_) return;
    page_ = page;
    top_ = 0;
    dropImage();
    layout();
    changed_();
}

void PrintPreview::setFitWidth(bool fit)
{
    fit_ = fit;
    left_ = top_ = 0;
    layout();
}

void PrintPreview::setFont(HFONT font) { font_ = font; }

void PrintPreview::dpiChanged() { layout(); }

void PrintPreview::dropImage()
{
    if (image_ != nullptr) DeleteObject(image_);
    image_ = nullptr;
}

void PrintPreview::layout()
{
    RECT r{};
    GetClientRect(window_, &r);
    const int margin = scaled(window_, kMargin);
    int width = 0, height = 0;
    if (document_) {
        const host::PrinterForm& form = document_->form;
        // At full size a point of the form is a point of the screen.
        const double scale = fit_ ? std::max(1.0, static_cast<double>(r.right - 2 * margin)) / form.width
                                  : dpiOf(window_) / 72.0;
        width = static_cast<int>(std::lround(form.width * scale));
        height = static_cast<int>(std::lround(form.height * scale));
    }
    if (width != width_ || height != height_) dropImage();
    width_ = width;
    height_ = height;
    // Always shown: a bar that comes and goes would change the width.
    SCROLLINFO s{};
    s.cbSize = sizeof s;
    s.fMask = SIF_RANGE | SIF_PAGE | SIF_DISABLENOSCROLL;
    s.nMax = document_ ? height_ + 2 * margin - 1 : 0;
    s.nPage = static_cast<UINT>(r.bottom);
    SetScrollInfo(window_, SB_VERT, &s, TRUE);
    s.nMax = document_ && !fit_ ? width_ + 2 * margin - 1 : 0;
    s.nPage = static_cast<UINT>(r.right);
    SetScrollInfo(window_, SB_HORZ, &s, TRUE);
    scrollTo(SB_VERT, top_);
    scrollTo(SB_HORZ, left_);
    InvalidateRect(window_, nullptr, FALSE);
}

void PrintPreview::scrollTo(int bar, int position)
{
    int& at = bar == SB_VERT ? top_ : left_;
    SCROLLINFO s{};
    s.cbSize = sizeof s;
    s.fMask = SIF_RANGE | SIF_PAGE;
    GetScrollInfo(window_, bar, &s);
    position = std::clamp(position, 0, std::max(0, s.nMax - static_cast<int>(s.nPage) + 1));
    s.fMask = SIF_POS;
    s.nPos = position;
    SetScrollInfo(window_, bar, &s, TRUE);
    if (at == position) return;
    at = position;
    InvalidateRect(window_, nullptr, FALSE);
}

void PrintPreview::scrollMessage(int bar, int code)
{
    SCROLLINFO s{};
    s.cbSize = sizeof s;
    s.fMask = SIF_ALL;
    GetScrollInfo(window_, bar, &s);
    const int line = scaled(window_, 20);
    const int screen = std::max(line, static_cast<int>(s.nPage) - line);
    int to = s.nPos;
    switch (code) {
    case SB_LINEUP: to -= line; break;
    case SB_LINEDOWN: to += line; break;
    case SB_PAGEUP: to -= screen; break;
    case SB_PAGEDOWN: to += screen; break;
    case SB_TOP: to = s.nMin; break;
    case SB_BOTTOM: to = s.nMax; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: to = s.nTrackPos; break;
    default: return;
    }
    scrollTo(bar, to);
}

void PrintPreview::pageKey(int step)
{
    const int before = top_;
    scrollMessage(SB_VERT, step < 0 ? SB_PAGEUP : SB_PAGEDOWN);
    if (top_ != before) return;
    const int page = page_;
    turnTo(page_ + step);
    if (step < 0 && page_ != page) scrollMessage(SB_VERT, SB_BOTTOM);
}

bool PrintPreview::key(WPARAM code)
{
    switch (code) {
    case VK_PRIOR: pageKey(-1); return true;
    case VK_NEXT: pageKey(1); return true;
    case VK_HOME: turnTo(0); return true;
    case VK_END: turnTo(pages() - 1); return true;
    case VK_UP: scrollMessage(SB_VERT, SB_LINEUP); return true;
    case VK_DOWN: scrollMessage(SB_VERT, SB_LINEDOWN); return true;
    case VK_LEFT: scrollMessage(SB_HORZ, SB_LINEUP); return true;
    case VK_RIGHT: scrollMessage(SB_HORZ, SB_LINEDOWN); return true;
    default: return false;
    }
}

void PrintPreview::render(HDC like)
{
    if (image_ != nullptr || width_ <= 0 || height_ <= 0) return;
    const int factor = width_ <= kSmoothWidth ? 2 : 1;
    std::uint32_t* from = nullptr;
    HBITMAP drawing = pixels(like, width_ * factor, height_ * factor, from);
    if (drawing == nullptr) return;
    HDC memory = CreateCompatibleDC(like);
    HGDIOBJ before = SelectObject(memory, drawing);
    PagePlacement at;
    at.scaleX = static_cast<double>(width_) * factor / document_->form.width;
    at.scaleY = static_cast<double>(height_) * factor / document_->form.height;
    paintPrinterPage(memory, at, *document_, static_cast<std::size_t>(page_));
    SelectObject(memory, before);
    DeleteDC(memory);
    if (factor == 1) {
        image_ = drawing;
        return;
    }
    std::uint32_t* to = nullptr;
    image_ = pixels(like, width_, height_, to);
    GdiFlush();
    if (image_ != nullptr) halve(from, to, width_, height_);
    DeleteObject(drawing);
}

void PrintPreview::paint()
{
    PAINTSTRUCT p{};
    HDC dc = BeginPaint(window_, &p);
    RECT r{};
    GetClientRect(window_, &r);
    HBRUSH desk = GetSysColorBrush(document_ ? COLOR_APPWORKSPACE : COLOR_WINDOW);
    if (!document_) {
        FillRect(dc, &r, desk);
        SelectObject(dc, font_);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
        InflateRect(&r, -scaled(window_, kMargin), 0);
        RECT needed = r;
        DrawTextW(dc, note_.c_str(), -1, &needed, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        r.top = std::max(0L, (r.bottom - (needed.bottom - needed.top)) / 2);
        DrawTextW(dc, note_.c_str(), -1, &r, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        EndPaint(window_, &p);
        return;
    }
    render(dc);
    const int margin = scaled(window_, kMargin);
    const int x = std::max(margin, (static_cast<int>(r.right) - width_) / 2) - left_;
    const int y = margin - top_;
    HDC memory = CreateCompatibleDC(dc);
    HGDIOBJ before = image_ != nullptr ? SelectObject(memory, image_) : nullptr;
    BitBlt(dc, x, y, width_, height_, memory, 0, 0, SRCCOPY);
    if (before != nullptr) SelectObject(memory, before);
    DeleteDC(memory);
    // Around the page, not under it: nothing is drawn twice.
    ExcludeClipRect(dc, x, y, x + width_, y + height_);
    FillRect(dc, &r, desk);
    EndPaint(window_, &p);
}

}  // namespace sim36::gui
