#include "Gui/TerminalsWindow.h"

#include <algorithm>
#include <utility>

#include "Gui/Model/RowSync.h"
#include "Gui/Model/TerminalRows.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36Terminals";
constexpr ULONGLONG kPollMilliseconds = 1000;
constexpr wchar_t kPlacement[] = L"TerminalsPlacement";

UINT stateId(host::TerminalSessionInfo::State state)
{
    using State = host::TerminalSessionInfo::State;
    switch (state) {
    case State::Negotiating: return IDS_TERMINAL_NEGOTIATING;
    case State::Menu: return IDS_TERMINAL_MENU;
    case State::Parked: return IDS_TERMINAL_PARKED;
    case State::Attached: return IDS_TERMINAL_ATTACHED;
    }
    return 0;
}

}  // namespace

struct TerminalsWindow::Snapshot {
    bool filled = false;
    std::string configured;    // the multiplexer's address in the definition
    bool needed = false;
    std::string listening;     // where it listens; empty: nowhere
    std::vector<host::TerminalSessionInfo> sessions;
    std::vector<monitor::TerminalListener> listeners;
};

TerminalsWindow::TerminalsWindow(Shell& shell) : shell_(shell)
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hIcon = LoadIconW(instance(), MAKEINTRESOURCEW(IDI_APP));
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, text(IDS_TERMINALS_TITLE).c_str(),
                              (WS_OVERLAPPEDWINDOW & ~WS_MINIMIZEBOX) | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                              CW_USEDEFAULT, CW_USEDEFAULT, shell_.window(), nullptr, instance(), this);
    auto child = [this](const wchar_t* type, UINT title, DWORD style, int id) {
        return CreateWindowExW(0, type, text(title).c_str(), WS_CHILD | style, 0, 0, 0, 0, window_,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance(), nullptr);
    };
    multiplexer_ = child(WC_STATICW, 0, WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_NOPREFIX | SS_CENTERIMAGE, IDC_TERMINALS_MULTIPLEXER);
    disconnect_ = child(WC_BUTTONW, IDS_TERMINAL_DISCONNECT, WS_VISIBLE | WS_TABSTOP | WS_DISABLED, IDM_TERMINAL_DISCONNECT);
    reset_ = child(WC_BUTTONW, IDS_SESSION_RESET, WS_VISIBLE | WS_TABSTOP | WS_DISABLED, IDM_SESSION_RESET);
    sessions_ = std::make_unique<RowList>(window_, IDC_TERMINALS_SESSIONS,
                                          std::vector<RowList::Column>{{IDS_SESSION_STATION, 70},
                                                                       {IDS_COLUMN_STATE, 100},
                                                                       {IDS_COLUMN_CLIENT, 170},
                                                                       {IDS_COLUMN_TERMINAL, 130},
                                                                       {IDS_COLUMN_CONNECTED, 130},
                                                                       {IDS_COLUMN_RECORDS_IN, 90, true},
                                                                       {IDS_COLUMN_RECORDS_OUT, 90, true}},
                                          false, false, IDS_TERMINALS_NONE);
    heading_ = child(WC_STATICW, IDS_LISTENERS, SS_LEFTNOWORDWRAP | SS_NOPREFIX | SS_CENTERIMAGE, IDC_TERMINALS_HEADING);
    listeners_ = std::make_unique<RowList>(window_, IDC_TERMINALS_LISTENERS,
                                           std::vector<RowList::Column>{{IDS_COLUMN_LISTENER, 120},
                                                                        {IDS_COLUMN_ADDRESS, 170},
                                                                        {IDS_COLUMN_STATE, 100},
                                                                        {IDS_COLUMN_CLIENT, 170}},
                                           false, false);
    ShowWindow(listeners_->window(), SW_HIDE);
    focus_ = sessions_->window();
    RECT over{};
    GetWindowRect(shell_.window(), &over);
    SetWindowPos(window_, nullptr, over.left + scaled(window_, 40), over.top + scaled(window_, 60), scaled(window_, 840),
                 scaled(window_, 420), SWP_NOZORDER | SWP_NOACTIVATE);
    WINDOWPLACEMENT place{};
    if (readSetting(kPlacement, &place, sizeof place) && place.length == sizeof place) {
        maximized_ = place.showCmd == SW_SHOWMAXIMIZED;
        place.showCmd = SW_HIDE;
        // Windows moves it onto a monitor that is there.
        SetWindowPlacement(window_, &place);
    }
    dpiChanged(dpiOf(window_));
}

