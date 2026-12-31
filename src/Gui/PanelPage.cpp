#include "Gui/PanelPage.h"

#include <algorithm>
#include <memory>

#include "Gui/Segments.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36Panel";
constexpr ULONGLONG kPollMilliseconds = 200;
// A code stays at least this long, less than the window's refresh timer.
constexpr ULONGLONG kCodeMilliseconds = 200;

// The panel's face, in its own units.
constexpr int kWidth = 900, kHeight = 400;
constexpr int kFaceWidth = 770, kFaceHeight = 380, kTop = 10;
constexpr RECT kGlassAt{402, 168, 274, 68};   // x, y, width, height
constexpr RECT kInUseAt{684, 60, 30, 13};
constexpr int kKeysAt = 300, kKeyWidth = 60, kKeyHeight = 20;

constexpr COLORREF kCabinet = RGB(226, 221, 206), kFace = RGB(203, 196, 176), kPale = RGB(219, 213, 196);
constexpr COLORREF kEdge = RGB(150, 143, 124), kText = RGB(38, 38, 38), kKey = RGB(52, 55, 62), kGlass = RGB(24, 4, 6);
constexpr COLORREF kRedDark = RGB(104, 38, 44), kRedLit = RGB(255, 48, 36);
constexpr COLORREF kGreenDark = RGB(74, 116, 108), kGreenLit = RGB(70, 240, 150);

struct Button {
    int id;
    UINT name;
    RECT at;   // x, y, width, height
};
constexpr Button kPlaces[] = {
    {IDC_PANEL_SWITCH, IDS_PANEL_SWITCH, {46, 40, 72, 72}},
    {IDC_PANEL_POWER, IDS_PANEL_POWER, {256, 40, 62, 62}},
    {IDC_PANEL_SELECT, IDS_PANEL_SELECT, {262, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_START, IDS_PANEL_START, {332, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_INPUT_FIRST, IDS_PANEL_INPUT, {404, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_INPUT_FIRST + 1, IDS_PANEL_INPUT, {473, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_INPUT_FIRST + 2, IDS_PANEL_INPUT, {542, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_INPUT_FIRST + 3, IDS_PANEL_INPUT, {611, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_DISPLAY, IDS_PANEL_DISPLAY, {684, kKeysAt, kKeyWidth, kKeyHeight}},
    {IDC_PANEL_SLOT, IDS_PANEL_SLOT, {790, 10, 100, 380}},
};

bool same(const std::optional<monitor::PanelState>& a, const std::optional<monitor::PanelState>& b)
{
    if (a.has_value() != b.has_value()) return false;
    return !a || (a->card == b->card && a->function == b->function && a->key == b->key && a->display == b->display &&
                  a->asked == b->asked && a->lights == b->lights);
}

HFONT panelFont(int pixels, int weight)
{
    return CreateFontW(-std::max(pixels, 1), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

void fill(HDC dc, const RECT& r, COLORREF colour)
{
    SetDCBrushColor(dc, colour);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void rounded(HDC dc, const RECT& r, int corner, COLORREF inside, COLORREF edge)
{
    SetDCBrushColor(dc, inside);
    SetDCPenColor(dc, edge);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, corner, corner);
}

}  // namespace

PanelPage::PanelPage(Shell& shell, HWND parent, std::function<void(const std::wstring&)> digits)
    : Page(shell), digits_(std::move(digits))
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, nullptr,
                              instance(), this);
    tips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP, 0, 0, 0, 0, window_,
                            nullptr, instance(), nullptr);
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        const Button& b = kPlaces[i];
        std::wstring name = b.name == IDS_PANEL_INPUT
                                ? text(b.name, std::to_wstring(b.id - IDC_PANEL_INPUT_FIRST + 1))
                                : text(b.name);
        buttons_[i] = CreateWindowExW(0, WC_BUTTONW, name.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0,
                                      0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(b.id)), instance(),
                                      nullptr);
        TTTOOLINFOW tip{};
        tip.cbSize = sizeof tip;
        tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tip.hwnd = window_;
        tip.uId = reinterpret_cast<UINT_PTR>(buttons_[i]);
        tip.lpszText = name.data();
        SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
    }
    monitor_ = std::make_unique<MonitorPage>(shell, window_);
    ShowWindow(monitor_->window(), SW_SHOW);
    update();
}

PanelPage::~PanelPage()
{
    monitor_.reset();
    DestroyWindow(window_);
    DeleteObject(labels_);
    DeleteObject(words_);
}

RECT PanelPage::place(int x, int y, int width, int height) const
{
    return {left_ + at(x), at(y), left_ + at(x + width), at(y + height)};
}

void PanelPage::makeFonts()
{
    if (labels_ != nullptr) DeleteObject(labels_);
    if (words_ != nullptr) DeleteObject(words_);
    labels_ = panelFont(at(15), FW_NORMAL);
    words_ = panelFont(at(20), FW_NORMAL);
}

// The panel takes the upper half at most and keeps its shape; the monitor has
// the rest.
void PanelPage::layout()
{
    RECT r{};
    GetClientRect(window_, &r);
    const int before = scale_;
    scale_ = std::max(1, std::min(MulDiv(r.right, 1000, kWidth), MulDiv(r.bottom, 500, kHeight)));
    left_ = std::max(0, (static_cast<int>(r.right) - at(kWidth)) / 2);
    height_ = at(kHeight);
    if (before != scale_ || labels_ == nullptr) makeFonts();
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        const RECT& p = kPlaces[i].at;
        const RECT b = place(p.left, p.top, p.right, p.bottom);
        MoveWindow(buttons_[i], b.left, b.top, b.right - b.left, b.bottom - b.top, FALSE);
    }
    const int gap = scaled(window_, 4);
    MoveWindow(monitor_->window(), 0, height_ + gap, r.right, std::max(0, static_cast<int>(r.bottom) - height_ - gap),
               TRUE);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void PanelPage::dpiChanged(int dpi)
{
    monitor_->dpiChanged(dpi);
    layout();
}

LRESULT CALLBACK PanelPage::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<PanelPage*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    // Until the monitor is there the page is being made or destroyed.
    if (self == nullptr || self->monitor_ == nullptr) return DefWindowProcW(window, message, wp, lp);
    return self->handle(message, wp, lp);
}

LRESULT PanelPage::handle(UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_SIZE: layout(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_DRAWITEM: drawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); return TRUE;
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED) clicked(LOWORD(wp));
        return 0;
    default: return DefWindowProcW(window_, message, wp, lp);
    }
}

