#include "Gui/MainWindow.h"

#include <algorithm>
#include <filesystem>
#include <utility>

#include "Gui/ConfigPage.h"
#include "Gui/Model/MachineFile.h"
#include "Gui/NewMediumDialog.h"
#include "Gui/PanelPage.h"
#include "Gui/PrintersPage.h"
#include "Gui/StationDialog.h"
#include "Firmware/FirmwareDownload.h"
#include "Host/HostFile.h"
#include "Monitor/CommandFileReview.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"

#ifndef SIM36_VERSION
#define SIM36_VERSION "dev"
#endif

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36Main";
constexpr UINT WM_APP_STARTED = WM_APP + 3;
constexpr UINT WM_APP_FINISHED = WM_APP + 4;
constexpr UINT WM_APP_ENDED = WM_APP + 5;
constexpr UINT_PTR kRefreshTimer = 1;
constexpr int kIconSize = 24;
constexpr std::size_t kConsoleTab = 2;   // after the panel and Configuration
constexpr wchar_t kPlacement[] = L"WindowPlacement";
const wchar_t* const kRecent[2] = {L"RecentDiskettes", L"RecentTapes"};
constexpr wchar_t kStations[] = L"Stations";

// What the session thread posts; the window deletes it.
struct Event {
    long long item = 0;
    std::string file;
    std::string error;
    std::string settings;
    monitor::SessionController::Result result;
};

struct Button {
    int command;
    int icon;
    bool dropDown;
};
constexpr Button kButtons[] = {
    {IDM_MACHINE_IPL, IDI_IPL, true},       {IDM_MACHINE_START, IDI_START, false},
    {IDM_MACHINE_STOP, IDI_STOP, false},    {IDM_MACHINE_RESET, IDI_RESET, false},
    {0, 0, false},                          {IDM_DISKETTE_INSERT, IDI_DISKETTE, true},
    {IDM_TAPE_MOUNT, IDI_TAPE, true},       {0, 0, false},
    {IDM_MACHINE_PANIC, IDI_PANIC, false},
};

INT_PTR CALLBACK aboutProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetDlgItemTextW(dialog, IDC_ABOUT_VERSION, text(IDS_VERSION, widen(SIM36_VERSION)).c_str());
        SetFocus(GetDlgItem(dialog, IDOK));   // not the link
        return FALSE;
    }
    if (message == WM_NOTIFY) {
        const auto& n = *reinterpret_cast<const NMHDR*>(lp);
        if (n.idFrom == IDC_ABOUT_LINK && (n.code == NM_CLICK || n.code == NM_RETURN)) openLink(dialog, n);
        return FALSE;
    }
    if (message == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
        EndDialog(dialog, LOWORD(wp));
        return TRUE;
    }
    return FALSE;
}

std::string quotedPath(const std::wstring& path)
{
    return monitor::ConfigurationRenderer::quoteArgument(narrow(path));
}

// "RPG II (5727-RG6)" is "RPG II": the transcript has the part numbers and
// reasons.
std::string withoutAsides(const std::string& name)
{
    std::string out;
    int depth = 0;
    for (char c : name) {
        if (c == '(' && depth++ == 0 && !out.empty() && out.back() == ' ') out.pop_back();
        if (depth == 0) out += c;
        if (c == ')' && depth > 0) --depth;
    }
    return out;
}

}  // namespace

MainWindow::~MainWindow()
{
    io_.close();
    controller_.reset();
    // The session thread has ended; events it left would leak.
    MSG m{};
    while (PeekMessageW(&m, nullptr, WM_APP_STARTED, WM_APP_ENDED, PM_REMOVE)) delete reinterpret_cast<Event*>(m.lParam);
    networkTerminals_.reset();
    pages_.clear();
    if (images_ != nullptr) ImageList_Destroy(images_);
    if (font_ != nullptr) DeleteObject(font_);
}

bool MainWindow::create(int show, const std::wstring& file)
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
    menu_ = LoadMenuW(instance(), MAKEINTRESOURCEW(IDR_MENU_MAIN));
    for (int drive = 0; drive < 2; ++drive) {
        recent_[drive] = RecentMedia::fromText(readSettingText(kRecent[drive]));
        recentMenus_[drive] = CreatePopupMenu();
        // Media is the third menu; after Insert and Mount.
        InsertMenuW(GetSubMenu(menu_, 2), drive == 0 ? IDM_DISKETTE_EJECT : IDM_TAPE_UNLOAD, MF_BYCOMMAND | MF_POPUP,
                    reinterpret_cast<UINT_PTR>(recentMenus_[drive]), text(IDS_RECENT).c_str());
        fillRecent(recentMenus_[drive], drive, false);
    }
    stations_ = StationSettings::fromText(readSettingText(kStations));
    accelerators_ = LoadAcceleratorsW(instance(), MAKEINTRESOURCEW(IDR_ACCELERATORS));
    window_ = CreateWindowExW(0, kClass, text(IDS_APP_TITLE).c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, menu_, instance(), this);
    if (window_ == nullptr) return false;
    SetWindowPos(window_, nullptr, 0, 0, scaled(window_, 1000), scaled(window_, 740), SWP_NOMOVE | SWP_NOZORDER);
    createToolbar();
    src_ = std::make_unique<SrcDisplay>(toolbar_);
    tabs_ = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 0, 0,
                            window_, reinterpret_cast<HMENU>(IDC_TABS), instance(), nullptr);
    status_ = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0, window_,
                              reinterpret_cast<HMENU>(IDC_STATUS), instance(), nullptr);
    controller_ = std::make_unique<monitor::SessionController>(*this, true);
    createPages();
    networkTerminals_ = std::make_unique<TerminalsWindow>(*this);
    dpiChanged(dpiOf(window_), nullptr);
    io_.attach(window_);
    showPage(0);
    WINDOWPLACEMENT place{};
    if (readSetting(kPlacement, &place, sizeof place) && place.length == sizeof place) {
        if (show == SW_SHOWNORMAL || show == SW_SHOWDEFAULT)
            show = place.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        place.showCmd = SW_HIDE;
        // Windows moves it onto a monitor that is there.
        SetWindowPlacement(window_, &place);
    }
    ShowWindow(window_, show);
    open(file);
    SetTimer(window_, kRefreshTimer, 250, nullptr);
    return true;
}

