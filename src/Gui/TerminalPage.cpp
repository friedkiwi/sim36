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

// The toolbar's keys.  SSP's displays have Cancel on command key 19.
struct BarKey {
    int id;
    UINT name;
    StationKey key;
};
constexpr BarKey kBarKeys[] = {
    {IDM_KEY_ATTENTION, IDS_BAR_ATTENTION, StationKey::Attention},
    {IDM_KEY_SYSTEM_REQUEST, IDS_BAR_SYSTEM_REQUEST, StationKey::SystemRequest},
    {IDM_KEY_RESET, IDS_BAR_RESET, StationKey::ErrorReset},
    {IDM_KEY_FIELD_EXIT, IDS_BAR_FIELD_EXIT, StationKey::FieldExit},
    {IDM_KEY_CANCEL, IDS_BAR_CANCEL, static_cast<StationKey>(static_cast<int>(StationKey::Function1) + 18)},
};

void fill(HDC dc, const RECT& r, COLORREF c)
{
    SetBkColor(dc, c);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, L"", 0, nullptr);
}

HFONT terminalFont(const std::wstring& face, int height)
{
    LOGFONTW f{};
    f.lfHeight = -height;
    f.lfWeight = FW_NORMAL;
    f.lfCharSet = DEFAULT_CHARSET;
    f.lfQuality = CLEARTYPE_QUALITY;
    f.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    lstrcpynW(f.lfFaceName, face.c_str(), LF_FACESIZE);
    return CreateFontIndirectW(&f);
}

int CALLBACK foundFont(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM there)
{
    *reinterpret_cast<bool*>(there) = true;
    return 0;
}

}  // namespace

TerminalPage::TerminalPage(Shell& shell, HWND parent, std::string station, StationSettings settings)
    : Page(shell), station_(std::move(station)), settings_(std::move(settings))
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_TABSTOP | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, nullptr, instance(), this);
    // Called on the guest's thread, perhaps after this page has gone.
    terminal_ = std::make_shared<DisplayTerminal>([window = window_, posted = posted_] {
        if (!posted->exchange(true) && PostMessageW(window, WM_APP_SCREEN, 0, 0) == 0) *posted = false;
    });
    picture_ = terminal_->picture();
    dpi_ = dpiOf(parent);
    createBar();
    attach();
}

TerminalPage::~TerminalPage()
{
    DestroyWindow(window_);
    dropBitmap();
    if (font_ != nullptr) DeleteObject(font_);
    if (codeFont_ != nullptr) DeleteObject(codeFont_);
    DeleteObject(barFont_);
}