void PanelPage::clicked(int id)
{
    if (id == IDC_PANEL_SLOT) {
        SendMessageW(shell_.window(), WM_COMMAND, status_.diskette.empty() ? IDM_DISKETTE_INSERT : IDM_DISKETTE_EJECT, 0);
        return;
    }
    // An operator's press is on what the panel shows now.
    const int function = panel_.function();
    const bool card = state_ && state_->card;
    switch (id) {
    case IDC_PANEL_POWER: act(panel_.power()); break;
    case IDC_PANEL_SWITCH: {
        const FrontPanel::Action action = panel_.turnKey();
        const bool service = panel_.turnedToService();
        act(action, service ? "set panel key service" : "set panel key normal");
        // For the next machine.
        shell_.poll([service](monitor::SimulatorSession& session) { session.setPanelSwitch(service); },
                    nullptr);
        break;
    }
    case IDC_PANEL_SELECT: act(panel_.select(), "press panel select"); break;
    case IDC_PANEL_START:
        // Without the panel's own program, C to E take the digits with Enter.
        act(panel_.start(), !card && function >= 0xC ? "press panel enter" : "press panel start");
        break;
    case IDC_PANEL_DISPLAY: shell_.command("press panel display"); break;
    default:
        if (id >= IDC_PANEL_INPUT_FIRST && id < IDC_PANEL_INPUT_FIRST + 4) {
            const int key = id - IDC_PANEL_INPUT_FIRST + 1;
            act(panel_.input(key), "press panel input " + std::to_string(key));
        }
        break;
    }
    update();
}

void PanelPage::act(FrontPanel::Action action, const std::string& command)
{
    using Action = FrontPanel::Action;
    switch (action) {
    case Action::None: break;
    case Action::PowerOn:
    case Action::Ipl: {
        const bool service = action == Action::PowerOn;
        shell_.startMachine([service](monitor::SimulatorSession& session) { session.panelPowerOn(service); });
        break;
    }
    case Action::PowerOff: shell_.command("reset"); break;
    case Action::Load: load(); break;
    case Action::Reset:
        if (!status_.constructed) break;
        panel_.resetting();
        shell_.run([](monitor::SimulatorSession& session) { session.execute("reset"); },
                   [this](const Shell::Result& result) {
                       refresh(shell_.controller().status());
                       panel_.resetEnded();
                       if (!result.error.empty()) showError(shell_.window(), failureText(result));
                   });
        break;
    case Action::Start: shell_.command("start"); break;
    case Action::Core: shell_.command(command); break;
    }
}