int MainWindow::run()
{
    MSG m{};
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (translate(m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return static_cast<int>(m.wParam);
}

bool MainWindow::translate(MSG& m)
{
    if (dialog_ && dialog_->translate(m)) return true;
    if (networkTerminals_ && networkTerminals_->translate(m)) return true;
    if (m.message < WM_KEYFIRST || m.message > WM_KEYLAST) return false;
    if (GetAncestor(m.hwnd, GA_ROOT) != window_) return false;
    const int shown = shownPage();
    Page* page = shown >= 0 && shown < static_cast<int>(pages_.size()) ? pages_[static_cast<std::size_t>(shown)].get() : nullptr;
    // A page with a dialog takes every key it is offered.
    const bool pageFirst = page != nullptr && page->wantsAllKeys();
    if (!pageFirst && TranslateAcceleratorW(window_, accelerators_, &m) != 0) return true;
    if (page != nullptr && page->translate(m)) return true;
    if (pageFirst) return TranslateAcceleratorW(window_, accelerators_, &m) != 0;
    return IsDialogMessageW(window_, &m) != 0;
}

// ---- the session thread ------------------------------------------------------

void MainWindow::sessionStarted(const std::string& file, const std::string& error, const monitor::SessionStatus& status)
{
    auto* e = new Event{0, file, error, status.settings, {}};
    if (PostMessageW(window_, WM_APP_STARTED, 0, reinterpret_cast<LPARAM>(e)) == 0) delete e;
}

void MainWindow::finished(long long item, const Result& result)
{
    auto* e = new Event{item, {}, {}, {}, result};
    if (PostMessageW(window_, WM_APP_FINISHED, 0, reinterpret_cast<LPARAM>(e)) == 0) delete e;
}

void MainWindow::sessionEnded() { PostMessageW(window_, WM_APP_ENDED, 0, 0); }

// ---- the window --------------------------------------------------------------

LRESULT CALLBACK MainWindow::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE) {
        auto* self = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return self != nullptr ? self->handle(message, wp, lp) : DefWindowProcW(window, message, wp, lp);
}

LRESULT MainWindow::handle(UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_SIZE: layout(); return 0;
    case WM_DPICHANGED: dpiChanged(HIWORD(wp), reinterpret_cast<const RECT*>(lp)); return 0;
    case WM_TIMER: refresh(); return 0;
    case WM_SETFOCUS: {
        const int shown = shownPage();
        if (shown >= 0 && shown < static_cast<int>(pages_.size())) pages_[static_cast<std::size_t>(shown)]->focus();
        return 0;
    }
    case WM_INITMENUPOPUP:
        for (int drive = 0; drive < 2; ++drive)
            if (reinterpret_cast<HMENU>(wp) == recentMenus_[drive]) {
                const UINT insert = drive == 0 ? IDM_DISKETTE_INSERT : IDM_TAPE_MOUNT;
                fillRecent(recentMenus_[drive], drive, (GetMenuState(menu_, insert, MF_BYCOMMAND) & (MF_GRAYED | MF_DISABLED)) == 0);
                return 0;
            }
        return DefWindowProcW(window_, message, wp, lp);
    case WM_COMMAND: menuCommand(LOWORD(wp)); return 0;
    case WM_NOTIFY: {
        const auto* n = reinterpret_cast<const NMHDR*>(lp);
        if (n->hwndFrom == tabs_ && n->code == TCN_SELCHANGE) showPage(shownPage());
        if (n->hwndFrom == toolbar_ && n->code == TBN_DROPDOWN) {
            toolbarMenu(*reinterpret_cast<const NMTOOLBARW*>(lp));
            return TBDDRET_DEFAULT;
        }
        return 0;
    }
    case WM_APP_OUTPUT: {
        const std::string text = io_.takeOutput();
        for (auto& page : pages_) page->output(text);
        return 0;
    }
    case WM_APP_QUESTION: io_.answerQuestion(window_); return 0;
    case WM_APP_TASK: onTasks(); return 0;
    case WM_APP_STARTED:
    case WM_APP_FINISHED: {
        const std::unique_ptr<Event> e(reinterpret_cast<Event*>(lp));
        if (message == WM_APP_STARTED) onStarted(e->file, e->error, e->settings);
        else onFinished(e->item, e->result);
        return 0;
    }
    case WM_APP_ENDED: onEnded(); return 0;
    case WM_CLOSE:
        leave(true, [this] { DestroyWindow(window_); });
        return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION:
        if (wp != 0) endNow();
        return 0;
    case WM_DESTROY: {
        WINDOWPLACEMENT place{};
        place.length = sizeof place;
        if (GetWindowPlacement(window_, &place)) writeSetting(kPlacement, &place, sizeof place);
        KillTimer(window_, kRefreshTimer);
        PostQuitMessage(0);
        return 0;
    }
    default: return DefWindowProcW(window_, message, wp, lp);
    }
}