TerminalsWindow::~TerminalsWindow()
{
    if (window_ != nullptr) {
        SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
        DestroyWindow(window_);
    }
    DeleteObject(font_);
}

LRESULT CALLBACK TerminalsWindow::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<TerminalsWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    // The lists notify while they are being made.
    return self != nullptr && self->listeners_ ? self->handle(message, wp, lp) : DefWindowProcW(window, message, wp, lp);
}

LRESULT TerminalsWindow::handle(UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_SIZE: layout(); return 0;
    case WM_DPICHANGED: {
        const auto* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(window_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        dpiChanged(HIWORD(wp));
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* limits = reinterpret_cast<MINMAXINFO*>(lp);
        limits->ptMinTrackSize = {scaled(window_, 480), scaled(window_, 240)};
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && GetFocus() != nullptr) focus_ = GetFocus();
        return DefWindowProcW(window_, message, wp, lp);
    case WM_SETFOCUS: SetFocus(IsWindowEnabled(focus_) ? focus_ : sessions_->window()); return 0;
    case WM_CLOSE: close(); return 0;
    case WM_DESTROY:
        // With the main window; this object lives a little longer.
        if (IsWindowVisible(window_)) savePlace();
        SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
        window_ = nullptr;
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDM_TERMINAL_DISCONNECT) disconnect();
        if (LOWORD(wp) == IDM_SESSION_RESET) reset();
        return 0;
    case WM_NOTIFY: {
        const auto* n = reinterpret_cast<const NMHDR*>(lp);
        LRESULT result = 0;
        if (sessions_->notify(n, result) || listeners_->notify(n, result)) return result;
        if (n->hwndFrom == sessions_->window() && n->code == LVN_ITEMCHANGED && !sessions_->updating()) updateActions();
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wp) == sessions_->window()) contextMenu(lp);
        return 0;
    default: return DefWindowProcW(window_, message, wp, lp);
    }
}

void TerminalsWindow::show()
{
    if (!IsWindowVisible(window_)) {
        polled_ = 0;
        ShowWindow(window_, maximized_ ? SW_SHOWMAXIMIZED : SW_SHOW);
        maximized_ = false;
        refresh(shell_.controller().status());
    }
    SetForegroundWindow(window_);
}

void TerminalsWindow::close()
{
    savePlace();
    // The main window first: else Windows may activate another program.
    if (GetActiveWindow() == window_) SetActiveWindow(shell_.window());
    ShowWindow(window_, SW_HIDE);
}

void TerminalsWindow::savePlace()
{
    WINDOWPLACEMENT place{};
    place.length = sizeof place;
    if (GetWindowPlacement(window_, &place)) writeSetting(kPlacement, &place, sizeof place);
}

void TerminalsWindow::layout()
{
    RECT r{};
    GetClientRect(window_, &r);
    const int gap = scaled(window_, 6);
    const int row = scaled(window_, 26);
    const int button = scaled(window_, 96);
    const int width = static_cast<int>(r.right);
    const int height = static_cast<int>(r.bottom);
    const int buttons = 2 * (button + gap);
    MoveWindow(multiplexer_, gap, gap, std::max(0, width - buttons - 2 * gap), row, TRUE);
    MoveWindow(disconnect_, width - buttons, gap, button, row, TRUE);
    MoveWindow(reset_, width - button - gap, gap, button, row, TRUE);
    const int top = row + 2 * gap;
    const bool both = !listeners_->rows().empty();
    const int lower = both ? std::min(height / 3, scaled(window_, 200)) : 0;
    const int upper = std::max(0, height - top - lower - (both ? row : 0));
    MoveWindow(sessions_->window(), 0, top, width, upper, TRUE);
    MoveWindow(heading_, gap, top + upper, std::max(0, width - 2 * gap), row, TRUE);
    MoveWindow(listeners_->window(), 0, top + upper + row, width, lower, TRUE);
}