void TerminalPage::createBar()
{
    bar_ = CreateWindowExW(0, TOOLBARCLASSNAMEW, L"",
                           WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | CCS_NODIVIDER | CCS_NORESIZE | CCS_NOPARENTALIGN,
                           0, 0, 0, 0, window_, nullptr, instance(), nullptr);
    SendMessageW(bar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(bar_, TB_SETBITMAPSIZE, 0, MAKELPARAM(0, 0));
    for (const BarKey& k : kBarKeys) {
        const std::wstring name = text(k.name);
        TBBUTTON t{};
        t.iBitmap = I_IMAGENONE;
        t.idCommand = k.id;
        t.fsStyle = BTNS_AUTOSIZE | BTNS_SHOWTEXT;
        t.iString = reinterpret_cast<INT_PTR>(name.c_str());
        SendMessageW(bar_, TB_ADDBUTTONSW, 1, reinterpret_cast<LPARAM>(&t));
    }
    barFont();
}

void TerminalPage::barFont()
{
    HFONT old = barFont_;
    barFont_ = messageFont(dpi_);
    SendMessageW(bar_, WM_SETFONT, reinterpret_cast<WPARAM>(barFont_), TRUE);
    SendMessageW(bar_, TB_SETPADDING, 0, MAKELPARAM(MulDiv(12, dpi_, 96), MulDiv(6, dpi_, 96)));
    SendMessageW(bar_, TB_AUTOSIZE, 0, 0);
    if (old != nullptr) DeleteObject(old);
    barHeight_ = HIWORD(SendMessageW(bar_, TB_GETBUTTONSIZE, 0, 0)) + MulDiv(4, dpi_, 96);
    RECT r{};
    GetClientRect(window_, &r);
    MoveWindow(bar_, 0, 0, r.right, barHeight_, TRUE);
}

void TerminalPage::updateBar()
{
    const bool on = picture_.connected && !picture_.locked;
    for (const BarKey& k : kBarKeys)
        if ((SendMessageW(bar_, TB_ISBUTTONENABLED, static_cast<WPARAM>(k.id), 0) != 0) != on)
            SendMessageW(bar_, TB_ENABLEBUTTON, static_cast<WPARAM>(k.id), MAKELPARAM(on, 0));
}

void TerminalPage::setSettings(StationSettings settings)
{
    if (settings == settings_) return;
    settings_ = std::move(settings);
    reader_.reset();
    fittedRows_ = 0;
    redraw();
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
    case WM_ERASEBKGND:
        // The toolbar has its background from here.
        if (WindowFromDC(reinterpret_cast<HDC>(wp)) != window_) {
            RECT r{};
            GetClientRect(bar_, &r);
            FillRect(reinterpret_cast<HDC>(wp), &r, GetSysColorBrush(COLOR_BTNFACE));
        }
        return 1;
    case WM_PAINT: paint(); return 0;
    case WM_SIZE:
        MoveWindow(bar_, 0, 0, LOWORD(lp), barHeight_, TRUE);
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
        reader_.reset();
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
        reader_.reset();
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
        for (const BarKey& k : kBarKeys)
            if (LOWORD(wp) == k.id) {
                SetFocus(window_);
                reader_.reset();
                perform(k.key);
                return 0;
            }
        switch (LOWORD(wp)) {
        case IDM_TERMINAL_COPY: copy(); break;
        case IDM_TERMINAL_PASTE: paste(); break;
        case IDM_DISPLAY_RESET: resetDisplay(); break;
        case IDM_MACHINE_STATIONS: PostMessageW(shell_.window(), WM_COMMAND, IDM_MACHINE_STATIONS, 0); break;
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
    // Letting the Menu key go would open the menu.
    if (m.message == WM_KEYUP && m.wParam == VK_APPS) return settings_.keys.find({VK_APPS}) != StationKey::None;
    const std::optional<KeyChord> chord = reader_.read(m);
    const StationKey key = chord ? settings_.keys.find(*chord) : StationKey::None;
    if (key != StationKey::None) perform(key);
    // DisplayWrite/36's own keys: "ALT B-Y" in its legend.
    else if (!chord || !chord->alt || chord->code < 'A' || chord->code > 'Z' ||
             !terminal_->textFunction(static_cast<char>(chord->code)))
        return false;
    // Windows must see that Alt was not pressed alone: letting it go would
    // open the menu.
    if (chord->alt) DefWindowProcW(m.hwnd, m.message, m.wParam, m.lParam);
    return true;
}

void TerminalPage::perform(StationKey key)
{
    using K = StationKey;
    if (key >= K::Function1) {
        terminal_->function(static_cast<int>(key) - static_cast<int>(K::Function1) + 1);
        return;
    }
    switch (key) {
    case K::Enter: terminal_->aid(Screen::kAidEnter); break;
    case K::Help: terminal_->aid(Screen::kAidHelp); break;
    case K::Print: terminal_->aid(Screen::kAidPrint); break;
    case K::Clear: terminal_->aid(Screen::kAidClear); break;
    case K::RollUp: terminal_->aid(Screen::kAidRollUp); break;
    case K::RollDown: terminal_->aid(Screen::kAidRollDown); break;
    case K::EndOfField: terminal_->endOfField(); break;
    case K::FieldExit: terminal_->key(Key::FieldExit); break;
    case K::FieldPlus: terminal_->key(Key::FieldPlus); break;
    case K::FieldMinus: terminal_->key(Key::FieldMinus); break;
    case K::ErrorReset: terminal_->key(Key::Reset); break;
    case K::Attention: terminal_->key(Key::Attention); break;
    case K::SystemRequest: terminal_->key(Key::SystemRequest); break;
    case K::Home: terminal_->key(Key::Home); break;
    case K::Tab: terminal_->key(Key::Tab); break;
    case K::Backtab: terminal_->key(Key::Backtab); break;
    case K::NewLine: terminal_->key(Key::NewLine); break;
    case K::Up: terminal_->key(Key::Up); break;
    case K::Down: terminal_->key(Key::Down); break;
    case K::Left: terminal_->key(Key::Left); break;
    case K::Right: terminal_->key(Key::Right); break;
    case K::Insert: terminal_->key(Key::Insert); break;
    case K::Delete: terminal_->key(Key::Delete); break;
    case K::Backspace: terminal_->key(Key::Backspace); break;
    case K::Dup: terminal_->key(Key::Dup); break;
    case K::EraseInput: terminal_->key(Key::EraseInput); break;
    case K::Copy: copy(); break;
    case K::Paste: paste(); break;
    default: break;
    }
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
    if (whole >= 0x20 && !terminal_->type(whole)) beep();
}

void TerminalPage::beep() const
{
    if (settings_.alarm && !quiet_) MessageBeep(MB_OK);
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
    updateBar();
    if (terminal_->takeAlarm()) beep();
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
    barFont();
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

COLORREF TerminalPage::colour(std::size_t which) const
{
    const uint32_t c = settings_.colours[which];
    return RGB(c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF);
}

COLORREF TerminalPage::faint(Color color, int percent) const
{
    const COLORREF a = colour(static_cast<std::size_t>(color)), b = background();
    const auto mix = [percent](int x, int y) { return (x * percent + y * (100 - percent)) / 100; };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

// The largest font whose rows, with the status line, and columns fit, or the
// size chosen when that is smaller.
void TerminalPage::fitFont()
{
    if (font_ != nullptr && fittedRows_ == picture_.rows && fittedCols_ == picture_.cols) return;
    HDC dc = GetDC(window_);
    const int gap = std::max(2, MulDiv(4, dpi_, 96));
    const std::wstring face = widen(settings_.chosenFont([dc](const std::string& name) {
        LOGFONTW f{};
        f.lfCharSet = DEFAULT_CHARSET;
        lstrcpynW(f.lfFaceName, widen(name).c_str(), LF_FACESIZE);
        bool there = false;
        EnumFontFamiliesExW(dc, &f, foundFont, reinterpret_cast<LPARAM>(&there), 0);
        return there;
    }));
    int low = 4, high = std::max(5, height_ / std::max(picture_.rows, 1) + 1);
    const auto measure = [&](int size) {
        HFONT font = terminalFont(face, size);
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
        const bool fits = cellWidth_ * picture_.cols <= width_ && cellHeight_ * (picture_.rows + 1) + gap <= height_ - barHeight_;
        (fits ? low : high) = middle;
    }
    if (font_ != nullptr) DeleteObject(font_);
    if (settings_.points != 0) low = std::min(low, MulDiv(settings_.points, dpi_, 72));
    font_ = measure(low);
    if (codeFont_ != nullptr) DeleteObject(codeFont_);
    codeFont_ = terminalFont(face, std::max(4, cellHeight_ * 3 / 5));
    ReleaseDC(window_, dc);
    left_ = std::max(0, (width_ - cellWidth_ * picture_.cols) / 2);
    top_ = barHeight_ + std::max(0, (height_ - barHeight_ - cellHeight_ * (picture_.rows + 1) - gap) / 2);
    fittedRows_ = picture_.rows;
    fittedCols_ = picture_.cols;
}

void TerminalPage::render(HDC dc)
{
    fitFont();
    HGDIOBJ old = SelectObject(dc, font_);
    fill(dc, {0, 0, width_, height_}, background());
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
    const COLORREF ink = colour(static_cast<std::size_t>(look.color));
    const RECT r{left_ + first * cellWidth_, top_ + row * cellHeight_, left_ + (first + count) * cellWidth_,
                 top_ + (row + 1) * cellHeight_};
    std::wstring s;
    for (int n = 0; n < count; ++n) s += look.blink && !blinkOn_ ? L' ' : static_cast<wchar_t>(cells[n].character);
    const std::vector<INT> widths(s.size(), cellWidth_);
    SetTextColor(dc, look.reverse ? background() : ink);
    SetBkColor(dc, look.reverse ? ink : background());
    ExtTextOutW(dc, r.left, r.top, ETO_OPAQUE | ETO_CLIPPED, &r, s.c_str(), static_cast<UINT>(s.size()), widths.data());
    for (int n = 0; n < count; ++n)
        if (cells[n].code != 0) drawCode(dc, r.left + n * cellWidth_, r.top, cells[n].code);
    const int line = std::max(1, cellHeight_ / 16);
    if (look.underline) fill(dc, {r.left, r.bottom - line, r.right, r.bottom}, look.reverse ? background() : ink);
    if (look.separators && settings_.separators)
        for (int n = 0; n < count; ++n) {
            const LONG x = r.left + n * cellWidth_;
            fill(dc, {x, r.bottom - cellHeight_ / 4, x + 1, r.bottom}, faint(Color::Turquoise, 45));
        }
}

// One digit above the other, in the colours set.
void TerminalPage::drawCode(HDC dc, int x, int y, uint8_t code) const
{
    HGDIOBJ old = SelectObject(dc, codeFont_);
    const UINT align = SetTextAlign(dc, TA_CENTER | TA_BASELINE);
    const int mode = SetBkMode(dc, TRANSPARENT);
    const wchar_t digits[] = {L"0123456789ABCDEF"[code >> 4], L"0123456789ABCDEF"[code & 0x0F]};
    for (int n = 0; n < 2; ++n) ExtTextOutW(dc, x + cellWidth_ / 2, y + (n + 1) * cellHeight_ / 2 - 1, 0, nullptr, &digits[n], 1, nullptr);
    SetBkMode(dc, mode);
    SetTextAlign(dc, align);
    SelectObject(dc, old);
}

void TerminalPage::drawSelection(HDC dc)
{
    if (!hasSelection()) return;
    const auto rows = std::minmax({selectedFrom_ / picture_.cols, selectedTo_ / picture_.cols});
    const auto cols = std::minmax({selectedFrom_ % picture_.cols, selectedTo_ % picture_.cols});
    PatBlt(dc, left_ + cols.first * cellWidth_, top_ + rows.first * cellHeight_,
           (cols.second - cols.first + 1) * cellWidth_, (rows.second - rows.first + 1) * cellHeight_, DSTINVERT);
}

// A block or a line, half a cell high in insert mode, and a frame without the focus.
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
    else if (!settings_.blockCursor) r.top = r.bottom - std::max(2, cellHeight_ / 8);
    if (blinkOn_ || !settings_.blinkingCursor) InvertRect(dc, &r);
}

void TerminalPage::drawStatus(HDC dc)
{
    const int right = left_ + picture_.cols * cellWidth_;
    const int top = top_ + picture_.rows * cellHeight_ + std::max(2, MulDiv(4, dpi_, 96));
    fill(dc, {left_, top - 2, right, top - 1}, faint(Color::Turquoise, 40));
    SetBkColor(dc, background());
    SetTextColor(dc, faint(Color::Turquoise, 75));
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