// Function 1 to 3.  A running machine is stopped first, as on the real panel;
// here that is asked.
void PanelPage::load()
{
    const std::string option = panel_.option();
    if (status_.running) {
        if (!askYesNo(shell_.window(), text(IDS_EXIT_RUNNING))) return;
        shell_.command("stop");
    }
    if (panel_.core()) {
        if (!option.empty()) shell_.command("set panel data " + option);
        shell_.command("press panel load");
        return;
    }
    const int function = panel_.function();
    shell_.startMachine([function](monitor::SimulatorSession& session) { session.panelLoad(function); });
}

void PanelPage::label(HDC dc, UINT id, int x, int y, int width) const
{
    RECT r = place(x, y, width, 40);
    DrawTextW(dc, text(id).c_str(), -1, &r, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX | DT_NOCLIP);
}

void PanelPage::paint()
{
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window_, &ps);
    RECT r{};
    GetClientRect(window_, &r);
    HDC memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, std::max(1L, r.right), std::max(1L, r.bottom));
    if (memory != nullptr && bitmap != nullptr) {
        HGDIOBJ before = SelectObject(memory, bitmap);
        FillRect(memory, &r, GetSysColorBrush(COLOR_BTNFACE));
        drawPanel(memory);
        BitBlt(dc, 0, 0, r.right, r.bottom, memory, 0, 0, SRCCOPY);
        SelectObject(memory, before);
    }
    if (bitmap != nullptr) DeleteObject(bitmap);
    if (memory != nullptr) DeleteDC(memory);
    EndPaint(window_, &ps);
}