void MainWindow::createToolbar()
{
    toolbar_ = CreateWindowExW(0, TOOLBARCLASSNAMEW, L"",
                               WS_CHILD | WS_VISIBLE | TBSTYLE_FLAT | TBSTYLE_LIST | TBSTYLE_TOOLTIPS | CCS_NODIVIDER, 0, 0,
                               0, 0, window_, reinterpret_cast<HMENU>(IDC_TOOLBAR), instance(), nullptr);
    SendMessageW(toolbar_, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(toolbar_, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DRAWDDARROWS);
    loadToolbarImages();
    int image = 0;
    for (const Button& b : kButtons) {
        TBBUTTON t{};
        std::wstring label;
        if (b.command == 0) {
            t.fsStyle = BTNS_SEP;
        } else {
            label = text(static_cast<UINT>(IDS_TOOLBAR_BASE + b.command - IDM_FILE_NEW));
            t.iBitmap = image++;
            t.idCommand = b.command;
            t.fsState = TBSTATE_ENABLED;
            t.fsStyle = static_cast<BYTE>(BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT | (b.dropDown ? BTNS_DROPDOWN : 0));
            t.iString = reinterpret_cast<INT_PTR>(label.c_str());
        }
        SendMessageW(toolbar_, TB_ADDBUTTONSW, 1, reinterpret_cast<LPARAM>(&t));
    }
}

void MainWindow::loadToolbarImages()
{
    const int size = scaled(window_, kIconSize);
    HIMAGELIST fresh = ImageList_Create(size, size, ILC_COLOR32, 8, 1);
    for (const Button& b : kButtons) {
        if (b.command == 0) continue;
        auto icon = static_cast<HICON>(LoadImageW(instance(), MAKEINTRESOURCEW(b.icon), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
        ImageList_AddIcon(fresh, icon);
        DestroyIcon(icon);
    }
    SendMessageW(toolbar_, TB_SETIMAGELIST, 0, reinterpret_cast<LPARAM>(fresh));
    if (images_ != nullptr) ImageList_Destroy(images_);
    images_ = fresh;
}

void MainWindow::toolbarMenu(const NMTOOLBARW& info)
{
    const int id = info.iItem == IDM_MACHINE_IPL ? IDR_MENU_IPL
                   : info.iItem == IDM_TAPE_MOUNT ? IDR_MENU_TAPE : IDR_MENU_DISKETTE;
    HMENU menu = LoadMenuW(instance(), MAKEINTRESOURCEW(id));
    HMENU popup = GetSubMenu(menu, 0);
    if (id != IDR_MENU_IPL) {
        const int drive = id == IDR_MENU_TAPE ? 1 : 0;
        const UINT eject = drive == 0 ? IDM_DISKETTE_EJECT : IDM_TAPE_UNLOAD, insert = drive == 0 ? IDM_DISKETTE_INSERT : IDM_TAPE_MOUNT;
        HMENU recent = CreatePopupMenu();
        fillRecent(recent, drive, (GetMenuState(menu_, insert, MF_BYCOMMAND) & (MF_GRAYED | MF_DISABLED)) == 0);
        InsertMenuW(popup, eject, MF_BYCOMMAND | MF_POPUP, reinterpret_cast<UINT_PTR>(recent), text(IDS_RECENT).c_str());
    }
    for (int i = 0; i < GetMenuItemCount(popup); ++i) {
        const UINT command = GetMenuItemID(popup, i);
        if (command == static_cast<UINT>(-1)) continue;   // Recent
        const UINT state = GetMenuState(menu_, command, MF_BYCOMMAND) & (MF_GRAYED | MF_DISABLED);
        EnableMenuItem(popup, command, MF_BYCOMMAND | state);
    }
    RECT r = info.rcButton;
    MapWindowPoints(toolbar_, nullptr, reinterpret_cast<POINT*>(&r), 2);
    TrackPopupMenu(popup, TPM_LEFTALIGN | TPM_TOPALIGN, r.left, r.bottom, 0, window_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::createPages()
{
    // The console goes before Printers, the other terminals after it.
    addPage(std::make_unique<PanelPage>(*this, window_, [this](const std::wstring& digits) { src_->show(digits); }));
    addPage(std::make_unique<ConfigPage>(*this, window_));
    addPage(std::make_unique<PrintersPage>(*this, window_));
}

void MainWindow::insertPage(std::size_t at, std::unique_ptr<Page> page)
{
    const std::wstring title = page->title();
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = const_cast<wchar_t*>(title.c_str());
    TabCtrl_InsertItem(tabs_, static_cast<int>(at), &item);
    if (installing_) page->setLocked(true);
    pages_.insert(pages_.begin() + static_cast<std::ptrdiff_t>(at), std::move(page));
}

void MainWindow::removePage(std::size_t at)
{
    TabCtrl_DeleteItem(tabs_, static_cast<int>(at));
    pages_.erase(pages_.begin() + static_cast<std::ptrdiff_t>(at));
}

void MainWindow::syncTerminals(const std::vector<std::string>& stations)
{
    const auto same = [](const TerminalPage* t, const std::string& id) { return t->station() == id; };
    if (std::equal(terminals_.begin(), terminals_.end(), stations.begin(), stations.end(), same)) return;
    const auto indexOf = [this](const Page* page) {
        const auto at = std::find_if(pages_.begin(), pages_.end(), [&](const auto& p) { return p.get() == page; });
        return at == pages_.end() ? -1 : static_cast<int>(at - pages_.begin());
    };
    const int shown = shownPage();
    const Page* stay = shown >= 0 ? pages_[static_cast<std::size_t>(shown)].get() : nullptr;
    for (std::size_t i = terminals_.size(); i-- > 0;)
        if (std::find(stations.begin(), stations.end(), terminals_[i]->station()) == stations.end()) {
            const int at = indexOf(terminals_[i]);
            terminals_.erase(terminals_.begin() + static_cast<std::ptrdiff_t>(i));
            removePage(static_cast<std::size_t>(at));
        }
    std::size_t last = pages_.size();   // where the next station goes
    for (std::size_t i = stations.size(); i-- > 0;) {
        const auto have = std::find_if(terminals_.begin(), terminals_.end(),
                                       [&](const TerminalPage* t) { return t->station() == stations[i]; });
        if (have != terminals_.end()) {
            if (!(*have)->isConsole()) last = static_cast<std::size_t>(indexOf(*have));
            continue;
        }
        auto page = std::make_unique<TerminalPage>(*this, window_, stations[i], stations_);
        terminals_.push_back(page.get());
        // The console is the first station, so nothing is placed after it here.
        insertPage(stations[i] == "0.0" ? kConsoleTab : last, std::move(page));
    }
    std::sort(terminals_.begin(), terminals_.end(), [&](const TerminalPage* x, const TerminalPage* y) {
        return std::find(stations.begin(), stations.end(), x->station()) <
               std::find(stations.begin(), stations.end(), y->station());
    });
    updateQuiet();
    showPage(std::max(0, indexOf(stay)));
}

TerminalPage* MainWindow::consolePage() const
{
    return !terminals_.empty() && terminals_.front()->isConsole() ? terminals_.front() : nullptr;
}

void MainWindow::showPage(int index)
{
    if (index < 0 || index >= static_cast<int>(pages_.size())) return;
    TabCtrl_SetCurSel(tabs_, index);
    layout();
    for (int i = 0; i < static_cast<int>(pages_.size()); ++i)
        ShowWindow(pages_[static_cast<std::size_t>(i)]->window(), i == index ? SW_SHOW : SW_HIDE);
    Page& page = *pages_[static_cast<std::size_t>(index)];
    page.refresh(shown_);
    page.focus();
}

void MainWindow::selectPage(Page& page)
{
    for (std::size_t i = 0; i < pages_.size(); ++i)
        if (pages_[i].get() == &page) showPage(static_cast<int>(i));
}

void MainWindow::titleChanged(Page& page)
{
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        if (pages_[i].get() != &page) continue;
        std::wstring title = page.title();
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = title.data();
        TabCtrl_SetItem(tabs_, static_cast<int>(i), &item);
    }
}

void MainWindow::layout()
{
    if (status_ == nullptr || tabs_ == nullptr) return;
    RECT r{}, bar{}, foot{};
    GetClientRect(window_, &r);
    SendMessageW(toolbar_, TB_AUTOSIZE, 0, 0);
    SendMessageW(status_, WM_SIZE, 0, 0);
    GetWindowRect(toolbar_, &bar);
    GetWindowRect(status_, &foot);
    int top = static_cast<int>(bar.bottom - bar.top);
    RECT last{};
    SendMessageW(toolbar_, TB_GETITEMRECT, static_cast<WPARAM>(SendMessageW(toolbar_, TB_BUTTONCOUNT, 0, 0)) - 1,
                 reinterpret_cast<LPARAM>(&last));
    const SIZE digits = src_->size();
    const int left = static_cast<int>(r.right - digits.cx) - scaled(window_, 8);
    SetWindowPos(src_->window(), HWND_TOP, left, (top - static_cast<int>(digits.cy)) / 2, digits.cx, digits.cy,
                 SWP_NOACTIVATE | (left > last.right ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    if (bar_) {
        bar_->place(0, top, r.right);
        top += bar_->height();
    }
    const int height = std::max(0, static_cast<int>(r.bottom - (foot.bottom - foot.top)) - top);
    SetWindowPos(tabs_, HWND_BOTTOM, 0, top, r.right, height, 0);
    const int parts[] = {scaled(window_, 120), static_cast<int>(r.right) - scaled(window_, 220), -1};
    SendMessageW(status_, SB_SETPARTS, 3, reinterpret_cast<LPARAM>(parts));
    RECT page{0, 0, r.right, height};
    TabCtrl_AdjustRect(tabs_, FALSE, &page);
    const int shown = shownPage();
    if (shown >= 0 && shown < static_cast<int>(pages_.size()))
        SetWindowPos(pages_[static_cast<std::size_t>(shown)]->window(), HWND_TOP, page.left, page.top + top,
                     page.right - page.left, page.bottom - page.top, 0);
}

void MainWindow::dpiChanged(int dpi, const RECT* suggested)
{
    HFONT old = font_;
    font_ = messageFont(dpi);
    // The control does not scale its default padding; the font change applies it.
    TabCtrl_SetPadding(tabs_, MulDiv(10, dpi, 96), MulDiv(4, dpi, 96));
    for (HWND w : {toolbar_, tabs_, status_}) SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    if (old != nullptr) DeleteObject(old);
    loadToolbarImages();
    if (bar_) bar_->dpiChanged();
    for (auto& page : pages_) page->dpiChanged(dpi);
    if (suggested != nullptr)
        SetWindowPos(window_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
    layout();
}

// ---- commands ----------------------------------------------------------------

void MainWindow::track(long long item, Done done) { waiting_[item] = std::move(done); }

void MainWindow::report(const Result& result)
{
    if (result.error.empty()) return;
    showError(front(), failureText(result));
}

void MainWindow::command(const std::string& line) { perform(line, true); }

void MainWindow::typed(const std::string& line) { perform(line, false); }

// The one way to a command, from a button, a menu or the monitor.
void MainWindow::perform(const std::string& line, bool showErrors)
{
    const std::vector<std::string> words = commandWords(line);
    const std::string verb = words.empty() ? std::string() : words[0];
    // It would wait for the long command that it is to stop.
    if (verb == "stop" && words.size() == 1 && controller_->busy()) {
        controller_->cancel();
        return;
    }
    auto submit = [this, line, showErrors] {
        track(controller_->submit(line), [this, showErrors](const Result& result) {
            if (showErrors) report(result);
        });
    };
    if (verb == "quit" || verb == "panic") leave(false, std::move(submit));
    else if (verb == "savf" && words.size() > 1 && monitor::toLower(words[1]) == "import") {
        if (pagesMayClose()) submit();
    }
    else if (verb == "ipl") beforeStart(std::move(submit));
    else submit();
}

void MainWindow::startMachine(monitor::SessionController::Work work)
{
    beforeStart([this, work = std::move(work)] { run(work, nullptr); });
}

void MainWindow::beforeStart(std::function<void()> go)
{
    if (shown_.constructed) {
        go();
        return;
    }
    if (!pagesMayGoWithout(IDS_CONFIG_IPL_WITHOUT)) return;
    auto missing = std::make_shared<const firmware::RosImage*>(nullptr);
    run([missing](monitor::SimulatorSession& session) {
            const configuration::EmulatorConfig& c = session.definition();
            const firmware::RosImage* ros =
                c.cspKind() == configuration::CspKind::Microcode ? firmware::findRosImage(c.model) : nullptr;
            // A path the user chose is not replaced; the IPL says what is wrong with it.
            if (ros == nullptr || c.firmwarePaths.count(ros->item) != 0) return;
            const firmware::FirmwareStatus s = session.firmwareStatus(ros->item);
            if (s.state == firmware::FirmwareState::Missing && s.downloadable) *missing = ros;
        },
        [this, missing, go](const Result& result) {
            if (!result.ok()) {
                report(result);
                return;
            }
            if (*missing == nullptr) {
                go();
                return;
            }
            const std::string item = (*missing)->item;
            if (!askYesNo(window_, text(IDS_FIRMWARE_DOWNLOAD, widen(firmware::firmwareLabel(**missing))), true)) return;
            auto path = std::make_shared<std::string>();
            run([path, item](monitor::SimulatorSession& session) {
                    *path = session.downloadFirmware(item, firmware::userFirmwareFolder());
                },
                [this, path, item, go](const Result& result) {
                    if (!result.ok()) {
                        report(result);
                        return;
                    }
                    command("set firmware " + item + " " + monitor::ConfigurationRenderer::quoteArgument(*path));
                    go();
                });
        });
}

void MainWindow::run(monitor::SessionController::Work work, Done done)
{
    if (!done) done = [this](const Result& result) { report(result); };
    track(controller_->post(std::move(work)), std::move(done));
}

void MainWindow::poll(monitor::SessionController::Work work, Done done)
{
    if (!controller_) return;
    track(controller_->post(
              [work = std::move(work)](monitor::SimulatorSession& session) {
                  try {
                      work(session);
                  } catch (const std::exception&) {
                      // Shown again at the next poll, if it lasts.
                  }
              },
              true),
          std::move(done));
}

void MainWindow::onFinished(long long item, const Result& result)
{
    if (!controller_) return;   // Windows is logging off
    for (const monitor::SavedConfig& s : result.saved) {
        if (s.opened) {
            onDisk_.opening(s.path);
            opened(s.path, true, s.settings);
        } else {
            onDisk_.commandSaved(s.path, s.settings);
        }
    }
    const auto it = waiting_.find(item);
    if (it != waiting_.end()) {
        const Done done = std::move(it->second);
        waiting_.erase(it);
        if (done) done(result);
    }
    refresh();
}

void MainWindow::onStarted(const std::string& file, const std::string& error, const std::string& settings)
{
    sessionOpen_ = true;
    opened(file, error.empty(), settings);
    // The new session may have brought pages.
    if (installing_) setInstalling(true);
    if (!error.empty()) showError(window_, text(IDS_FILE_STOPPED, widen(error)));
}

void MainWindow::opened(const std::string& file, bool complete, const std::string& settings)
{
    file_ = widen(file);
    onDisk_.opened(complete, settings);
    updateTitle();
    for (auto& page : pages_) page->sessionStarted();
    networkTerminals_->sessionStarted();
    refresh();
}

void MainWindow::onEnded()
{
    sessionOpen_ = false;
    for (auto& page : pages_) page->sessionEnded();
    networkTerminals_->sessionEnded();
    refresh();
    if (askYesNo(window_, text(IDS_NEW_SESSION), true)) open(file_);
    else DestroyWindow(window_);
}

std::wstring MainWindow::fileName() const
{
    return file_.empty() ? text(IDS_UNTITLED) : file_.substr(file_.find_last_of(L"\\/") + 1);
}

void MainWindow::updateTitle() { SetWindowTextW(window_, text(IDS_TITLE_FILE, fileName()).c_str()); }

void MainWindow::open(const std::wstring& file)
{
    onDisk_.opening(narrow(file));
    controller_->open(narrow(file));
}

void MainWindow::save(bool as, std::function<void()> saved)
{
    std::wstring file = file_;
    if (as || file.empty()) file = chooseFile(front(), true, IDS_FILTER_CONFIG, file_, L"sim");
    if (file.empty() || !maySaveOver(file)) return;
    track(controller_->submit("save config " + quotedPath(file) + " --force"), [this, file, saved](const Result& result) {
        if (!result.ok()) {
            report(result);
            return;
        }
        file_ = file;
        if (!result.saved.empty()) onDisk_.saved(narrow(file), result.saved.back().settings);
        updateTitle();
        if (saved) saved();
    });
}

void MainWindow::attach(const char* device, UINT filter)
{
    const std::wstring path = chooseFile(window_, false, filter);
    if (!path.empty()) command(std::string("attach ") + device + " " + quotedPath(path));
}

// Whatever put them in the drives: a menu, a command or the opened file.
void MainWindow::rememberMedia()
{
    const std::string now[2] = {shown_.diskette, shown_.tape};
    for (int drive = 0; drive < 2; ++drive) {
        // An installation's media are its own.
        if (now[drive] == drives_[drive] || installing_ || barTask_) continue;
        drives_[drive] = now[drive];
        if (now[drive].empty()) continue;
        // The next run can start in another folder.
        std::error_code ec;
        const std::filesystem::path whole = std::filesystem::absolute(std::filesystem::path(widen(now[drive])), ec);
        if (recent_[drive].add(ec ? now[drive] : narrow(whole.wstring()))) writeSettingText(kRecent[drive], recent_[drive].text());
    }
}

void MainWindow::leaveMedia()
{
    const monitor::SessionStatus now = controller_->status();
    drives_[0] = now.diskette;
    drives_[1] = now.tape;
}

void MainWindow::fillRecent(HMENU submenu, int drive, bool enabled)
{
    // The list can change while the menu is open.
    offered_[drive] = recent_[drive].paths();
    while (DeleteMenu(submenu, 0, MF_BYPOSITION)) {}
    const std::size_t count = recent_[drive].paths().size();
    const auto first = static_cast<UINT>(drive == 0 ? IDM_DISKETTE_RECENT_FIRST : IDM_TAPE_RECENT_FIRST);
    for (std::size_t i = 0; i < count; ++i)
        AppendMenuW(submenu, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), first + i, widen(recent_[drive].label(i)).c_str());
    if (count == 0) {
        AppendMenuW(submenu, MF_STRING | MF_GRAYED, 0, text(IDS_RECENT_NONE).c_str());
        return;
    }
    AppendMenuW(submenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(submenu, MF_STRING, first + RecentMedia::kMost, text(IDS_RECENT_CLEAR).c_str());
}

void MainWindow::recentCommand(int drive, int at)
{
    if (at >= static_cast<int>(RecentMedia::kMost)) {
        recent_[drive].clear();
        writeSettingText(kRecent[drive], {});
        return;
    }
    if (at >= static_cast<int>(offered_[drive].size())) return;
    const std::string path = offered_[drive][static_cast<std::size_t>(at)];
    const std::string line = std::string("attach ") + (drive == 0 ? "diskette0 " : "tape0 ") +
                             monitor::ConfigurationRenderer::quoteArgument(path);
    // Looked for on the session's thread: a network drive can take its time.
    auto gone = std::make_shared<bool>(false);
    run(
        [path, line, gone](monitor::SimulatorSession& session) {
            std::error_code ec;
            const auto kind = std::filesystem::status(std::filesystem::path(widen(path)), ec).type();
            *gone = kind == std::filesystem::file_type::not_found;
            if (!*gone) session.execute(line);
        },
        [this, drive, path, gone](const Result& result) {
            if (*gone) {
                recent_[drive].remove(path);
                writeSettingText(kRecent[drive], recent_[drive].text());
                showError(window_, text(IDS_RECENT_GONE, widen(path)));
            } else {
                report(result);
            }
        });
}

void MainWindow::configureStations()
{
    if (!editStations(window_, stations_)) return;
    writeSettingText(kStations, stations_.text());
    for (TerminalPage* t : terminals_) t->setSettings(stations_);
}

bool MainWindow::maySaveOver(const std::wstring& file)
{
    const OpenFile::Overwrite state = onDisk_.overwrite(narrow(file));
    if (state == OpenFile::Overwrite::Unread) return askYesNo(front(), text(IDS_SAVE_UNREAD));
    if (state == OpenFile::Overwrite::Changed && !askYesNo(front(), text(IDS_SAVE_CHANGED))) return false;
    FileLoss loss;
    try {
        loss = fileLoss(monitor::CommandFileReview::unsavedLines(narrow(file)));
    } catch (const std::exception& e) {
        showError(front(), widen(e.what()));
        return false;
    }
    if (!loss.any()) return true;
    std::wstring what;
    const auto add = [&what](const std::wstring& part) { what += (what.empty() ? L"" : L", ") + part; };
    if (loss.comments) add(text(IDS_LOSS_COMMENTS));
    if (loss.credential) add(text(IDS_LOSS_CREDENTIAL));
    for (const std::string& verb : loss.commands) add(widen(verb));
    return askYesNo(front(), text(IDS_SAVE_LOSS, what));
}

bool MainWindow::pagesMayClose()
{
    return std::all_of(pages_.begin(), pages_.end(), [](const auto& page) { return page->mayClose(); });
}

bool MainWindow::pagesMayGoWithout(UINT question)
{
    return std::all_of(pages_.begin(), pages_.end(), [question](const auto& page) { return page->mayGoWithout(question); });
}

bool MainWindow::unsaved(const monitor::SessionStatus& now) const
{
    return sessionOpen_ && now.open && onDisk_.unsaved(now.settings);
}

void MainWindow::leave(bool stops, std::function<void()> go)
{
    if (!pagesMayClose()) return;
    if (installing_) {
        // What it has set up is worth nothing before it ends.
        if (askYesNo(window_, text(IDS_INSTALL_CANCEL))) go();
        return;
    }
    const monitor::SessionStatus now = controller_->status();
    const bool busy = controller_->busy();
    if (stops && now.running && !askYesNo(front(), text(IDS_EXIT_RUNNING))) return;
    if (stops && !now.running && busy && !askYesNo(front(), text(IDS_EXIT_BUSY))) return;
    if (unsaved(now)) {
        const int answer = MessageBoxW(front(), text(IDS_SAVE_CHANGES, fileName()).c_str(), text(IDS_APP_TITLE).c_str(),
                                       MB_YESNOCANCEL | MB_ICONQUESTION);
        if (answer == IDYES) {
            // The save waits for the command that is running.
            if (controller_->busy()) controller_->cancel();
            save(false, std::move(go));
            return;
        }
        if (answer != IDNO) return;
    }
    go();
}

void MainWindow::endNow()
{
    WINDOWPLACEMENT place{};
    place.length = sizeof place;
    if (GetWindowPlacement(window_, &place)) writeSetting(kPlacement, &place, sizeof place);
    KillTimer(window_, kRefreshTimer);
    // A question on the screen will get no answer.
    io_.close(true);
    // Stops the machine and closes its media.  Windows ends the program when
    // this returns.
    controller_.reset();
}

void MainWindow::menuCommand(int id)
{
    if (id >= IDM_TAB_FIRST && id <= IDM_TAB_LAST) {
        showPage(id - IDM_TAB_FIRST);
        return;
    }
    if (id >= IDM_DISKETTE_RECENT_FIRST && id <= IDM_TAPE_RECENT_CLEAR) {
        const int drive = id >= IDM_TAPE_RECENT_FIRST ? 1 : 0;
        recentCommand(drive, id - (drive == 0 ? IDM_DISKETTE_RECENT_FIRST : IDM_TAPE_RECENT_FIRST));
        return;
    }
    switch (id) {
    case IDM_FILE_NEW: newMachine(); break;
    case IDM_FILE_OPEN: {
        const std::wstring file = chooseFile(window_, false, IDS_FILTER_CONFIG);
        if (!file.empty()) leave(true, [this, file] { open(file); });
        break;
    }
    case IDM_FILE_SAVE:
    case IDM_FILE_SAVE_AS:
        if (pagesMayGoWithout(IDS_CONFIG_SAVE_WITHOUT)) save(id == IDM_FILE_SAVE_AS);
        break;
    case IDM_FILE_EXIT: SendMessageW(window_, WM_CLOSE, 0, 0); break;
    case IDM_MACHINE_IPL: command("ipl"); break;
    case IDM_MACHINE_IPL_PAUSE: command("ipl pause"); break;
    case IDM_MACHINE_START: command("start"); break;
    case IDM_MACHINE_STOP: command("stop"); break;
    case IDM_MACHINE_RESET: command("reset"); break;
    case IDM_MACHINE_PANIC: command("panic"); break;
    case IDM_DISKETTE_NEW:
    case IDM_TAPE_NEW: {
        const std::string line = NewMediumDialog(id == IDM_TAPE_NEW, shown_.model).run(window_);
        if (!line.empty()) command(line);
        break;
    }
    case IDM_MACHINE_TERMINALS: networkTerminals_->show(); break;
    case IDM_MACHINE_STATIONS: configureStations(); break;
    case IDM_DISKETTE_INSERT: attach("diskette0", IDS_FILTER_DISKETTE); break;
    case IDM_DISKETTE_EJECT: command("eject diskette0"); break;
    case IDM_TAPE_MOUNT: attach("tape0", IDS_FILTER_TAPE); break;
    case IDM_TAPE_UNLOAD: command("eject tape0"); break;
    case IDM_HELP_ABOUT: DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_ABOUT), window_, aboutProc, 0); break;
    default: break;
    }
}

// ---- tasks and installations ---------------------------------------------------

void MainWindow::onTasks()
{
    const std::vector<TaskEvent> events = io_.takeTasks();
    std::vector<const host::InstallReport*> ended;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const TaskEvent& e = events[i];
        if (e.what == TaskEvent::What::InstallBegan) {
            installStarted_ = false;
            installReported_ = true;
            installTitle_ = releaseName(e.label);
            showBar(text(IDS_INSTALL_PREPARING));
            setInstalling(true);
        } else if (e.what == TaskEvent::What::InstallEnded) {
            setInstalling(false);
            hideBar();
            barTask_ = false;
            updateQuiet();
            leaveMedia();
            // Nothing to say when nothing was written.
            if (e.report.end != host::TaskEnd::Cancelled || installStarted_) ended.push_back(&e.report);
        } else if (e.what == TaskEvent::What::Began) {
            barTask_ = installing_ || e.kind == host::TaskKind::Install;
            if (barTask_) {
                installStarted_ = e.kind == host::TaskKind::Install;
                updateQuiet();
                showBar(!installStarted_ ? text(IDS_INSTALL_DOWNLOADING, widen(e.label))
                        : installing_    ? installTitle_
                                         : widen(e.label));
                continue;
            }
            // One that is over already needs no dialog.
            const bool over = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(i), events.end(),
                                          [](const TaskEvent& n) { return n.what == TaskEvent::What::Ended; });
            if (over) continue;
            const bool import = e.kind == host::TaskKind::Import;
            dialog_ = std::make_unique<TaskWindow>(window_, TaskWindow::Form::Dialog, [this] { controller_->cancel(); },
                                                   import ? text(IDS_IMPORT) : std::wstring());
            dialog_->begin(import ? text(IDS_IMPORTING, widen(e.label)) : widen(e.label));
        } else if (e.what == TaskEvent::What::Advanced) {
            TaskWindow* shown = barTask_ ? bar_.get() : dialog_.get();
            if (shown != nullptr) shown->advance(e.progress);
        } else {
            dialog_.reset();
            if (barTask_ && !installing_) hideBar();
            if (std::exchange(barTask_, false)) leaveMedia();
            updateQuiet();
        }
    }
    // Last: the dialogs wait for the user, and another installation may run.
    if (!ended.empty()) refresh();
    for (const host::InstallReport* report : ended) showInstallReport(*report);
}

void MainWindow::updateQuiet()
{
    // `autoinstall check` is a task too, without an installation.
    for (TerminalPage* t : terminals_) t->setQuiet(installing_ || barTask_);
}

void MainWindow::showBar(const std::wstring& label)
{
    const bool fresh = !bar_;
    if (fresh) bar_ = std::make_unique<TaskWindow>(window_, TaskWindow::Form::Bar, [this] { controller_->cancel(); });
    bar_->begin(label);
    if (fresh) layout();
}

void MainWindow::hideBar()
{
    bar_.reset();
    layout();
}

void MainWindow::newMachine()
{
    NewMachineWizard wizard(*this, {[this](std::function<void()> go) { leave(true, std::move(go)); },
                                    [this]() -> std::optional<std::wstring> {
                                        if (!unsaved(controller_->status())) return std::nullopt;
                                        return fileName();
                                    },
                                    [this] {
                                        return std::any_of(pages_.begin(), pages_.end(),
                                                           [](const auto& page) { return page->edited(); });
                                    }});
    wizard_ = &wizard;
    const std::optional<NewMachineWizard::Choice> choice = wizard.run();
    wizard_ = nullptr;
    if (!choice) return;
    if (choice->kind == NewMachineWizard::Kind::Import) {
        // As `savf import` typed in the monitor, after its question: onTasks
        // shows either and onFinished opens the new machine.
        run([request = choice->import](monitor::SimulatorSession& session) { session.importSaveFile(request); }, nullptr);
        return;
    }
    open(L"");
    if (choice->kind == NewMachineWizard::Kind::Install) {
        install(*choice);
        return;
    }
    run([disk = choice->disk](monitor::SimulatorSession& session) {
            session.applyConfiguration(sim36::gui::newMachine(disk));
        }, nullptr);
}

// As `autoinstall` typed in the monitor, on a new machine and without its
// question: onTasks shows either.
void MainWindow::install(const NewMachineWizard::Choice& choice)
{
    installReported_ = false;
    run(
        [request = choice.install](monitor::SimulatorSession& session) {
            session.applyConfiguration(sim36::gui::newMachine({}));
            session.autoInstall(request);
        },
        [this](const Result& result) {
            // Refused before it began.
            if (!installReported_) report(result);
        });
}

void MainWindow::setInstalling(bool on)
{
    installing_ = on;
    for (auto& page : pages_) page->setLocked(on);
    updateQuiet();
    if (on && consolePage() != nullptr) selectPage(*consolePage());
}

void MainWindow::showInstallReport(const host::InstallReport& done)
{
    std::wstring details = text(IDS_END_DISK, widen(done.disk)) + L"\r\n";
    if (done.end == host::TaskEnd::Cancelled) {
        showInstallEnd(window_, text(IDS_INSTALL_INCOMPLETE), details);
        return;
    }
    const auto line = [&details](UINT id, const std::string& value) {
        if (!value.empty()) details += L"\r\n" + text(id, widen(value)) + L"\r\n";
    };
    const auto list = [&details](UINT id, const std::vector<std::string>& names) {
        if (names.empty()) return;
        details += L"\r\n" + text(id) + L"\r\n";
        for (const std::string& n : names) details += L"    " + widen(withoutAsides(n)) + L"\r\n";
    };
    if (done.end == host::TaskEnd::Failed) {
        line(IDS_END_STEP, done.failure.step);
        line(IDS_END_REASON, done.failure.reason);
        line(IDS_END_HINT, done.failure.hint);
        showInstallEnd(window_, text(IDS_INSTALL_FAILED), details);
        return;
    }
    list(IDS_END_INSTALLED, done.installed);
    list(IDS_END_SKIPPED, done.skipped);
    list(IDS_END_DAMAGE, done.damage);
    showInstallEnd(window_, text(IDS_INSTALL_DONE, releaseName(done.release)), details);
}

void MainWindow::refresh()
{
    if (!controller_) return;
    shown_ = controller_->status();
    if (shown_.open) syncTerminals(shown_.guiStations);
    const bool busy = controller_->busy();
    const bool idle = sessionOpen_ && !busy;
    const struct {
        int id;
        bool on;
    } states[] = {
        {IDM_FILE_NEW, !busy},
        {IDM_FILE_OPEN, !busy},
        {IDM_FILE_SAVE, idle},
        {IDM_FILE_SAVE_AS, idle},
        {IDM_MACHINE_IPL, idle && !shown_.running},
        {IDM_MACHINE_IPL_PAUSE, idle && !shown_.running},
        {IDM_MACHINE_START, idle && shown_.constructed && !shown_.running && !shown_.poweredOff},
        {IDM_MACHINE_STOP, (idle && shown_.running) || (sessionOpen_ && busy && !installing_)},
        {IDM_MACHINE_RESET, idle && shown_.constructed},
        {IDM_MACHINE_PANIC, idle},
        {IDM_DISKETTE_NEW, idle},
        {IDM_DISKETTE_INSERT, idle},
        {IDM_DISKETTE_EJECT, idle && !shown_.diskette.empty()},
        {IDM_TAPE_NEW, idle},
        {IDM_TAPE_MOUNT, idle},
        {IDM_TAPE_UNLOAD, idle && !shown_.tape.empty()},
    };
    for (const auto& s : states) {
        EnableMenuItem(menu_, static_cast<UINT>(s.id), MF_BYCOMMAND | (s.on ? MF_ENABLED : MF_GRAYED));
        SendMessageW(toolbar_, TB_ENABLEBUTTON, static_cast<WPARAM>(s.id), MAKELPARAM(s.on, 0));
    }
    rememberMedia();
    const UINT state = !sessionOpen_          ? IDS_STATE_NONE
                       : busy                 ? IDS_STATE_BUSY
                       : shown_.running       ? IDS_STATE_RUNNING
                       // Off by POWER OFF is as good as not started: it needs an IPL.
                       : shown_.constructed && !shown_.poweredOff ? IDS_STATE_STOPPED
                                                                  : IDS_STATE_CONFIGURABLE;
    std::string media;
    for (const std::string& line : shown_.mediaLines) media += (media.empty() ? "" : "    ") + line;
    const std::wstring parts[] = {text(state), widen(media),
                                  shown_.multiplexerEndpoint.empty()
                                      ? std::wstring()
                                      : text(IDS_MULTIPLEXER, widen(shown_.multiplexerEndpoint))};
    for (WPARAM i = 0; i < 3; ++i) {
        // Unchanged text is not set again: the bar would flicker.
        std::wstring now(static_cast<std::size_t>(LOWORD(SendMessageW(status_, SB_GETTEXTLENGTHW, i, 0))) + 1, L'\0');
        SendMessageW(status_, SB_GETTEXTW, i, reinterpret_cast<LPARAM>(now.data()));
        now.resize(now.size() - 1);
        if (now != parts[i]) SendMessageW(status_, SB_SETTEXTW, i, reinterpret_cast<LPARAM>(parts[i].c_str()));
    }
    const int shown = shownPage();
    // The first page is the panel: the toolbar has its digits on every tab.
    for (int i = 0; i < static_cast<int>(pages_.size()); ++i)
        if (i == 0 || i == shown) pages_[static_cast<std::size_t>(i)]->refresh(shown_);
    if (networkTerminals_) networkTerminals_->refresh(shown_);
}

}  // namespace sim36::gui
