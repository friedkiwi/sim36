#include "Gui/TerminalPage.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace sim36::gui {

namespace {

using Color = DisplayTerminal::Color;
using Key = DisplayTerminal::Key;
using Screen = devices::TwinaxScreen;

constexpr wchar_t kClass[] = L"Sim36Terminal";
constexpr UINT WM_APP_SCREEN = WM_APP + 20;
constexpr UINT_PTR kBlinkTimer = 1;
constexpr COLORREF kBackground = RGB(0, 0, 0);
constexpr COLORREF kStatusText = RGB(120, 180, 220);
constexpr COLORREF kStatusLine = RGB(60, 90, 110);
constexpr COLORREF kSeparator = RGB(70, 110, 110);

COLORREF colour(Color c)
{
    switch (c) {
    case Color::Green: return RGB(36, 216, 48);
    case Color::White: return RGB(240, 240, 240);
    case Color::Red: return RGB(255, 72, 72);
    case Color::Turquoise: return RGB(88, 240, 240);
    case Color::Yellow: return RGB(255, 255, 80);
    case Color::Pink: return RGB(255, 120, 255);
    case Color::Blue: return RGB(120, 144, 255);
    }
    return RGB(255, 255, 255);
}

bool down(int key) { return (GetKeyState(key) & 0x8000) != 0; }

void fill(HDC dc, const RECT& r, COLORREF c)
{
    SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, L"", 0, nullptr);
}

HFONT terminalFont(int height)
{
    LOGFONTW f{};
    f.lfHeight = -height;
    f.lfWeight = FW_NORMAL;
    f.lfCharSet = DEFAULT_CHARSET;
    f.lfQuality = CLEARTYPE_QUALITY;
    f.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    lstrcpynW(f.lfFaceName, L"Consolas", LF_FACESIZE);
    return CreateFontIndirectW(&f);
}

}  // namespace

TerminalPage::TerminalPage(Shell& shell, HWND parent, std::string station) : Page(shell), station_(std::move(station))
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_TABSTOP, 0, 0, 0, 0, parent, nullptr, instance(), this);
    // Called on the guest's thread, perhaps after this page has gone.
    terminal_ = std::make_shared<DisplayTerminal>([window = window_, posted = posted_] {
        if (!posted->exchange(true) && PostMessageW(window, WM_APP_SCREEN, 0, 0) == 0) *posted = false;
    });
    picture_ = terminal_->picture();
    dpi_ = dpiOf(parent);
    attach();
}

TerminalPage::~TerminalPage()
{
    DestroyWindow(window_);
    dropBitmap();
    if (font_ != nullptr) DeleteObject(font_);
}

std::wstring TerminalPage::title() const
{
    return isConsole() ? text(IDS_TAB_CONSOLE) : text(IDS_TAB_STATION, widen(station_));
}

void TerminalPage::attach()
{
    attachedAt_ = GetTickCount64();
    // Not queued: an installation is one long command.
    shell_.withTerminals([this](host::LocalTerminals& stations) {
        DisplayTerminal::attach(terminal_, stations, station_);
    });
}

void TerminalPage::refresh(const monitor::SessionStatus& status)
{
    constructed_ = status.constructed;
    microcodeCsp_ = status.microcodeCsp;
    // The station's session was replaced.
    if (status.open && !picture_.connected && GetTickCount64() - attachedAt_ >= 500) attach();
}

LRESULT CALLBACK TerminalPage::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<TerminalPage*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return self != nullptr && self->window_ != nullptr ? self->handle(message, wp, lp)
                                                       : DefWindowProcW(window, message, wp, lp);
}

