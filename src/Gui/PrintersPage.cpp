#include "Gui/PrintersPage.h"

// PrintDlgEx is declared only after COM.
#include <objbase.h>
#include <commdlg.h>

#include <algorithm>
#include <array>
#include <filesystem>

#include "Gui/Model/RowSync.h"
#include "Gui/PagePainter.h"
#include "Host/HostFile.h"
#include "Monitor/ConfigurationRenderer.h"

namespace sim36::gui {

namespace {

using JobState = host::PrintTrayJob::State;

constexpr wchar_t kClass[] = L"Sim36Printers";
constexpr UINT_PTR kTimer = 1;
constexpr UINT kTimerMilliseconds = 1000;
constexpr ULONGLONG kPollMilliseconds = 2000;
// Another program's changes are found only by looking.
constexpr ULONGLONG kScanMilliseconds = 5000;
constexpr UINT WM_APP_OPEN = WM_APP + 21;
constexpr int kSplitter = 6;
constexpr int kMinimumPane = 160;

host::PrintTray tray(const std::string& folder) { return host::PrintTray(std::filesystem::path(widen(folder))); }

UINT stateId(JobState state)
{
    switch (state) {
    case JobState::Printing: return IDS_JOB_PRINTING;
    case JobState::Finished: return IDS_JOB_FINISHED;
    case JobState::Incomplete: return IDS_JOB_INCOMPLETE;
    }
    return 0;
}

// In the middle of a row; returns the bar's width.
int placeBar(HWND bar, int x, int y, int row)
{
    SIZE s{};
    SendMessageW(bar, TB_GETMAXSIZE, 0, reinterpret_cast<LPARAM>(&s));
    const int height = std::min(row, static_cast<int>(s.cy));
    MoveWindow(bar, x, y + (row - height) / 2, s.cx, height, TRUE);
    return s.cx;
}

void showAll(std::initializer_list<HWND> windows, bool show)
{
    for (HWND w : windows) ShowWindow(w, show ? SW_SHOWNA : SW_HIDE);
}

// The printer's settings with the paper turned for the form.
void turnPaper(HGLOBAL settings, bool landscape)
{
    auto* mode = settings == nullptr ? nullptr : static_cast<DEVMODEW*>(GlobalLock(settings));
    if (mode == nullptr) return;
    mode->dmOrientation = landscape ? DMORIENT_LANDSCAPE : DMORIENT_PORTRAIT;
    mode->dmFields |= DM_ORIENTATION;
    GlobalUnlock(settings);
}

}  // namespace

struct PrintersPage::Scan {
    std::vector<TrayJob> jobs;
    std::string error;
};

PrintersPage::PrintersPage(Shell& shell, HWND parent) : Page(shell), wanted_(std::make_shared<std::atomic<int>>(0))
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, nullptr,
                              instance(), this);
    bar_ = createBar(IDC_PRINTERS_TOOLBAR, {{IDM_JOB_PRINT, IDS_JOB_PRINT},
                                            {IDM_JOB_SAVE_AS, IDS_JOB_SAVE_AS},
                                            {0, 0},
                                            {IDM_JOB_MARK_READ, IDS_JOB_MARK_READ},
                                            {IDM_JOB_MARK_UNREAD, IDS_JOB_MARK_UNREAD},
                                            {IDM_JOB_DELETE, IDS_JOB_DELETE},
                                            {IDM_JOB_CLEAR_ALL, IDS_JOB_CLEAR_ALL},
                                            {0, 0},
                                            {IDM_JOB_END, IDS_JOB_END}});
    list_ = std::make_unique<RowList>(window_, IDC_PRINTERS_JOBS,
                                      std::vector<RowList::Column>{{IDS_COLUMN_TIME, 110},
                                                                   {IDS_COLUMN_PRINTER, 50},
                                                                   {IDS_COLUMN_TITLE, 140},
                                                                   {IDS_COLUMN_PAGES, 45, true},
                                                                   {IDS_COLUMN_STATE, 70}},
                                      true, true, IDS_JOBS_NONE);
    list_->showSort(static_cast<int>(sort_), ascending_);
    pageBar_ = createBar(IDC_PRINTERS_PAGES, {{IDM_PAGE_PREVIOUS, IDS_PAGE_PREVIOUS},
                                              {IDM_PAGE_NEXT, IDS_PAGE_NEXT},
                                              {IDM_PAGE_FIT_WIDTH, IDS_PAGE_FIT_WIDTH}});
    pageLabel_ = CreateWindowExW(0, WC_STATICW, L"", WS_CHILD | SS_LEFTNOWORDWRAP | SS_CENTERIMAGE | SS_NOPREFIX, 0, 0, 0,
                                 0, window_, reinterpret_cast<HMENU>(IDC_PRINTERS_PAGE), instance(), nullptr);
    preview_ = std::make_unique<PrintPreview>(window_, IDC_PRINTERS_PREVIEW, [this] { showPageNumber(); });
    note_ = CreateWindowExW(0, WC_STATICW, L"", WS_CHILD | SS_CENTER | SS_NOPREFIX, 0, 0, 0, 0, window_,
                            reinterpret_cast<HMENU>(IDC_PRINTERS_NOTE), instance(), nullptr);
    useTray_ = CreateWindowExW(0, WC_BUTTONW, L"", WS_CHILD | WS_TABSTOP, 0, 0, 0, 0, window_,
                               reinterpret_cast<HMENU>(IDM_PRINTER_USE_TRAY), instance(), nullptr);
    showAll({bar_, list_->window(), pageBar_, preview_->window()}, false);
    worker_ = std::make_unique<Worker>(window_);
    dpiChanged(dpiOf(parent));
    preview_->show(nullptr, text(IDS_JOB_SELECT), false);
    updateActions();
    // Runs while another tab is shown too: this one's title counts.
    SetTimer(window_, kTimer, kTimerMilliseconds, nullptr);
}