void TerminalsWindow::dpiChanged(int dpi)
{
    HFONT old = font_;
    font_ = messageFont(dpi);
    for (HWND w : {multiplexer_, disconnect_, reset_, heading_})
        SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    sessions_->dpiChanged(dpi, font_);
    listeners_->dpiChanged(dpi, font_);
    if (old != nullptr) DeleteObject(old);
    layout();
}

bool TerminalsWindow::translate(MSG& message)
{
    if (message.message < WM_KEYFIRST || message.message > WM_KEYLAST) return false;
    if (window_ == nullptr || GetAncestor(message.hwnd, GA_ROOT) != window_) return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_DELETE && message.hwnd == sessions_->window()) {
        disconnect();
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        close();
        return true;
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

void TerminalsWindow::sessionEnded()
{
    sessionOpen_ = false;
    if (window_ == nullptr) return;
    Snapshot none;
    none.filled = true;
    take(none);
}

void TerminalsWindow::refresh(const monitor::SessionStatus& status)
{
    if (window_ == nullptr || !IsWindowVisible(window_)) return;
    constructed_ = status.constructed;
    microcodeCsp_ = status.microcodeCsp;
    updateActions();
    // Called after every poll too, so the clock decides.
    if (!polling_ && (polled_ == 0 || GetTickCount64() - polled_ >= kPollMilliseconds)) poll();
}

void TerminalsWindow::poll()
{
    polling_ = true;
    polled_ = GetTickCount64();
    auto found = std::make_shared<Snapshot>();
    shell_.poll(
        [found](monitor::SimulatorSession& session) {
            const configuration::EmulatorConfig& d = session.definition();
            found->configured = d.multiplexHost + ":" + std::to_string(d.multiplexPort);
            found->needed = d.multiplexerNeeded(true);
            found->listening = session.multiplexerEndpoint();
            found->sessions = networkSessions(session.terminalSessions());
            found->listeners = session.terminalListeners();
            found->filled = true;
        },
        [this, found](const Shell::Result&) {
            polling_ = false;
            if (!found->filled || window_ == nullptr) return;
            sessionOpen_ = true;
            take(*found);
        });
}

void TerminalsWindow::take(const Snapshot& s)
{
    std::wstring line = text(IDS_MULTIPLEXER_NOT_USED);
    if (!s.listening.empty()) line = text(IDS_MULTIPLEXER_LISTENING, widen(s.listening));
    else if (s.needed) line = text(IDS_MULTIPLEXER_DOWN, widen(s.configured));
    if (windowText(multiplexer_) != line) SetWindowTextW(multiplexer_, line.c_str());

    shown_ = s.sessions;
    std::vector<RowList::Row> rows;
    for (const host::TerminalSessionInfo& t : shown_)
        rows.push_back({terminalKey(t),
                        {widen(t.station), text(stateId(t.state)), widen(t.peer), widen(t.terminalType),
                         widen(localTimeText(std::chrono::system_clock::to_time_t(t.connectedSince))),
                         std::to_wstring(t.traffic.recordsIn), std::to_wstring(t.traffic.recordsOut)}});
    sessions_->setRows(std::move(rows));

    rows.clear();
    for (const monitor::TerminalListener& l : s.listeners) {
        const bool cable = l.twx1Bus >= 0;
        const std::string name = cable ? std::to_string(l.twx1Bus) : l.station;
        rows.push_back({(cable ? "bus " : "station ") + name,
                        {text(cable ? IDS_LISTENER_BUS : IDS_LISTENER_STATION, widen(name)), widen(l.endpoint),
                         text(!l.client.empty() ? IDS_LISTENER_CONNECTED
                              : l.listening     ? IDS_LISTENER_LISTENING
                                                : IDS_LISTENER_DOWN),
                         widen(l.client)}});
    }
    const bool had = !listeners_->rows().empty();
    const bool has = !rows.empty();
    listeners_->setRows(std::move(rows));
    if (had != has) {
        ShowWindow(heading_, has ? SW_SHOWNA : SW_HIDE);
        ShowWindow(listeners_->window(), has ? SW_SHOWNA : SW_HIDE);
        layout();
    }
    updateActions();
}

const host::TerminalSessionInfo* TerminalsWindow::selected() const
{
    const std::vector<std::string> keys = sessions_->selected();
    if (keys.empty()) return nullptr;
    const auto it = std::find_if(shown_.begin(), shown_.end(), [&keys](const host::TerminalSessionInfo& t) {
        return terminalKey(t) == keys.front();
    });
    return it == shown_.end() ? nullptr : &*it;
}

void TerminalsWindow::updateActions()
{
    const host::TerminalSessionInfo* t = selected();
    const bool idle = sessionOpen_ && !shell_.controller().busy();
    const bool disconnect = t != nullptr && idle;
    const bool reset = disconnect && canReset(*t, constructed_);
    // A button that loses the focus by being disabled would keep the keys.
    if ((!disconnect && GetFocus() == disconnect_) || (!reset && GetFocus() == reset_)) SetFocus(sessions_->window());
    if ((IsWindowEnabled(disconnect_) != FALSE) != disconnect) EnableWindow(disconnect_, disconnect);
    if ((IsWindowEnabled(reset_) != FALSE) != reset) EnableWindow(reset_, reset);
}

void TerminalsWindow::disconnect()
{
    const host::TerminalSessionInfo* t = selected();
    if (t == nullptr || !IsWindowEnabled(disconnect_)) return;
    // The list may change while the question is up.
    const std::string command = disconnectCommand(*t);
    const std::wstring question = t->station.empty() ? text(IDS_DISCONNECT_CLIENT, widen(t->peer))
                                                     : text(IDS_DISCONNECT_STATION, widen(t->station));
    if (!askYesNo(window_, question)) return;
    polled_ = 0;
    shell_.command(command);
}

void TerminalsWindow::reset()
{
    const host::TerminalSessionInfo* t = selected();
    if (t == nullptr || !IsWindowEnabled(reset_)) return;
    const std::string command = resetCommand(*t);
    // SSP asks the console about a display of the microcode CSP; W1 itself is only repainted.
    const bool asks = microcodeCsp_ && t->station != "0.0";
    if (!askYesNo(window_, text(asks ? IDS_DISPLAY_RESET_ASKS : IDS_RESET_STATION, widen(t->station)))) return;
    polled_ = 0;
    shell_.command(command);
}

void TerminalsWindow::contextMenu(LPARAM lp)
{
    if (selected() == nullptr) return;
    HMENU menu = LoadMenuW(instance(), MAKEINTRESOURCEW(IDR_MENU_SESSION));
    HMENU popup = GetSubMenu(menu, 0);
    auto enable = [popup](UINT id, HWND as) {
        EnableMenuItem(popup, id, MF_BYCOMMAND | (IsWindowEnabled(as) ? MF_ENABLED : MF_GRAYED));
    };
    enable(IDM_TERMINAL_DISCONNECT, disconnect_);
    enable(IDM_SESSION_RESET, reset_);
    const POINT p = sessions_->menuPoint(lp);
    TrackPopupMenu(popup, TPM_LEFTALIGN | TPM_RIGHTBUTTON, p.x, p.y, 0, window_, nullptr);
    DestroyMenu(menu);
}

}  // namespace sim36::gui