LRESULT TerminalPage::handle(UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_APP_SCREEN: screenChanged(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_SIZE:
        dropBitmap();
        fittedRows_ = 0;
        redraw();
        return 0;
    case WM_SETFOCUS:
        SetTimer(window_, kBlinkTimer, std::max(GetCaretBlinkTime() == INFINITE ? 530u : GetCaretBlinkTime(), 200u), nullptr);
        blinkOn_ = true;
        redraw();
        return 0;
    case WM_KILLFOCUS:
        KillTimer(window_, kBlinkTimer);
        control_ = Control::None;
        blinkOn_ = true;
        redraw();
        return 0;
    case WM_TIMER:
        blinkOn_ = !blinkOn_;
        redraw();
        return 0;
    case WM_CHAR: character(static_cast<wchar_t>(wp)); return 0;
    case WM_LBUTTONDOWN:
        SetFocus(window_);
        control_ = Control::None;
        select(-1, -1);
        pressedAt_ = cellAt(lp);
        SetCapture(window_);
        return 0;
    case WM_MOUSEMOVE:
        if (pressedAt_ >= 0 && (wp & MK_LBUTTON) != 0) {
            const int at = cellAt(lp);
            if (at != pressedAt_ || hasSelection()) select(pressedAt_, at);
        }
        return 0;
    case WM_LBUTTONUP:
        if (pressedAt_ >= 0 && !hasSelection()) terminal_->pointTo(pressedAt_);
        pressedAt_ = -1;
        ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED: pressedAt_ = -1; return 0;
    case WM_CONTEXTMENU: contextMenu(lp); return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_TERMINAL_COPY: copy(); break;
        case IDM_TERMINAL_PASTE: paste(); break;
        case IDM_DISPLAY_RESET: resetDisplay(); break;
        default: break;
        }
        return 0;
    default: return DefWindowProcW(window_, message, wp, lp);
    }
}

// ---- keys ------------------------------------------------------------------------

bool TerminalPage::translate(MSG& m)
{
    if (m.hwnd != window_) return false;
    if (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) return keyDown(m.wParam, m.lParam);
    if ((m.message == WM_KEYUP || m.message == WM_SYSKEYUP) && m.wParam == VK_CONTROL) {
        const Control was = std::exchange(control_, Control::None);
        if (was != Control::None) terminal_->key(was == Control::Right ? Key::FieldExit : Key::Reset);
    }
    return false;
}

bool TerminalPage::keyDown(WPARAM key, LPARAM lp)
{
    if (key == VK_CONTROL) {
        if ((HIWORD(lp) & KF_REPEAT) == 0)
            control_ = (HIWORD(lp) & KF_EXTENDED) != 0 || down(VK_RCONTROL) ? Control::Right : Control::Left;
        return false;
    }
    control_ = Control::None;
    const bool control = down(VK_CONTROL), alt = down(VK_MENU);
    // Both is AltGr: a character.
    if (control && alt) return false;
    if (control) return controlKey(key);
    if (alt) return altKey(key);
    return plainKey(key, down(VK_SHIFT));
}

bool TerminalPage::controlKey(WPARAM key)
{
    switch (key) {
    case 'C':
    case VK_INSERT: copy(); return true;
    case 'V': paste(); return true;
    case 'P': terminal_->aid(Screen::kAidPrint); return true;
    case 'R': terminal_->key(Key::Reset); return true;
    case VK_RETURN: terminal_->key(Key::FieldExit); return true;
    default: return false;
    }
}

bool TerminalPage::altKey(WPARAM key)
{
    switch (key) {
    case VK_F1: terminal_->aid(Screen::kAidHelp); return true;
    case VK_INSERT: terminal_->key(Key::Dup); return true;
    case VK_END: terminal_->key(Key::EraseInput); return true;
    default: return false;
    }
}

bool TerminalPage::plainKey(WPARAM key, bool shift)
{
    if (key >= VK_F1 && key <= VK_F12) {
        terminal_->function(static_cast<int>(key - VK_F1) + 1 + (shift ? 12 : 0));
        return true;
    }
    if (shift && key == VK_INSERT) {
        paste();
        return true;
    }
    Key k = Key::None;
    switch (key) {
    case VK_RETURN:
        if (shift) k = Key::NewLine;
        else terminal_->aid(Screen::kAidEnter);
        break;
    case VK_PRIOR: terminal_->aid(Screen::kAidRollDown); break;
    case VK_NEXT: terminal_->aid(Screen::kAidRollUp); break;
    case VK_PAUSE: terminal_->aid(Screen::kAidClear); break;
    case VK_END: terminal_->endOfField(); break;
    case VK_ESCAPE: k = shift ? Key::SystemRequest : Key::Attention; break;
    case VK_TAB: k = shift ? Key::Backtab : Key::Tab; break;
    case VK_BACK: k = Key::Backspace; break;
    case VK_HOME: k = Key::Home; break;
    case VK_UP: k = Key::Up; break;
    case VK_DOWN: k = Key::Down; break;
    case VK_LEFT: k = Key::Left; break;
    case VK_RIGHT: k = Key::Right; break;
    case VK_INSERT: k = Key::Insert; break;
    case VK_DELETE: k = Key::Delete; break;
    case VK_ADD: k = Key::FieldPlus; break;
    case VK_SUBTRACT: k = Key::FieldMinus; break;
    default: return false;
    }
    if (k != Key::None) terminal_->key(k);
    return true;
}