PrintersPage::~PrintersPage()
{
    KillTimer(window_, kTimer);
    ++*wanted_;
    worker_.reset();
    SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
    preview_.reset();
    DestroyWindow(window_);
    DeleteObject(font_);
}

HWND PrintersPage::createBar(int id, const std::vector<std::pair<int, UINT>>& buttons)
{
    HWND bar = CreateWindowExW(0, TOOLBARCLASSNAMEW, L"",
                               WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_LIST | CCS_NODIVIDER |
                                   CCS_NORESIZE | CCS_NOPARENTALIGN,
                               0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance(), nullptr);
    SendMessageW(bar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(bar, TB_SETBITMAPSIZE, 0, MAKELPARAM(0, 0));
    for (const auto& b : buttons) {
        const std::wstring label = b.first == 0 ? std::wstring() : text(b.second);
        TBBUTTON t{};
        t.iBitmap = b.first == 0 ? 0 : I_IMAGENONE;
        t.idCommand = b.first;
        t.fsState = TBSTATE_ENABLED;
        t.fsStyle = static_cast<BYTE>(b.first == 0 ? BTNS_SEP : BTNS_AUTOSIZE | BTNS_SHOWTEXT);
        if (b.first == IDM_PAGE_FIT_WIDTH) t.fsStyle |= BTNS_CHECK;
        t.iString = b.first == 0 ? 0 : reinterpret_cast<INT_PTR>(label.c_str());
        SendMessageW(bar, TB_ADDBUTTONSW, 1, reinterpret_cast<LPARAM>(&t));
    }
    return bar;
}

LRESULT CALLBACK PrintersPage::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<PrintersPage*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    // The controls notify while they are being made.
    return self != nullptr && self->worker_ ? self->handle(message, wp, lp) : DefWindowProcW(window, message, wp, lp);
}