void PanelPage::drawPanel(HDC dc) const
{
    RECT all{};
    GetClientRect(window_, &all);
    all.bottom = height_;
    fill(dc, all, kCabinet);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
    HGDIOBJ oldFont = SelectObject(dc, labels_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, kText);
    rounded(dc, place(5, kTop, kFaceWidth, kFaceHeight), at(24), kFace, kEdge);
    for (const RECT& strip : {place(400, 22, 276, 34), place(400, 80, 276, 30), place(256, 246, 142, 44),
                              place(400, 246, 276, 44), place(680, 246, 72, 44)})
        fill(dc, strip, kPale);

    label(dc, IDS_PANEL_NORMAL, 58, 16, 70);
    label(dc, IDS_PANEL_SERVICE, 57, 114, 70);
    label(dc, IDS_PANEL_POWER_ON, 326, 26, 60);
    label(dc, IDS_PANEL_FUNCTION, 262, 146, 80);
    label(dc, IDS_PANEL_SELECT, 262, 249, 66);
    label(dc, IDS_PANEL_START, 332, 249, 66);
    label(dc, IDS_PANEL_INPUT_KEYS, 406, 249, 120);
    label(dc, IDS_PANEL_DISPLAY, 686, 249, 66);

    const std::array<bool, 4> on = panel_.lights();
    const bool test = panel_.lampTest();
    const struct {
        UINT name;
        int x, nameY, lightY;
        bool red, lit;
    } lights[] = {
        {0, 326, 0, 66, false, panel_.powered()},
        {IDS_PANEL_TEMP, 404, 28, 60, true, test},
        {IDS_PANEL_VOLTAGE, 474, 28, 60, true, test},
        {IDS_PANEL_CURRENT, 544, 28, 60, true, test},
        {IDS_PANEL_CONSOLE, 404, 86, 116, true, on[0]},
        {IDS_PANEL_PROGRAM, 474, 86, 116, true, on[1]},
        {IDS_PANEL_PROCESSOR, 544, 86, 116, true, on[2]},
        {IDS_PANEL_IN_USE, kInUseAt.left, 20, kInUseAt.top, false, panel_.disketteInUse()},
        {IDS_PANEL_OUTPUT, 684, 150, 192, false, on[3]},
    };
    for (const auto& l : lights) {
        if (l.name != 0) label(dc, l.name, l.x, l.nameY, 80);
        const COLORREF colour = l.red ? (l.lit ? kRedLit : kRedDark) : (l.lit ? kGreenLit : kGreenDark);
        rounded(dc, place(l.x, l.lightY, kInUseAt.right, kInUseAt.bottom), at(3), colour, kEdge);
    }

    const int function = test ? 8 : panel_.function();
    drawSegments(dc, place(262, 168, 44, 68), std::wstring(1, L" 123456789ABCDEF"[function & 0xF]));
    const std::wstring shown = digits();
    const RECT glass = place(kGlassAt.left, kGlassAt.top, kGlassAt.right, kGlassAt.bottom);
    fill(dc, glass, kGlass);
    if (shown.size() <= 4) {
        drawSegments(dc, place(430, 168, 218, 68), shown);
    } else {
        // What the modelled panel says can be longer than four digits.
        RECT words = glass;
        InflateRect(&words, -at(6), -at(4));
        SelectObject(dc, words_);
        SetTextColor(dc, kRedLit);
        DrawTextW(dc, shown.c_str(), -1, &words, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, labels_);
        SetTextColor(dc, kText);
    }

    label(dc, IDS_PANEL_FUNCTION, 22, 138, 80);
    for (int f = 1; f <= 0xE; ++f) {
        const int y = 156 + (f - 1) * 16;
        RECT digit = place(22, y, 14, 18), name = place(40, y, 214, 18);
        const std::wstring one(1, L"0123456789AbCdE"[f]);
        DrawTextW(dc, one.c_str(), 1, &digit, DT_RIGHT | DT_NOPREFIX | DT_NOCLIP);
        DrawTextW(dc, text(static_cast<UINT>(IDS_PANEL_FUNCTION_FIRST + f - 1)).c_str(), -1, &name,
                  DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS | DT_NOCLIP);
    }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

void PanelPage::drawButton(const DRAWITEMSTRUCT& item) const
{
    HDC dc = item.hDC;
    const RECT r = item.rcItem;
    const bool down = (item.itemState & ODS_SELECTED) != 0;
    const bool off = (item.itemState & ODS_DISABLED) != 0;
    const int width = r.right, height = r.bottom;
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
    fill(dc, r, item.CtlID == IDC_PANEL_SLOT ? kCabinet : kFace);
    const auto unit = [this](int n) { return at(n); };
    if (item.CtlID == IDC_PANEL_SLOT) {
        // The slot, its latch across it, and an edge of the diskette in it.
        const auto box = [&](int x, int y, int w, int h, int corner, COLORREF inside, COLORREF edge) {
            rounded(dc, RECT{unit(x), unit(y), unit(x + w), unit(y + h)}, unit(corner), inside, edge);
        };
        box(26, 2, 48, 374, 20, kFace, kEdge);
        box(6, 214, 88, 90, 20, kFace, kEdge);
        fill(dc, RECT{unit(27), unit(216), unit(73), unit(302)}, kFace);
        box(40, 16, 20, 346, 6, RGB(16, 18, 26), kEdge);
        box(18, 228, 64, 62, 6, RGB(16, 18, 26), kEdge);
        if (!status_.diskette.empty()) fill(dc, RECT{unit(46), unit(20), unit(54), unit(358)}, RGB(96, 100, 110));
        const int latch = status_.diskette.empty() ? 12 : 41;
        box(latch, 222, 18, 74, 6, down ? RGB(70, 74, 84) : kKey, RGB(16, 18, 26));
    } else if (item.CtlID == IDC_PANEL_POWER) {
        SetDCBrushColor(dc, down ? RGB(214, 206, 180) : RGB(240, 234, 214));
        SetDCPenColor(dc, RGB(90, 84, 70));
        Ellipse(dc, 1, 1, width - 1, height - 1);
    } else if (item.CtlID == IDC_PANEL_SWITCH) {
        SetDCBrushColor(dc, RGB(178, 182, 186));
        SetDCPenColor(dc, RGB(90, 84, 70));
        Ellipse(dc, 1, 1, width - 1, height - 1);
        // The key points up at Normal, down at Service.
        const bool service = panel_.service();
        const int middle = height / 2, tip = service ? height - unit(8) : unit(8);
        const RECT bow{width / 2 - unit(5), std::min(middle, tip), width / 2 + unit(5), std::max(middle, tip)};
        fill(dc, bow, off ? RGB(120, 124, 128) : RGB(60, 62, 66));
        SetDCBrushColor(dc, off ? RGB(120, 124, 128) : RGB(60, 62, 66));
        Ellipse(dc, width / 2 - unit(9), middle - unit(9), width / 2 + unit(9), middle + unit(9));
    } else {
        rounded(dc, RECT{0, 0, width, height}, unit(5), off ? RGB(128, 126, 118) : down ? RGB(84, 88, 98) : kKey,
                RGB(24, 26, 30));
    }
    if ((item.itemState & ODS_FOCUS) != 0) {
        RECT f = r;
        InflateRect(&f, -unit(3), -unit(3));
        DrawFocusRect(dc, &f);
    }
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

void PanelPage::refresh(const monitor::SessionStatus& status)
{
    const ULONGLONG now = GetTickCount64();
    const bool changed = status_.open != status.open || status_.constructed != status.constructed || status_.running != status.running ||
                         status_.poweredOff != status.poweredOff || status_.diskette != status.diskette || status_.programCheck != status.programCheck ||
                         status_.processorCheck != status.processorCheck;
    const int before = status_.src;
    status_ = status;
    // An IPL goes through codes faster than they can be read, and the timer
    // and every finished poll bring one.
    if (!changed && status.running && now - codeAt_ < kCodeMilliseconds) status_.src = before;
    if (status_.src != before) codeAt_ = now;
    panel_.follow(status_, state_);
    panel_.noteDiskette(status_.disketteRequests, now);
    if (changed) update();
    else showDigits();
    showInUse();
    if (!status.constructed || !status.microcodeCsp) {
        show(std::nullopt);
        return;
    }
    // Every finished poll refreshes the page again, so the clock decides.
    if (polling_ || now - polled_ < kPollMilliseconds) return;
    polling_ = true;
    polled_ = now;
    auto state = std::make_shared<std::optional<monitor::PanelState>>();
    shell_.poll([state](monitor::SimulatorSession& session) { *state = session.panelState(); },
                [this, state](const Shell::Result&) {
                    polling_ = false;
                    show(*state);
                });
}

void PanelPage::sessionStarted()
{
    panel_.sessionStarted();
    status_ = {};
    state_.reset();
    update();
}

void PanelPage::sessionEnded()
{
    status_ = {};
    show(std::nullopt);
    panel_.follow(status_, state_);
    update();
}

void PanelPage::setLocked(bool locked)
{
    locked_ = locked;
    monitor_->setLocked(locked);
    update();
}

void PanelPage::show(const std::optional<monitor::PanelState>& state)
{
    if (same(state, state_)) return;
    state_ = state;
    panel_.follow(status_, state_);
    update();
}

void PanelPage::update()
{
    for (HWND button : buttons_) {
        const int id = GetDlgCtrlID(button);
        bool on = panel_.powered();
        if (id == IDC_PANEL_POWER || id == IDC_PANEL_SLOT || id == IDC_PANEL_SWITCH) on = status_.open;
        else if (id == IDC_PANEL_DISPLAY) on = panel_.core() && state_ && state_->card;
        EnableWindow(button, on && !locked_);
        InvalidateRect(button, nullptr, FALSE);
    }
    const RECT panel{0, 0, left_ + at(kWidth), height_};
    InvalidateRect(window_, &panel, FALSE);
    shownDigits_.clear();
    showDigits();
}

void PanelPage::showInUse()
{
    const bool on = panel_.disketteInUse();
    if (on == shownInUse_) return;
    shownInUse_ = on;
    const RECT light = place(kInUseAt.left, kInUseAt.top, kInUseAt.right, kInUseAt.bottom);
    InvalidateRect(window_, &light, FALSE);
}

// The digits alone, when they changed: the keys and lights stay as they are.
void PanelPage::showDigits()
{
    const std::wstring shown = digits();
    if (shown == shownDigits_) return;
    shownDigits_ = shown;
    const RECT glass = place(kGlassAt.left, kGlassAt.top, kGlassAt.right, kGlassAt.bottom);
    InvalidateRect(window_, &glass, FALSE);
    digits_(shown.size() <= 4 ? shown : std::wstring());
}

// Right-aligned in the four places; a modelled panel's words can be longer.
std::wstring PanelPage::digits() const
{
    std::wstring shown = widen(panel_.display());
    if (shown.size() < 4) shown.insert(0, 4 - shown.size(), L' ');
    return shown;
}

}  // namespace sim36::gui