void TerminalPage::character(wchar_t c)
{
    char32_t whole = c;
    if (c >= 0xD800 && c <= 0xDBFF) {
        highSurrogate_ = c;
        return;
    }
    if (c >= 0xDC00 && c <= 0xDFFF)
        whole = 0x10000 + ((static_cast<char32_t>(highSurrogate_) & 0x3FF) << 10) + (static_cast<char32_t>(c) & 0x3FF);
    if (whole >= 0x20 && !terminal_->type(whole)) MessageBeep(MB_OK);
}

// ---- the clipboard and the menu ------------------------------------------------------

void TerminalPage::copy()
{
    if (!hasSelection() || !OpenClipboard(window_)) return;
    const std::u16string s = terminal_->copy(selectedFrom_, selectedTo_);
    const std::size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    EmptyClipboard();
    if (HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        std::copy_n(reinterpret_cast<const char*>(s.c_str()), bytes, static_cast<char*>(GlobalLock(block)));
        GlobalUnlock(block);
        if (SetClipboardData(CF_UNICODETEXT, block) == nullptr) GlobalFree(block);
    }
    CloseClipboard();
    select(-1, -1);
}

void TerminalPage::paste()
{
    if (!OpenClipboard(window_)) return;
    std::u32string s;
    if (HGLOBAL block = GetClipboardData(CF_UNICODETEXT))
        if (const auto* p = static_cast<const wchar_t*>(GlobalLock(block))) {
            const std::size_t most = GlobalSize(block) / sizeof(wchar_t);
            for (std::size_t n = 0; n < most && p[n] != 0; ++n)
                // One for each pair: no station has such a character.
                if (p[n] < 0xDC00 || p[n] > 0xDFFF) s += static_cast<char32_t>(p[n]);
            GlobalUnlock(block);
        }
    CloseClipboard();
    terminal_->paste(s);
}

void TerminalPage::contextMenu(LPARAM at)
{
    POINT p{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
    if (p.x == -1 && p.y == -1) {
        const int cols = std::max(picture_.cols, 1);
        p = {left_ + picture_.cursor % cols * cellWidth_, top_ + (picture_.cursor / cols + 1) * cellHeight_};
        ClientToScreen(window_, &p);
    }
    HMENU menu = LoadMenuW(instance(), MAKEINTRESOURCEW(IDR_MENU_DISPLAY));
    const auto enable = [&](UINT id, bool on) { EnableMenuItem(menu, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED)); };
    enable(IDM_TERMINAL_COPY, hasSelection());
    enable(IDM_TERMINAL_PASTE, IsClipboardFormatAvailable(CF_UNICODETEXT) && !picture_.locked && !picture_.inhibited);
    enable(IDM_DISPLAY_RESET, constructed_ && !picture_.locked);
    TrackPopupMenu(GetSubMenu(menu, 0), TPM_RIGHTBUTTON, p.x, p.y, 0, window_, nullptr);
    DestroyMenu(menu);
}

void TerminalPage::resetDisplay()
{
    // The console is only repainted.
    if (isConsole() || askYesNo(shell_.window(), text(microcodeCsp_ ? IDS_DISPLAY_RESET_ASKS : IDS_DISPLAY_RESET, widen(station_))))
        shell_.command("reset station " + station_);
}

// ---- the mouse ---------------------------------------------------------------------

int TerminalPage::cellAt(LPARAM point) const
{
    if (cellWidth_ == 0 || cellHeight_ == 0 || picture_.cols == 0) return -1;
    const int col = std::clamp((GET_X_LPARAM(point) - left_) / cellWidth_, 0, picture_.cols - 1);
    const int row = std::clamp((GET_Y_LPARAM(point) - top_) / cellHeight_, 0, picture_.rows - 1);
    return row * picture_.cols + col;
}

void TerminalPage::select(int from, int to)
{
    if (from == selectedFrom_ && to == selectedTo_) return;
    selectedFrom_ = from;
    selectedTo_ = to;
    redraw();
}