LRESULT PrintersPage::handle(UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_SIZE: layout(); return 0;
    case WM_TIMER: tick(); return 0;
    case WM_APP_WORKED: Worker::finish(lp); return 0;
    case WM_APP_OPEN:
        openPosted_ = false;
        openSelected();
        return 0;
    case WM_COMMAND: command(LOWORD(wp)); return 0;
    case WM_NOTIFY: {
        const auto* n = reinterpret_cast<const NMHDR*>(lp);
        LRESULT result = 0;
        if (list_->notify(n, result)) return result;
        if (n->hwndFrom != list_->window()) return 0;
        if (n->code == LVN_COLUMNCLICK) sortBy(reinterpret_cast<const NMLISTVIEW*>(lp)->iSubItem);
        // One selection makes several of these.
        const bool moved = n->code == LVN_ITEMCHANGED || n->code == LVN_ODSTATECHANGED;
        if (moved && !list_->updating() && !openPosted_) openPosted_ = PostMessageW(window_, WM_APP_OPEN, 0, 0) != 0;
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wp) == list_->window()) contextMenu(lp);
        return 0;
    // What is left between the list and the preview is the splitter.
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wp) == window_ && LOWORD(lp) == HTCLIENT) {
            POINT p{};
            GetCursorPos(&p);
            ScreenToClient(window_, &p);
            RECT r{};
            GetWindowRect(list_->window(), &r);
            MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&r), 2);
            const bool over = IsWindowVisible(list_->window()) && p.x >= r.right && p.x < r.right + scaled(window_, kSplitter);
            SetCursor(LoadCursorW(nullptr, over ? IDC_SIZEWE : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        RECT r{};
        GetWindowRect(list_->window(), &r);
        MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&r), 2);
        const int x = GET_X_LPARAM(lp);
        if (IsWindowVisible(list_->window()) && x >= r.right && x < r.right + scaled(window_, kSplitter)) {
            dragging_ = true;
            SetCapture(window_);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (dragging_) drag(GET_X_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        if (dragging_) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED: dragging_ = false; return 0;
    default: break;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

std::wstring PrintersPage::title() const
{
    return unread_ > 0 ? text(IDS_TAB_PRINTERS_UNREAD, std::to_wstring(unread_)) : text(IDS_TAB_PRINTERS);
}

void PrintersPage::focus()
{
    SetFocus(IsWindowVisible(list_->window()) ? list_->window() : IsWindowVisible(useTray_) ? useTray_ : window_);
}

bool PrintersPage::translate(MSG& message)
{
    if (message.message != WM_KEYDOWN || !IsWindowVisible(list_->window())) return false;
    const bool control = GetKeyState(VK_CONTROL) < 0;
    const bool list = message.hwnd == list_->window();
    if (control && message.wParam == 'P') command(IDM_JOB_PRINT);
    else if (control && message.wParam == 'A' && list) list_->selectAll();
    else if (!control && message.wParam == VK_DELETE && list) command(IDM_JOB_DELETE);
    else return false;
    return true;
}

// ---- layout ------------------------------------------------------------------

void PrintersPage::layout()
{
    RECT r{};
    GetClientRect(window_, &r);
    const int width = static_cast<int>(r.right);
    const int height = static_cast<int>(r.bottom);
    const int gap = scaled(window_, 6);
    const int row = scaled(window_, 28);
    placeBar(bar_, 0, 0, row);
    const int splitter = scaled(window_, kSplitter);
    const int least = std::min(scaled(window_, kMinimumPane), width / 2);
    const int left = std::clamp(static_cast<int>(width * split_), least, std::max(least, width - splitter - least));
    const int right = left + splitter;
    MoveWindow(list_->window(), 0, row, left, std::max(0, height - row), TRUE);
    const int pages = placeBar(pageBar_, right, row, row);
    MoveWindow(pageLabel_, right + pages + gap, row, std::max(0, width - right - pages - gap), row, TRUE);
    MoveWindow(preview_->window(), right, 2 * row, std::max(0, width - right), std::max(0, height - 2 * row), TRUE);
    const int button = std::min(width, scaled(window_, 200));
    MoveWindow(note_, 0, height / 3, width, row, TRUE);
    MoveWindow(useTray_, (width - button) / 2, height / 3 + row, button, row, TRUE);
}

void PrintersPage::drag(int x)
{
    RECT r{};
    GetClientRect(window_, &r);
    if (r.right <= 0) return;
    split_ = std::clamp(static_cast<double>(x) / r.right, 0.1, 0.9);
    layout();
    UpdateWindow(window_);
}

void PrintersPage::dpiChanged(int dpi)
{
    HFONT old = font_;
    font_ = messageFont(dpi);
    for (HWND w : {bar_, pageBar_, pageLabel_, note_, useTray_})
        SendMessageW(w, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    for (HWND bar : {bar_, pageBar_}) {
        SendMessageW(bar, TB_SETPADDING, 0, MAKELPARAM(MulDiv(12, dpi, 96), MulDiv(6, dpi, 96)));
        SendMessageW(bar, TB_AUTOSIZE, 0, 0);
    }
    list_->dpiChanged(dpi, font_);
    preview_->setFont(font_);
    if (old != nullptr) DeleteObject(old);
    layout();
    preview_->dpiChanged();
}

// ---- the printers and their jobs ---------------------------------------------

void PrintersPage::sessionStarted()
{
    polled_ = 0;
    pollPrinters();
}

void PrintersPage::refresh(const monitor::SessionStatus& status)
{
    constructed_ = status.constructed;
    updateActions();
}

void PrintersPage::tick()
{
    const ULONGLONG now = GetTickCount64();
    if (now - polled_ >= kPollMilliseconds) pollPrinters();
    const TrayJob* job = open_.empty() ? nullptr : find(open_);
    const bool printing = job != nullptr && job->job.state == JobState::Printing;
    if (host::PrintTray::changes() != changes_ || now - scanned_ >= kScanMilliseconds) scan();
    if (printing && !loading_ && IsWindowVisible(window_)) load(*job, true);
}

void PrintersPage::pollPrinters()
{
    if (polling_) return;
    polling_ = true;
    polled_ = GetTickCount64();
    struct Found {
        bool filled = false;
        TrayPrinters printers;
    };
    auto found = std::make_shared<Found>();
    shell_.poll(
        [found](monitor::SimulatorSession& session) {
            found->printers = trayPrinters(session.definition());
            found->filled = true;
        },
        [this, found](const Shell::Result&) {
            polling_ = false;
            if (found->filled) setPrinters(std::move(found->printers));
        });
}

void PrintersPage::setPrinters(TrayPrinters printers)
{
    const bool changed = !known_ || !(printers == printers_);
    printers_ = std::move(printers);
    known_ = true;
    if (!changed) return;
    const bool any = !printers_.folders.empty();
    const bool focused = IsChild(window_, GetFocus()) != FALSE;
    showAll({bar_, list_->window(), pageBar_, pageLabel_, preview_->window()}, any);
    showAll({note_}, !any);
    showAll({useTray_}, !any && !printers_.defaultPrinter.empty());
    SetWindowTextW(useTray_, text(IDS_USE_TRAY, widen(printers_.defaultPrinter)).c_str());
    updateActions();
    layout();
    if (focused) focus();
    scan();
}

void PrintersPage::scan()
{
    if (scanning_) {
        rescan_ = true;
        return;
    }
    scanning_ = true;
    // Before the scan: a change during it starts another.
    changes_ = host::PrintTray::changes();
    scanned_ = GetTickCount64();
    auto found = std::make_shared<Scan>();
    worker_->post(
        [found, folders = printers_.folders] {
            for (const std::string& folder : folders) {
                std::string error;
                for (host::PrintTrayJob& job : tray(folder).list(error)) found->jobs.push_back({folder, std::move(job)});
                if (found->error.empty()) found->error = error;
            }
        },
        [this, found] {
            scanning_ = false;
            take(*found);
            if (rescan_) {
                rescan_ = false;
                scan();
            }
        });
}

void PrintersPage::take(Scan& found)
{
    jobs_ = std::move(found.jobs);
    fillList();
    const int unread = unreadJobs(jobs_);
    if (unread != unread_) {
        unread_ = unread;
        shell_.titleChanged(*this);
    }
    const TrayJob* job = open_.empty() ? nullptr : find(open_);
    if (!open_.empty() && job == nullptr) {
        open_.clear();
        ++*wanted_;
    }
    if (open_.empty())
        preview_->show(nullptr, found.error.empty() ? text(IDS_JOB_SELECT) : widen(found.error), false);
    // The job ended while it was open: its last pages are there now.
    else if (job->job.state != openState_ && IsWindowVisible(window_)) load(*job, true);
    updateActions();
}

void PrintersPage::fillList()
{
    sortJobs(jobs_, sort_, ascending_);
    std::vector<RowList::Row> rows;
    rows.reserve(jobs_.size());
    for (const TrayJob& j : jobs_)
        rows.push_back({jobKey(j),
                        {widen(localTimeText(j.job.started)), widen(j.job.station), widen(j.job.title),
                         j.job.pages > 0 ? std::to_wstring(j.job.pages) : std::wstring(), text(stateId(j.job.state))},
                        isUnread(j)});
    list_->setRows(std::move(rows));
}

void PrintersPage::sortBy(int column)
{
    const auto to = static_cast<JobColumn>(column);
    ascending_ = to == sort_ ? !ascending_ : to != JobColumn::Time;
    sort_ = to;
    list_->showSort(column, ascending_);
    fillList();
}

const TrayJob* PrintersPage::find(const std::string& key) const
{
    const auto it = std::find_if(jobs_.begin(), jobs_.end(), [&key](const TrayJob& j) { return jobKey(j) == key; });
    return it == jobs_.end() ? nullptr : &*it;
}

std::vector<const TrayJob*> PrintersPage::selected() const
{
    std::vector<const TrayJob*> found;
    for (const std::string& key : list_->selected())
        if (const TrayJob* job = find(key)) found.push_back(job);
    return found;
}

// ---- the open job ------------------------------------------------------------

void PrintersPage::openSelected()
{
    const std::vector<const TrayJob*> jobs = selected();
    // Several selected: the open job stays.
    if (jobs.size() == 1 && jobKey(*jobs.front()) != open_) load(*jobs.front(), false);
    updateActions();
}

void PrintersPage::load(const TrayJob& job, bool again)
{
    struct Loaded {
        bool skipped = false;
        bool good = false;
        std::string error;
        std::shared_ptr<host::PrinterDocument> document = std::make_shared<host::PrinterDocument>();
    };
    auto loaded = std::make_shared<Loaded>();
    const int number = ++*wanted_;
    open_ = jobKey(job);
    openState_ = job.job.state;
    loading_ = true;
    const bool mark = isUnread(job);
    worker_->post(
        [loaded, number, mark, wanted = wanted_, folder = job.folder, id = job.job.id] {
            // The selection has moved on.
            loaded->skipped = *wanted != number;
            if (loaded->skipped) return;
            host::PrintTray jobs = tray(folder);
            loaded->good = jobs.document(id, *loaded->document, loaded->error);
            std::string ignored;
            if (loaded->good && mark) jobs.setRead(id, true, ignored);
        },
        [this, loaded, number, again] {
            if (loaded->skipped || *wanted_ != number) return;
            loading_ = false;
            preview_->show(loaded->good ? loaded->document : nullptr, widen(loaded->error), again);
            updateActions();
            if (host::PrintTray::changes() != changes_) scan();
        });
}

void PrintersPage::showPageNumber()
{
    std::wstring label;
    if (preview_->pages() > 0) {
        label = text(IDS_PAGE_OF, std::to_wstring(preview_->page() + 1));
        label.replace(label.find(L"%2"), 2, std::to_wstring(preview_->pages()));
    }
    if (windowText(pageLabel_) != label) SetWindowTextW(pageLabel_, label.c_str());
    updateActions();
}

// ---- actions -----------------------------------------------------------------

void PrintersPage::updateActions()
{
    if (!preview_ || !worker_) return;
    const std::vector<const TrayJob*> jobs = selected();
    auto any = [&jobs](bool (*test)(const TrayJob&)) {
        return std::any_of(jobs.begin(), jobs.end(), [test](const TrayJob* j) { return test(*j); });
    };
    const bool one = jobs.size() == 1;
    const bool ended = any([](const TrayJob& j) { return j.job.state != JobState::Printing; });
    const bool finished =
        std::any_of(jobs_.begin(), jobs_.end(), [](const TrayJob& j) { return j.job.state == JobState::Finished; });
    const bool here = one && std::count(printers_.stations.begin(), printers_.stations.end(), jobs.front()->job.station) > 0;
    const struct {
        HWND bar;
        int id;
        bool on;
    } states[] = {
        {bar_, IDM_JOB_PRINT, one && ended && jobKey(*jobs.front()) == open_ && preview_->pages() > 0},
        {bar_, IDM_JOB_SAVE_AS, one && ended},
        {bar_, IDM_JOB_MARK_READ, any(isUnread)},
        {bar_, IDM_JOB_MARK_UNREAD, any([](const TrayJob& j) { return j.job.read; })},
        {bar_, IDM_JOB_DELETE, ended},
        {bar_, IDM_JOB_CLEAR_ALL, finished},
        {bar_, IDM_JOB_END, here && jobs.front()->job.state == JobState::Printing && constructed_},
        {pageBar_, IDM_PAGE_PREVIOUS, preview_->page() > 0},
        {pageBar_, IDM_PAGE_NEXT, preview_->page() + 1 < preview_->pages()},
        {pageBar_, IDM_PAGE_FIT_WIDTH, preview_->pages() > 0},
    };
    for (const auto& s : states)
        if ((SendMessageW(s.bar, TB_ISBUTTONENABLED, static_cast<WPARAM>(s.id), 0) != 0) != s.on)
            SendMessageW(s.bar, TB_ENABLEBUTTON, static_cast<WPARAM>(s.id), MAKELPARAM(s.on, 0));
    SendMessageW(pageBar_, TB_CHECKBUTTON, IDM_PAGE_FIT_WIDTH, MAKELPARAM(preview_->fitWidth(), 0));

    const std::wstring line = text(constructed_ ? IDS_NO_TRAY_RESET : IDS_NO_TRAY);
    if (windowText(note_) != line) SetWindowTextW(note_, line.c_str());
    if ((IsWindowEnabled(useTray_) != FALSE) == constructed_) EnableWindow(useTray_, !constructed_);
}

void PrintersPage::contextMenu(LPARAM lp)
{
    if (list_->selected().empty()) return;
    HMENU menu = LoadMenuW(instance(), MAKEINTRESOURCEW(IDR_MENU_JOB));
    HMENU popup = GetSubMenu(menu, 0);
    for (int i = 0; i < GetMenuItemCount(popup); ++i) {
        const UINT id = GetMenuItemID(popup, i);
        const bool on = SendMessageW(bar_, TB_ISBUTTONENABLED, id, 0) > 0;
        if (id != 0) EnableMenuItem(popup, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
    }
    const POINT p = list_->menuPoint(lp);
    TrackPopupMenu(popup, TPM_LEFTALIGN | TPM_RIGHTBUTTON, p.x, p.y, 0, window_, nullptr);
    DestroyMenu(menu);
}

void PrintersPage::command(int id)
{
    // Keys come here too, with the button off.
    if (id >= IDM_JOB_PRINT && id <= IDM_JOB_END && SendMessageW(bar_, TB_ISBUTTONENABLED, static_cast<WPARAM>(id), 0) <= 0)
        return;
    switch (id) {
    case IDM_JOB_PRINT: print(); break;
    case IDM_JOB_SAVE_AS: saveAs(); break;
    case IDM_JOB_MARK_READ:
    case IDM_JOB_MARK_UNREAD: {
        const bool read = id == IDM_JOB_MARK_READ;
        std::vector<std::pair<std::string, std::string>> jobs;
        for (const TrayJob* j : selected())
            if (j->job.state != JobState::Printing) jobs.emplace_back(j->folder, j->job.id);
        change([read](host::PrintTray& t, const std::string& job, std::string& error) { return t.setRead(job, read, error); },
               jobs);
        break;
    }
    case IDM_JOB_DELETE: {
        std::vector<std::pair<std::string, std::string>> jobs;
        for (const TrayJob* j : selected())
            if (j->job.state != JobState::Printing) jobs.emplace_back(j->folder, j->job.id);
        // The list may change while the question is up.
        if (jobs.empty() || !askYesNo(shell_.window(), jobs.size() == 1 ? text(IDS_JOB_DELETE_ONE)
                                                                         : text(IDS_JOB_DELETE_MANY, std::to_wstring(jobs.size()))))
            break;
        change([](host::PrintTray& t, const std::string& job, std::string& error) { return t.remove(job, error); }, jobs);
        break;
    }
    case IDM_JOB_CLEAR_ALL: clearAll(); break;
    case IDM_JOB_END: endJob(); break;
    case IDM_PAGE_PREVIOUS: preview_->turnTo(preview_->page() - 1); break;
    case IDM_PAGE_NEXT: preview_->turnTo(preview_->page() + 1); break;
    case IDM_PAGE_FIT_WIDTH:
        preview_->setFitWidth(!preview_->fitWidth());
        updateActions();
        break;
    case IDM_PRINTER_USE_TRAY: useTray(); break;
    default: break;
    }
}

void PrintersPage::change(const Change& what, const std::vector<std::pair<std::string, std::string>>& jobs)
{
    auto error = std::make_shared<std::string>();
    worker_->post(
        [what, jobs, error] {
            for (const auto& job : jobs) {
                host::PrintTray t = tray(job.first);
                std::string why;
                if (!what(t, job.second, why) && error->empty()) *error = why;
            }
        },
        [this, error] {
            scan();
            if (!error->empty()) showError(shell_.window(), widen(*error));
        });
}

void PrintersPage::clearAll()
{
    if (!askYesNo(shell_.window(), text(IDS_JOB_CLEAR_CONFIRM))) return;
    auto error = std::make_shared<std::string>();
    worker_->post(
        [error, folders = printers_.folders] {
            for (const std::string& folder : folders) {
                int removed = 0;
                std::string why;
                if (!tray(folder).removeFinished(removed, why) && error->empty()) *error = why;
            }
        },
        [this, error] {
            scan();
            if (!error->empty()) showError(shell_.window(), widen(*error));
        });
}

void PrintersPage::endJob()
{
    const std::vector<const TrayJob*> jobs = selected();
    if (jobs.size() == 1) shell_.command("end " + jobs.front()->job.station);
}

void PrintersPage::saveAs()
{
    using Format = host::PrintTray::Format;
    const std::vector<const TrayJob*> jobs = selected();
    if (jobs.size() != 1) return;
    // The list may change while the dialog is up.
    const std::string folder = jobs.front()->folder;
    const std::string id = jobs.front()->job.id;
    int type = 1;
    const std::wstring file = chooseFile(shell_.window(), true, IDS_FILTER_JOB,
                                         widen(suggestedFileName(jobs.front()->job)), L"pdf", true, &type);
    if (file.empty()) return;
    const Format format = type == 2 ? Format::Text : type == 3 ? Format::Raw : Format::Pdf;
    auto error = std::make_shared<std::string>();
    worker_->post(
        [error, folder, id, file, format] { tray(folder).exportJob(id, format, std::filesystem::path(file), true, *error); },
        [this, error] {
            if (!error->empty()) showError(shell_.window(), widen(*error));
        });
}

void PrintersPage::print()
{
    const PrintPreview::Document document = preview_->document();
    const TrayJob* job = find(open_);
    if (!document || job == nullptr) return;
    const std::wstring name = widen(job->job.title.empty() ? job->job.id : job->job.title);
    const auto current = static_cast<std::size_t>(preview_->page());

    std::array<PRINTPAGERANGE, 16> ranges{};
    PRINTDLGEXW d{};
    d.lStructSize = sizeof d;
    d.hwndOwner = shell_.window();
    d.nStartPage = START_PAGE_GENERAL;
    // The default printer's settings, for the paper's direction.  Without a
    // default printer the dialog starts from its own.
    d.Flags = PD_RETURNDEFAULT | PD_NOWARNING | PD_NOPAGENUMS;
    if (SUCCEEDED(PrintDlgExW(&d))) turnPaper(d.hDevMode, document->form.width > document->form.height);
    d.Flags = PD_RETURNDC | PD_USEDEVMODECOPIESANDCOLLATE | PD_NOSELECTION;
    d.nPageRanges = 1;
    d.nMaxPageRanges = static_cast<DWORD>(ranges.size());
    d.lpPageRanges = ranges.data();
    ranges[0] = {1, static_cast<DWORD>(document->pages.size())};
    d.nMinPage = 1;
    d.nMaxPage = static_cast<DWORD>(document->pages.size());
    d.nCopies = 1;
    const HRESULT shown = PrintDlgExW(&d);
    if (d.hDevMode != nullptr) GlobalFree(d.hDevMode);
    if (d.hDevNames != nullptr) GlobalFree(d.hDevNames);
    if (FAILED(shown)) showError(shell_.window(), text(IDS_NO_PRINT_DIALOG));
    if (FAILED(shown) || d.dwResultAction != PD_RESULT_PRINT || d.hDC == nullptr) {
        if (d.hDC != nullptr) DeleteDC(d.hDC);
        return;
    }

    std::vector<std::size_t> pages;
    if ((d.Flags & PD_CURRENTPAGE) != 0) {
        pages.push_back(current);
    } else if ((d.Flags & PD_PAGENUMS) != 0) {
        for (DWORD i = 0; i < d.nPageRanges; ++i)
            for (DWORD p = ranges[i].nFromPage; p <= ranges[i].nToPage && p <= d.nMaxPage; ++p)
                if (p > 0) pages.push_back(p - 1);
    } else {
        for (std::size_t p = 0; p < document->pages.size(); ++p) pages.push_back(p);
    }
    auto good = std::make_shared<bool>(false);
    worker_->post(
        [good, dc = d.hDC, name, document, pages] {
            *good = printPages(dc, name, *document, pages);
            DeleteDC(dc);
        },
        [this, good] {
            if (!*good) showError(shell_.window(), text(IDS_JOB_NOT_PRINTED));
        });
}

void PrintersPage::useTray()
{
    std::string folder;
    try {
        folder = narrow((host::HostFile::userDataDirectory() / "output").wstring());
    } catch (const std::exception& e) {
        showError(shell_.window(), widen(e.what()));
        return;
    }
    shell_.command("set station " + printers_.defaultPrinter + " output tray " +
                   monitor::ConfigurationRenderer::quoteArgument(folder));
    polled_ = 0;
    pollPrinters();
}

}  // namespace sim36::gui