// ---- drawing -----------------------------------------------------------------------

void TerminalPage::screenChanged()
{
    *posted_ = false;
    DisplayTerminal::Picture next = terminal_->picture();
    // A selection is of what was on the screen.
    const auto same = [](const DisplayTerminal::Cell& a, const DisplayTerminal::Cell& b) {
        return a.character == b.character && a.look == b.look;
    };
    if (hasSelection() && !std::equal(next.cells.begin(), next.cells.end(), picture_.cells.begin(), picture_.cells.end(), same))
        selectedFrom_ = selectedTo_ = pressedAt_ = -1;
    picture_ = std::move(next);
    if (terminal_->takeAlarm()) MessageBeep(MB_OK);
    blinkOn_ = true;
    redraw();
}

void TerminalPage::redraw()
{
    dirty_ = true;
    InvalidateRect(window_, nullptr, FALSE);
}

void TerminalPage::dpiChanged(int dpi)
{
    dpi_ = dpi;
    fittedRows_ = 0;
    redraw();
}

void TerminalPage::dropBitmap()
{
    if (bitmap_ != nullptr) DeleteObject(bitmap_);
    bitmap_ = nullptr;
}

void TerminalPage::paint()
{
    PAINTSTRUCT ps{};
    HDC screen = BeginPaint(window_, &ps);
    RECT r{};
    GetClientRect(window_, &r);
    if (r.right > 0 && r.bottom > 0) {
        if (bitmap_ == nullptr) {
            width_ = r.right;
            height_ = r.bottom;
            bitmap_ = CreateCompatibleBitmap(screen, width_, height_);
            dirty_ = true;
        }
        HDC memory = CreateCompatibleDC(screen);
        HGDIOBJ old = SelectObject(memory, bitmap_);
        if (std::exchange(dirty_, false)) render(memory);
        BitBlt(screen, 0, 0, width_, height_, memory, 0, 0, SRCCOPY);
        SelectObject(memory, old);
        DeleteDC(memory);
    }
    EndPaint(window_, &ps);
}

// The largest font whose rows, with the status line, and columns fit.
void TerminalPage::fitFont()
{
    if (font_ != nullptr && fittedRows_ == picture_.rows && fittedCols_ == picture_.cols) return;
    HDC dc = GetDC(window_);
    const int gap = std::max(2, MulDiv(4, dpi_, 96));
    int low = 4, high = std::max(5, height_ / std::max(picture_.rows, 1) + 1);
    const auto measure = [&](int size) {
        HFONT font = terminalFont(size);
        HGDIOBJ old = SelectObject(dc, font);
        TEXTMETRICW m{};
        GetTextMetricsW(dc, &m);
        SIZE wide{};
        GetTextExtentPoint32W(dc, L"MMMMMMMMMM", 10, &wide);
        SelectObject(dc, old);
        cellWidth_ = std::max<int>(1, (wide.cx + 9) / 10);
        cellHeight_ = std::max<int>(1, m.tmHeight);
        return font;
    };
    while (high - low > 1) {
        const int middle = (low + high) / 2;
        DeleteObject(measure(middle));
        const bool fits = cellWidth_ * picture_.cols <= width_ && cellHeight_ * (picture_.rows + 1) + gap <= height_;
        (fits ? low : high) = middle;
    }
    if (font_ != nullptr) DeleteObject(font_);
    font_ = measure(low);
    ReleaseDC(window_, dc);
    left_ = std::max(0, (width_ - cellWidth_ * picture_.cols) / 2);
    top_ = std::max(0, (height_ - cellHeight_ * (picture_.rows + 1) - gap) / 2);
    fittedRows_ = picture_.rows;
    fittedCols_ = picture_.cols;
}

void TerminalPage::render(HDC dc)
{
    fitFont();
    HGDIOBJ old = SelectObject(dc, font_);
    fill(dc, {0, 0, width_, height_}, kBackground);
    for (int row = 0; row < picture_.rows; ++row) {
        const auto cell = [&](int col) -> const DisplayTerminal::Cell& {
            return picture_.cells[static_cast<std::size_t>(row * picture_.cols + col)];
        };
        for (int first = 0, end = 0; first < picture_.cols; first = end) {
            for (end = first + 1; end < picture_.cols && cell(end).look == cell(first).look;) ++end;
            drawCells(dc, row, first, end - first);
        }
    }
    drawSelection(dc);
    drawCursor(dc);
    drawStatus(dc);
    SelectObject(dc, old);
}

void TerminalPage::drawCells(HDC dc, int row, int first, int count)
{
    const DisplayTerminal::Cell* cells = &picture_.cells[static_cast<std::size_t>(row * picture_.cols + first)];
    const DisplayTerminal::Look& look = cells->look;
    const COLORREF ink = colour(look.color);
    const RECT r{left_ + first * cellWidth_, top_ + row * cellHeight_, left_ + (first + count) * cellWidth_,
                 top_ + (row + 1) * cellHeight_};
    std::wstring s;
    for (int n = 0; n < count; ++n) s += look.blink && !blinkOn_ ? L' ' : static_cast<wchar_t>(cells[n].character);
    const std::vector<INT> widths(s.size(), cellWidth_);
    SetTextColor(dc, look.reverse ? kBackground : ink);
    SetBkColor(dc, look.reverse ? ink : kBackground);
    ExtTextOutW(dc, r.left, r.top, ETO_OPAQUE | ETO_CLIPPED, &r, s.c_str(), static_cast<UINT>(s.size()), widths.data());
    const int line = std::max(1, cellHeight_ / 16);
    if (look.underline) fill(dc, {r.left, r.bottom - line, r.right, r.bottom}, look.reverse ? kBackground : ink);
    if (look.separators)
        for (int n = 0; n < count; ++n) {
            const LONG x = r.left + n * cellWidth_;
            fill(dc, {x, r.bottom - cellHeight_ / 4, x + 1, r.bottom}, kSeparator);
        }
}

void TerminalPage::drawSelection(HDC dc)
{
    if (!hasSelection()) return;
    const auto rows = std::minmax({selectedFrom_ / picture_.cols, selectedTo_ / picture_.cols});
    const auto cols = std::minmax({selectedFrom_ % picture_.cols, selectedTo_ % picture_.cols});
    PatBlt(dc, left_ + cols.first * cellWidth_, top_ + rows.first * cellHeight_,
           (cols.second - cols.first + 1) * cellWidth_, (rows.second - rows.first + 1) * cellHeight_, DSTINVERT);
}

// A block, half as high in insert mode, and a frame without the focus.
void TerminalPage::drawCursor(HDC dc)
{
    if (!picture_.connected) return;
    RECT r{};
    r.left = left_ + picture_.cursor % picture_.cols * cellWidth_;
    r.top = top_ + picture_.cursor / picture_.cols * cellHeight_;
    r.right = r.left + cellWidth_;
    r.bottom = r.top + cellHeight_;
    if (GetFocus() != window_) {
        FrameRect(dc, &r, static_cast<HBRUSH>(GetStockObject(GRAY_BRUSH)));
        return;
    }
    if (picture_.inserting) r.top += cellHeight_ / 2;
    if (blinkOn_) InvertRect(dc, &r);
}

void TerminalPage::drawStatus(HDC dc)
{
    const int right = left_ + picture_.cols * cellWidth_;
    const int top = top_ + picture_.rows * cellHeight_ + std::max(2, MulDiv(4, dpi_, 96));
    fill(dc, {left_, top - 2, right, top - 1}, kStatusLine);
    SetBkColor(dc, kBackground);
    SetTextColor(dc, kStatusText);
    const auto put = [&](int col, const std::wstring& s) {
        const std::vector<INT> widths(s.size(), cellWidth_);
        ExtTextOutW(dc, left_ + col * cellWidth_, top, 0, nullptr, s.c_str(), static_cast<UINT>(s.size()), widths.data());
    };
    put(1, text(picture_.locked       ? IDS_TERMINAL_LOCKED
                : !picture_.connected ? IDS_TERMINAL_OFFLINE
                : picture_.error      ? IDS_TERMINAL_ERROR
                : picture_.inhibited  ? IDS_TERMINAL_SYSTEM
                                      : IDS_TERMINAL_READY));
    if (picture_.inserting) put(20, text(IDS_TERMINAL_INSERT));
    if (picture_.messageWaiting) put(32, text(IDS_TERMINAL_MESSAGE));
    wchar_t position[16];
    wsprintfW(position, L"%02d/%03d", picture_.cursor / picture_.cols + 1, picture_.cursor % picture_.cols + 1);
    put(picture_.cols - 7, position);
}

}  // namespace sim36::gui
