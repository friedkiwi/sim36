#include "Gui/ConfigPage.h"

#include <shellapi.h>

#include <algorithm>
#include <filesystem>
#include <optional>

#include "Configuration/SettingRules.h"
#include "Firmware/FirmwareDownload.h"
#include "Gui/AdvancedSettings.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Storage/BlankMedia.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36Config";
constexpr ULONGLONG kPollMilliseconds = 200;
constexpr int kFirmwareRows = 2;
// From the controls of one firmware row to the next.
constexpr int kRowStep = IDC_CFG_ROS2_PATH - IDC_CFG_ROS_PATH;
constexpr int kLines = 8;

const std::vector<FieldBinding>& bindings(int form)
{
    using K = FieldKind;
    static const std::vector<FieldBinding> all[] = {
        {{IDC_CFG_MODEL, K::List, "machine", "model"},
         {IDC_CFG_STORAGE, K::EditList, "machine", "storage"},
         {IDC_CFG_CSP_TYPE, K::List, "machine", "csp-type"},
         {IDC_CFG_CSP_ATTACHMENTS, K::List, "machine", "csp-attachments"},
         {IDC_CFG_IPL_SOURCE, K::List, "machine", "ipl-source"},
         {IDC_CFG_IPL_TYPE, K::List, "machine", "ipl-type"},
         {IDC_CFG_IPL_OPTION, K::Edit, "machine", "ipl-option"},
         {IDC_CFG_ROS_PATH, K::Edit, "firmware", "5362"},
         {IDC_CFG_ROS2_PATH, K::Edit, "firmware", "5362-panel"}},
        {{IDC_CFG_DISK, K::Edit, "disk0", "path"},
         {IDC_CFG_DISK_RW, K::Option, "disk0", "mode", "rw"},
         {IDC_CFG_DISK_RO, K::Option, "disk0", "mode", "ro"},
         {IDC_CFG_DISK_OVERLAY, K::Option, "disk0", "mode", "overlay"},
         {IDC_CFG_CACHE, K::Edit, "autoinstall", "cache"}},
        {{IDC_CFG_STATION_ID, K::List, nullptr, "id"},
         {IDC_CFG_STATION_ROLE, K::List, nullptr, "role"},
         {IDC_CFG_STATION_DEVICE, K::List, nullptr, "device-code"},
         {IDC_CFG_STATION_ACCESS, K::List, nullptr, "access"},
         {IDC_CFG_STATION_LISTEN, K::Edit, nullptr, "listen"},
         {IDC_CFG_STATION_OUTPUT, K::List, nullptr, "output"},
         {IDC_CFG_STATION_PATH, K::Edit, nullptr, "output-path"},
         {IDC_CFG_STATION_PAPER, K::List, nullptr, "paper"},
         {IDC_CFG_STATION_SIGNON, K::Switch, nullptr, "signon-at-ipl"},
         {IDC_CFG_MULTIPLEX, K::Switch, "terminal", "multiplex", nullptr, "network"},
         {IDC_CFG_MULTIPLEX_LISTEN, K::Edit, "multiplex", "listen", nullptr, "network"}},
        {{IDC_CFG_LINE_SNUSNU, K::Switch, nullptr, "snusnu-link"},
         {IDC_CFG_LINE_TOKEN, K::Edit, nullptr, "snusnu-token"}},
        {{IDC_CFG_WORK_AREA, K::Edit, "machine", "task-work-area-sectors"},
         {IDC_CFG_ROUTER_KEY, K::Edit, "machine", "signon-router-key"},
         {IDC_CFG_USE_ROUTER, K::Switch, "machine", "signon-use-router"},
         {IDC_CFG_SIGNON_STATEMENT, K::Switch, "machine", "signon-statement"},
         {IDC_CFG_SIGNON_REQUEST, K::Switch, "machine", "signon-request"},
         {IDC_CFG_AUTO_SIGNON, K::Switch, "machine", "listener-auto-signon"},
         {IDC_CFG_WS_INTERACTIVE, K::Switch, "machine", "ws-interactive"},
         {IDC_CFG_HOST_MODEL, K::Edit, "machine", "host-model"},
         {IDC_CFG_HOST_FEATURE, K::Edit, "machine", "host-processor-feature"},
         {IDC_CFG_HOST_PROCESSOR, K::Edit, "machine", "host-processor-model"}},
    };
    return all[form];
}

constexpr struct {
    UINT dialog;
    const char* page;
} kForms[] = {
    {IDD_CONFIG_MACHINE, "machine"},      {IDD_CONFIG_STORAGE, "storage"},   {IDD_CONFIG_STATIONS, "stations"},
    {IDD_CONFIG_LINES, "communications"}, {IDD_CONFIG_ADVANCED, "advanced"},
};

// The form with a field, behind its Advanced settings button if need be.
int formOf(const ConfigDraft::Field& f)
{
    // The displays' transports are settings of the stations.
    const std::string page = f.page == "network" ? "stations" : f.page;
    const auto at = std::find_if(std::begin(kForms), std::end(kForms), [&page](const auto& form) { return page == form.page; });
    return static_cast<int>(at - std::begin(kForms));
}

// A station's settings from the top down; the first control of each row
// decides whether it is shown.
const std::vector<std::vector<int>> kStationRows = {
    {IDC_CFG_STATION_ID, IDC_CFG_STATION_ID_LABEL},
    {IDC_CFG_STATION_ROLE, IDC_CFG_STATION_ROLE_LABEL},
    {IDC_CFG_STATION_DEVICE, IDC_CFG_STATION_DEVICE_LABEL},
    {IDC_CFG_STATION_ACCESS, IDC_CFG_STATION_ACCESS_LABEL},
    {IDC_CFG_STATION_OUTPUT, IDC_CFG_STATION_OUTPUT_LABEL},
    {IDC_CFG_STATION_LISTEN, IDC_CFG_STATION_LISTEN_LABEL},
    {IDC_CFG_STATION_PATH, IDC_CFG_STATION_PATH_LABEL, IDC_CFG_STATION_BROWSE},
    {IDC_CFG_STATION_PAPER, IDC_CFG_STATION_PAPER_LABEL},
    {IDC_CFG_STATION_SIGNON},
};

void addColumn(HWND list, int index, const std::wstring& title, int width)
{
    LVCOLUMNW c{};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    c.pszText = const_cast<wchar_t*>(title.c_str());
    c.cx = width;
    c.iSubItem = index;
    ListView_InsertColumn(list, index, &c);
}

void setCell(HWND list, int row, int column, const std::wstring& text)
{
    wchar_t now[256] = L"";
    ListView_GetItemText(list, row, column, now, 256);
    if (text != now) ListView_SetItemText(list, row, column, const_cast<wchar_t*>(text.c_str()));
}

void setRows(HWND list, int count)
{
    while (ListView_GetItemCount(list) > count) ListView_DeleteItem(list, ListView_GetItemCount(list) - 1);
    while (ListView_GetItemCount(list) < count) {
        LVITEMW item{};
        item.mask = LVIF_IMAGE;
        item.iItem = ListView_GetItemCount(list);
        item.iImage = I_IMAGENONE;
        ListView_InsertItem(list, &item);
    }
}

// The warning sign beside a row, or none.
void markRow(HWND list, int row, bool bad)
{
    LVITEMW item{};
    item.mask = LVIF_IMAGE;
    item.iItem = row;
    ListView_GetItem(list, &item);
    const int image = bad ? 0 : I_IMAGENONE;
    if (item.iImage == image) return;
    item.iImage = image;
    ListView_SetItem(list, &item);
}

void selectRow(HWND list, int row)
{
    if (row < 0 || ListView_GetNextItem(list, -1, LVNI_SELECTED) == row) return;
    ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list, row, FALSE);
}

struct CommandsView {
    std::wstring text;
    HFONT font = nullptr;
};

INT_PTR CALLBACK commandsProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    auto* view = reinterpret_cast<CommandsView*>(GetWindowLongPtrW(dialog, DWLP_USER));
    HWND edit = GetDlgItem(dialog, IDC_COMMANDS_TEXT);
    switch (message) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        view = reinterpret_cast<CommandsView*>(lp);
        view->font = fixedFont(dpiOf(dialog), 9);
        SetWindowFont(edit, view->font, FALSE);
        SetWindowTextW(edit, view->text.c_str());
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_COMMANDS_COPY) {
            Edit_SetSel(edit, 0, -1);
            SendMessageW(edit, WM_COPY, 0, 0);
        } else if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
        }
        return TRUE;
    case WM_DESTROY:
        DeleteObject(view->font);
        return TRUE;
    default: return FALSE;
    }
}

std::string currentFolder()
{
    std::error_code ec;
    return std::filesystem::current_path(ec).u8string();
}

}  // namespace

ConfigPage::ConfigPage(Shell& shell, HWND parent) : Page(shell)
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    draft_.reset({});
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, nullptr,
                              instance(), this);
    SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    create();
}

ConfigPage::~ConfigPage()
{
    SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
    for (auto& form : forms_) form.reset();
    DestroyWindow(window_);
    if (images_ != nullptr) ImageList_Destroy(images_);
}

// A dialog takes its size from the DPI it is created at.
void ConfigPage::create()
{
    showing_ = true;
    last_ = nullptr;
    for (auto& form : forms_) form.reset();
    if (frame_ != nullptr) DestroyWindow(frame_);
    if (images_ != nullptr) ImageList_Destroy(images_);
    frame_ = CreateDialogParamW(instance(), MAKEINTRESOURCEW(IDD_CONFIG), window_, frameProc, reinterpret_cast<LPARAM>(this));

    const int size = scaled(window_, 16);
    images_ = ImageList_Create(size, size, ILC_COLOR32 | ILC_MASK, 1, 1);
    auto icon = static_cast<HICON>(LoadImageW(nullptr, IDI_WARNING, IMAGE_ICON, size, size, LR_SHARED));
    ImageList_AddIcon(images_, icon);
    HWND pages = GetDlgItem(frame_, IDC_CONFIG_PAGES);
    ListView_SetExtendedListViewStyle(pages, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetImageList(pages, images_, LVSIL_SMALL);
    RECT r{};
    GetClientRect(pages, &r);
    addColumn(pages, 0, {}, r.right);
    setRows(pages, FormCount);
    for (int i = 0; i < FormCount; ++i) setCell(pages, i, 0, text(static_cast<UINT>(IDS_CONFIG_PAGE_FIRST + i)));
    // Shared with the list by its style; this page destroys it.
    SetWindowLongPtrW(pages, GWL_STYLE, GetWindowLongPtrW(pages, GWL_STYLE) | LVS_SHAREIMAGELISTS);

    HWND after = pages;
    for (int i = 0; i < FormCount; ++i) {
        forms_[static_cast<std::size_t>(i)] = createForm(static_cast<FormIndex>(i));
        HWND form = forms_[static_cast<std::size_t>(i)]->window();
        RECT at{104, 6, 0, 0};
        MapDialogRect(frame_, &at);
        SetWindowPos(form, after, at.left, at.top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        after = form;
    }

    HWND stations = forms_[Stations]->control(IDC_CFG_STATIONS);
    ListView_SetExtendedListViewStyle(stations, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetImageList(stations, images_, LVSIL_SMALL);
    GetClientRect(stations, &r);
    const int width = r.right - GetSystemMetrics(SM_CXVSCROLL);
    const int shares[] = {20, 20, 34, 26};
    for (int i = 0; i < 4; ++i)
        addColumn(stations, i, text(static_cast<UINT>(IDS_CONFIG_COLUMN_STATION + i)), width * shares[i] / 100);
    HWND lines = forms_[Lines]->control(IDC_CFG_LINES);
    ListView_SetExtendedListViewStyle(lines, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    GetClientRect(lines, &r);
    addColumn(lines, 0, {}, r.right * 35 / 100);
    addColumn(lines, 1, {}, r.right - r.right * 35 / 100);
    setRows(lines, kLines);

    const std::wstring endpoint = text(IDS_ENDPOINT_CUE);
    Edit_SetCueBannerText(forms_[Stations]->control(IDC_CFG_STATION_LISTEN), endpoint.c_str());
    Edit_SetCueBannerText(forms_[Stations]->control(IDC_CFG_MULTIPLEX_LISTEN), endpoint.c_str());
    SetWindowTextW(forms_[Lines]->control(IDC_CFG_LINE_JOIN), text(IDS_SNUSNU_JOIN).c_str());
    tokenCue_.clear();

    showing_ = false;
    selectForm(form_);
    show(true);
    ShowWindow(frame_, SW_SHOW);
    layout();
}

std::unique_ptr<ConfigForm> ConfigPage::createForm(FormIndex index)
{
    ConfigForm::Events events;
    events.changed = [this] { show(false); };
    events.command = [this](int id, int notification) { clicked(id, notification); };
    events.notify = [this](const NMHDR& n) { listChanged(n); };
    return std::make_unique<ConfigForm>(frame_, kForms[index].dialog, kForms[index].page, bindings(index), draft_,
                                        std::move(events));
}

void ConfigPage::dpiChanged(int /*dpi*/) { create(); }

bool ConfigPage::translate(MSG& message)
{
    if (message.message == WM_CHAR && IsChild(frame_, message.hwnd)) {
        // Only Alt and a letter is an access key, not a letter typed beside a field.
        DispatchMessageW(&message);
        return true;
    }
    const bool key = message.message == WM_KEYDOWN || message.message == WM_SYSCHAR;
    const bool used = IsDialogMessageW(frame_, &message) != FALSE;
    // The key can have moved to a control that is out of sight.
    if (used && key && forms_[static_cast<std::size_t>(form_)]) forms_[static_cast<std::size_t>(form_)]->reveal(GetFocus());
    return used;
}

void ConfigPage::focus()
{
    const bool there = last_ != nullptr && IsChild(frame_, last_) && IsWindowVisible(last_) && IsWindowEnabled(last_);
    SetFocus(there ? last_ : GetDlgItem(frame_, IDC_CONFIG_PAGES));
}

LRESULT CALLBACK ConfigPage::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    auto* self = reinterpret_cast<ConfigPage*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_SIZE && self != nullptr) self->layout();
    return DefWindowProcW(window, message, wp, lp);
}

INT_PTR CALLBACK ConfigPage::frameProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, GWLP_USERDATA, lp);
        return FALSE;
    }
    auto* self = reinterpret_cast<ConfigPage*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
    if (self == nullptr) return FALSE;
    if (message == WM_COMMAND) {
        self->clicked(LOWORD(wp), HIWORD(wp));
        return TRUE;
    }
    if (message == WM_CTLCOLORSTATIC) {
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
        if (id != IDC_CONFIG_NOTE && id != IDC_CONFIG_STRIP) return FALSE;
        const auto dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, GetSysColor(COLOR_INFOTEXT));
        SetBkColor(dc, GetSysColor(COLOR_INFOBK));
        return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_INFOBK));
    }
    if (message == WM_NOTIFY) self->listChanged(*reinterpret_cast<const NMHDR*>(lp));
    return FALSE;
}

// The list reaches down to the buttons, which stay at the bottom.
void ConfigPage::layout()
{
    if (frame_ == nullptr) return;
    RECT r{};
    GetClientRect(window_, &r);
    MoveWindow(frame_, 0, 0, r.right, r.bottom, TRUE);
    RECT unit{6, 6, 92, 14};
    MapDialogRect(frame_, &unit);
    const int margin = unit.left, row = unit.bottom;
    const int bottom = std::max(static_cast<int>(r.bottom) - margin - row, 0);
    const auto move = [](HWND w, int x, int y, int width, int height) {
        SetWindowPos(w, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    };
    int top = unit.top;
    RECT strip{104, 20, 76, 3};   // where the pages start, the strip's height, its button's width, the space around that
    MapDialogRect(frame_, &strip);
    const bool shown = stripShown();
    if (shown) {
        const int width = std::max(static_cast<int>(r.right) - 2 * margin, 0);
        const int button = r.right - margin - static_cast<int>(strip.bottom + strip.right);
        move(GetDlgItem(frame_, IDC_CONFIG_STRIP), margin, top, width, strip.top);
        move(GetDlgItem(frame_, IDC_CONFIG_RESET), button, top + strip.bottom, strip.right, row);
        const int note = 2 * margin;
        move(GetDlgItem(frame_, IDC_CONFIG_NOTE), note, top + 2 * strip.bottom, std::max(button - margin - note, 0), row - strip.bottom);
        top += strip.top + margin;
    }
    for (int id : {IDC_CONFIG_STRIP, IDC_CONFIG_RESET, IDC_CONFIG_NOTE})
        ShowWindow(GetDlgItem(frame_, id), shown ? SW_SHOWNA : SW_HIDE);
    for (const auto& form : forms_)
        if (form)
            form->place(strip.left, top, r.right - margin - strip.left, bottom - margin - top);
    move(GetDlgItem(frame_, IDC_CONFIG_PAGES), margin, top, unit.right, std::max(bottom - margin - top, 0));
    int x = r.right - margin;
    for (int id : {IDC_CONFIG_REVERT, IDC_CONFIG_APPLY, IDC_CONFIG_COMMANDS}) {
        HWND button = GetDlgItem(frame_, id);
        RECT b{};
        GetClientRect(button, &b);
        x -= b.right;
        move(button, x, bottom, b.right, row);
        x -= margin;
    }
}

// ---- showing the draft ---------------------------------------------------------

void ConfigPage::selectForm(int index)
{
    form_ = index;
    selectRow(GetDlgItem(frame_, IDC_CONFIG_PAGES), index);
    for (int i = 0; i < FormCount; ++i) {
        const auto& form = forms_[static_cast<std::size_t>(i)];
        if (form) ShowWindow(form->window(), i == index ? SW_SHOW : SW_HIDE);
    }
}

void ConfigPage::show(bool all)
{
    const std::vector<ConfigDraft::StationRow> stations = draft_.stations();
    const auto there = [&stations](const std::string& id) {
        return std::any_of(stations.begin(), stations.end(), [&id](const auto& s) { return s.id == id; });
    };
    // The station got another address here.
    if (!there(station_)) station_ = narrow(windowText(forms_[Stations]->control(IDC_CFG_STATION_ID)));
    if (!there(station_)) station_ = stations.empty() ? std::string() : stations.front().id;
    forms_[Stations]->select(station_);
    forms_[Lines]->select(line_);
    const std::vector<std::string> firmware = draft_.firmwareItems();
    for (int i = 0; i < kFirmwareRows; ++i)
        if (i < static_cast<int>(firmware.size()))
            forms_[Machine]->bind(IDC_CFG_ROS_PATH + i * kRowStep, firmware[static_cast<std::size_t>(i)]);
    for (auto& form : forms_) form->show(all, readOnly());
    showing_ = true;
    showFirmware();
    showStations();
    showLines();
    showDrives();
    showPages();
    showing_ = false;
}

void ConfigPage::showPages()
{
    std::vector<ConfigDraft::Problem> problems;
    if (loaded_) problems = draft_.problems();
    HWND pages = GetDlgItem(frame_, IDC_CONFIG_PAGES);
    for (int i = 0; i < FormCount; ++i) {
        const bool bad = std::any_of(problems.begin(), problems.end(), [i](const ConfigDraft::Problem& p) {
            return !p.onlyStopsIpl && formOf(p.field) == i;
        });
        markRow(pages, i, bad);
    }
    // A listener that did not open is marked, but refuses nothing.
    const std::vector<ConfigDraft::Problem> refusals = draft_.refusals();
    const bool blocked = std::any_of(refusals.begin(), refusals.end(), [](const auto& p) { return !p.onlyStopsIpl; });
    const bool edited = !readOnly() && draft_.edited();
    EnableWindow(GetDlgItem(frame_, IDC_CONFIG_APPLY), edited && !blocked);
    EnableWindow(GetDlgItem(frame_, IDC_CONFIG_REVERT), edited);
    EnableWindow(GetDlgItem(frame_, IDC_CONFIG_COMMANDS), loaded_ && !draft_.hasUnreadableText());
    const bool strip = (GetWindowLongPtrW(GetDlgItem(frame_, IDC_CONFIG_RESET), GWL_STYLE) & WS_VISIBLE) != 0;
    if (strip != stripShown()) layout();
    EnableWindow(GetDlgItem(frame_, IDC_CONFIG_RESET), !applying_);
}

void ConfigPage::showFirmware()
{
    ConfigForm& form = *forms_[Machine];
    const std::vector<std::string> items = draft_.firmwareItems();
    const int shown = items.empty() ? SW_HIDE : SW_SHOWNA;
    ShowWindow(form.control(IDC_CFG_ROS_GROUP), shown);
    bool optional = false;
    for (int i = 0; i < kFirmwareRows; ++i) {
        const int step = i * kRowStep;
        const bool used = i < static_cast<int>(items.size());
        for (int id = IDC_CFG_ROS_LABEL; id <= IDC_CFG_ROS_DOWNLOAD; ++id)
            ShowWindow(form.control(id + step), used ? SW_SHOWNA : SW_HIDE);
        if (!used) continue;
        const firmware::RosImage* image = firmware::findFirmwareItem(items[static_cast<std::size_t>(i)]);
        const std::string path = draft_.value(form.field(IDC_CFG_ROS_PATH + step));
        const firmware::FirmwareStatus s = firmware::firmwareStatus(*image, path, currentFolder());
        const UINT state = s.state == firmware::FirmwareState::Found     ? IDS_FIRMWARE_FOUND
                           : s.state == firmware::FirmwareState::Invalid ? IDS_FIRMWARE_INVALID
                           : s.state == firmware::FirmwareState::NotUsed ? IDS_FIRMWARE_NOT_USED
                                                                         : IDS_FIRMWARE_MISSING;
        SetWindowTextW(form.control(IDC_CFG_ROS_LABEL + step), widen(firmware::firmwareLabel(*image)).c_str());
        SetWindowTextW(form.control(IDC_CFG_ROS_STATE + step), text(state).c_str());
        const bool on = s.state != firmware::FirmwareState::NotUsed;
        if (on) Edit_SetCueBannerText(form.control(IDC_CFG_ROS_PATH + step), widen(image->fileName).c_str());
        form.enable(IDC_CFG_ROS_PATH + step, on);
        form.enable(IDC_CFG_ROS_BROWSE + step, on && !readOnly());
        form.enable(IDC_CFG_ROS_DOWNLOAD + step, on && s.downloadable && !readOnly());
        if (s.optional) {
            optional = true;
            CheckDlgButton(form.window(), IDC_CFG_ROS_NONE, on ? BST_UNCHECKED : BST_CHECKED);
        }
    }
    ShowWindow(form.control(IDC_CFG_ROS_NONE), optional ? SW_SHOWNA : SW_HIDE);
    form.enable(IDC_CFG_ROS_NONE, !readOnly());
}

std::optional<ConfigDraft::Problem> ConfigPage::problemIn(const std::vector<ConfigDraft::Field>& fields) const
{
    for (const ConfigDraft::Problem& p : draft_.problems())
        if (std::find(fields.begin(), fields.end(), p.field) != fields.end()) return p;
    return std::nullopt;
}

void ConfigPage::showStations()
{
    ConfigForm& form = *forms_[Stations];
    HWND list = form.control(IDC_CFG_STATIONS);
    const std::vector<ConfigDraft::StationRow> rows = draft_.stations();
    const std::vector<ConfigDraft::Problem> problems = draft_.problems();
    setRows(list, static_cast<int>(rows.size()));
    int selected = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        const ConfigDraft::StationRow& s = rows[static_cast<std::size_t>(i)];
        setCell(list, i, 0, widen(s.id));
        setCell(list, i, 1, labelText("role", s.role));
        setCell(list, i, 2, labelText("device-code", s.device));
        setCell(list, i, 3, labelText(s.role == "printer" ? "output" : "access", s.reach));
        markRow(list, i, std::any_of(problems.begin(), problems.end(), [&s](const ConfigDraft::Problem& p) {
            return !p.onlyStopsIpl && p.field.page == "stations" && p.field.object == s.id;
        }));
        if (s.id == station_) selected = i;
    }
    selectRow(list, selected);
    const bool change = !readOnly();
    form.enable(IDC_CFG_STATION_ADD, change);
    form.enable(IDC_CFG_STATION_REMOVE, change && !station_.empty() && station_ != "0.0");
    form.enable(IDC_CFG_STATION_BROWSE, change);
    form.stack(kStationRows);
    std::wstring problem;
    if (const auto p = problemIn(advancedStationSettings())) {
        problem = widen(ConfigDraft::shortMessage(*p));
        // One that does not name its bus gets the name.
        if (problem.rfind(L"twx1 ", 0) != 0) problem = text(IDS_TWX1_BUS, widen(p->field.object.substr(5))) + L": " + problem;
    }
    form.showProblem(IDC_CFG_STATION_PROBLEM, problem);
}

void ConfigPage::showLines()
{
    ConfigForm& form = *forms_[Lines];
    HWND list = form.control(IDC_CFG_LINES);
    for (int i = 0; i < kLines; ++i) {
        const std::string object = "line" + std::to_string(i + 1);
        const bool installed = draft_.value({"communications", object, "installed"}) == "on";
        const bool linked = draft_.value({"communications", object, "snusnu-link"}) == "on";
        setCell(list, i, 0, text(IDS_LINE, std::to_wstring(i + 1)));
        setCell(list, i, 1, text(!installed ? IDS_LINE_NOT_INSTALLED : linked ? IDS_LINE_SNUSNU : IDS_LINE_NOT_CONNECTED));
        if (object == line_) selectRow(list, i);
    }
    // Where the token comes from until one is typed.
    const std::string source = draft_.value({"communications", line_, "token-source"});
    const std::size_t colon = source.find(':');
    const std::wstring cue = source.empty() ? std::wstring()
                                            : text(source.rfind("env:", 0) == 0 ? IDS_TOKEN_VARIABLE : IDS_TOKEN_FILE,
                                                   widen(source.substr(colon + 1)));
    if (cue != tokenCue_) {
        Edit_SetCueBannerText(form.control(IDC_CFG_LINE_TOKEN), cue.c_str());
        InvalidateRect(form.control(IDC_CFG_LINE_TOKEN), nullptr, TRUE);
        tokenCue_ = cue;
    }
    const bool typed = !draft_.value({"communications", line_, "snusnu-token"}).empty();
    ShowWindow(form.control(IDC_CFG_LINE_TOKEN_NOTE), typed ? SW_SHOWNA : SW_HIDE);
    const std::vector<ConfigDraft::Field> advanced = advancedLineSettings(line_);
    const auto problem = problemIn(advanced);
    form.showProblem(IDC_CFG_LINE_PROBLEM, problem ? widen(ConfigDraft::shortMessage(*problem)) : std::wstring());
    form.enable(IDC_CFG_LINE_ADVANCED, draft_.applies(advanced.front()) || problem);
    const bool here = draft_.value({"communications", line_, "installed"}) == "on";
    bool room = false;
    for (int i = 1; i <= kLines; ++i)
        room = room || draft_.value({"communications", "line" + std::to_string(i), "installed"}) != "on";
    form.enable(IDC_CFG_LINE_ADD, !readOnly() && room);
    form.enable(IDC_CFG_LINE_REMOVE, !readOnly() && here);
}

void ConfigPage::showDrives()
{
    ConfigForm& form = *forms_[Storage];
    const bool change = !readOnly();
    for (int id : {IDC_CFG_DISK_BROWSE, IDC_CFG_DISK_CREATE, IDC_CFG_CACHE_BROWSE}) form.enable(id, change);
    form.enable(IDC_CFG_DISK_REMOVE, change && !draft_.value(form.field(IDC_CFG_DISK)).empty());
    // The drives are no part of the draft: their buttons work at once.
    const bool drives = loaded_ && !locked_;
    const auto drive = [&](int name, int insert, int eject, const std::string& holds) {
        const std::wstring shown = holds.empty() ? text(IDS_DRIVE_EMPTY) : widen(holds);
        if (windowText(form.control(name)) != shown) SetWindowTextW(form.control(name), shown.c_str());
        form.enable(insert, drives);
        form.enable(eject, drives && !holds.empty());
    };
    drive(IDC_CFG_DISKETTE, IDC_CFG_DISKETTE_INSERT, IDC_CFG_DISKETTE_EJECT, diskette_);
    drive(IDC_CFG_TAPE, IDC_CFG_TAPE_MOUNT, IDC_CFG_TAPE_UNLOAD, tape_);
}

void ConfigPage::listChanged(const NMHDR& n)
{
    if (n.idFrom == IDC_CFG_LINE_JOIN && (n.code == NM_CLICK || n.code == NM_RETURN)) {
        ShellExecuteW(shell_.window(), L"open", reinterpret_cast<const NMLINK&>(n).item.szUrl, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (showing_ || n.code != LVN_ITEMCHANGED) return;
    const auto& change = reinterpret_cast<const NMLISTVIEW&>(n);
    if ((change.uNewState & LVIS_SELECTED) == 0 || (change.uOldState & LVIS_SELECTED) != 0) return;
    if (n.idFrom == IDC_CONFIG_PAGES) {
        selectForm(change.iItem);
        return;
    }
    if (n.idFrom == IDC_CFG_STATIONS) {
        const std::vector<ConfigDraft::StationRow> rows = draft_.stations();
        if (change.iItem < static_cast<int>(rows.size())) station_ = rows[static_cast<std::size_t>(change.iItem)].id;
    } else if (n.idFrom == IDC_CFG_LINES) {
        line_ = "line" + std::to_string(change.iItem + 1);
    }
    show(true);
}

// ---- the session ---------------------------------------------------------------

void ConfigPage::sessionStarted()
{
    ++session_;
    loaded_ = applying_ = polling_ = false;
    polled_ = 0;
    draft_.reset({});
    show(true);
}

void ConfigPage::sessionEnded()
{
    ++session_;
    loaded_ = applying_ = polling_ = false;
    show(true);
}

void ConfigPage::setLocked(bool locked)
{
    if (locked_ == locked) return;
    locked_ = locked;
    show(false);
}

void ConfigPage::take(const ConfigDraft::Config& definition)
{
    const bool first = !loaded_;
    loaded_ = true;
    if (first) draft_.reset(definition);
    if (draft_.follow(definition) || first) show(!draft_.edited());
}

void ConfigPage::refresh(const monitor::SessionStatus& status)
{
    if (constructed_ != status.constructed || diskette_ != status.diskette || tape_ != status.tape) {
        constructed_ = status.constructed;
        diskette_ = status.diskette;
        tape_ = status.tape;
        show(false);
    }
    // Every finished poll refreshes the page again, so the clock decides.
    const ULONGLONG now = GetTickCount64();
    if (polling_ || applying_ || now - polled_ < kPollMilliseconds) return;
    polling_ = true;
    polled_ = now;
    auto definition = std::make_shared<std::optional<ConfigDraft::Config>>();
    shell_.poll([definition](monitor::SimulatorSession& session) { *definition = session.definition(); },
                [this, definition, session = session_](const Shell::Result&) {
                    if (session != session_) return;
                    polling_ = false;
                    if (*definition && !applying_) take(**definition);
                });
}

bool ConfigPage::mayClose()
{
    return !loaded_ || !draft_.edited() || askYesNo(shell_.window(), text(IDS_CONFIG_DISCARD));
}

bool ConfigPage::mayGoWithout(UINT question)
{
    return !loaded_ || !draft_.edited() || askYesNo(shell_.window(), text(question));
}

void ConfigPage::apply()
{
    struct Answer {
        std::vector<ConfigDraft::Problem> problems;
        std::optional<ConfigDraft::Config> applied;
    };
    auto answer = std::make_shared<Answer>();
    applying_ = true;
    show(false);
    shell_.run(
        [answer, draft = draft_.config()](monitor::SimulatorSession& session) {
            try {
                answer->problems = session.applyConfiguration(draft);
            } catch (const monitor::ConfigurationError& e) {
                answer->problems = e.problems();
                return;
            }
            answer->applied = session.definition();
        },
        [this, answer, session = session_](const Shell::Result& result) {
            if (session != session_) return;
            applying_ = false;
            if (answer->applied) {
                draft_.reset(*answer->applied);
                shell_.definitionChanged();
            }
            draft_.report(answer->problems);
            show(true);
            for (const ConfigDraft::Problem& p : answer->problems) {
                if (p.onlyStopsIpl) continue;
                goTo(p.field);
                break;
            }
            if (!result.ok() && !result.cancelled) showError(shell_.window(), failureText(result));
        });
}

void ConfigPage::goTo(const ConfigDraft::Field& field)
{
    const int index = formOf(field);
    if (index == FormCount) return;
    if (field.page == "stations") station_ = field.object;
    if (field.page == "communications") line_ = field.object;
    selectForm(index);
    show(true);
    ConfigForm& form = *forms_[static_cast<std::size_t>(index)];
    int id = form.controlOf(field);
    if (id == 0) id = index == Stations ? IDC_CFG_STATION_ADVANCED : IDC_CFG_LINE_ADVANCED;
    HWND control = form.control(id);
    if (!IsWindowVisible(control) || !IsWindowEnabled(control)) return;
    last_ = control;
    SetFocus(control);
    form.reveal(control);
}

void ConfigPage::editAdvanced(const std::vector<ConfigDraft::Field>& fields, const std::function<bool(ConfigDraft&)>& edit)
{
    const int session = session_;
    ConfigDraft draft = draft_;
    last_ = GetFocus();
    if (!edit(draft) || session != session_ || readOnly()) return;
    for (const ConfigDraft::Field& f : fields)
        if (draft_.value(f) != draft.value(f)) draft_.set(f, draft.value(f));
    show(true);
}

// ---- buttons -------------------------------------------------------------------

void ConfigPage::clicked(int id, int notification)
{
    if (notification != BN_CLICKED || showing_) return;
    switch (id) {
    case IDC_CONFIG_APPLY: apply(); break;
    case IDC_CONFIG_REVERT:
        draft_.revert();
        show(true);
        break;
    case IDC_CONFIG_COMMANDS: showCommands(); break;
    case IDC_CONFIG_RESET: shell_.command("reset"); break;   // it asks
    // As in the Media menu.
    case IDC_CFG_DISKETTE_INSERT: SendMessageW(shell_.window(), WM_COMMAND, IDM_DISKETTE_INSERT, 0); break;
    case IDC_CFG_DISKETTE_EJECT: SendMessageW(shell_.window(), WM_COMMAND, IDM_DISKETTE_EJECT, 0); break;
    case IDC_CFG_TAPE_MOUNT: SendMessageW(shell_.window(), WM_COMMAND, IDM_TAPE_MOUNT, 0); break;
    case IDC_CFG_TAPE_UNLOAD: SendMessageW(shell_.window(), WM_COMMAND, IDM_TAPE_UNLOAD, 0); break;
    case IDC_CFG_ROS_BROWSE:
    case IDC_CFG_ROS2_BROWSE: browse(id - IDC_CFG_ROS_BROWSE + IDC_CFG_ROS_PATH, IDS_FILTER_FIRMWARE); break;
    case IDC_CFG_ROS_DOWNLOAD:
    case IDC_CFG_ROS2_DOWNLOAD: download(id - IDC_CFG_ROS_DOWNLOAD + IDC_CFG_ROS_PATH); break;
    case IDC_CFG_ROS_NONE: {
        const std::vector<std::string> items = draft_.firmwareItems();
        const bool none = IsDlgButtonChecked(forms_[Machine]->window(), IDC_CFG_ROS_NONE) == BST_CHECKED;
        for (const std::string& item : items)
            if (firmware::findFirmwareItem(item)->role == firmware::FirmwareRole::PanelProgram)
                draft_.set(configuration::ConfigField::firmware(item), none ? "none" : "");
        show(true);
        break;
    }
    case IDC_CFG_DISK_BROWSE: browse(IDC_CFG_DISK, IDS_FILTER_DISK); break;
    case IDC_CFG_DISK_CREATE: createDisk(); break;
    case IDC_CFG_DISK_REMOVE: put(IDC_CFG_DISK, {}); break;
    case IDC_CFG_LINE_REMOVE: setLine(line_, false); break;
    case IDC_CFG_LINE_ADD: {
        // The selected line, or else the first there is room for.
        std::string line = line_;
        for (int i = 1; i <= kLines && draft_.value({"communications", line, "installed"}) == "on"; ++i)
            line = "line" + std::to_string(i);
        setLine(line, true);
        break;
    }
    case IDC_CFG_CACHE_BROWSE: browseFolder(IDC_CFG_CACHE); break;
    case IDC_CFG_STATION_BROWSE: {
        const std::string output = draft_.value(forms_[Stations]->field(IDC_CFG_STATION_OUTPUT));
        if (output == "file") {
            const std::wstring path = chooseFile(shell_.window(), true, IDS_FILTER_ANY);
            if (!path.empty()) put(IDC_CFG_STATION_PATH, path);
        } else {
            browseFolder(IDC_CFG_STATION_PATH);
        }
        break;
    }
    case IDC_CFG_LINE_ADVANCED:
        editAdvanced(advancedLineSettings(line_), [this, line = line_](ConfigDraft& draft) {
            return editLineSettings(shell_.window(), draft, line, readOnly());
        });
        break;
    case IDC_CFG_STATION_ADVANCED:
        editAdvanced(advancedStationSettings(),
                     [this](ConfigDraft& draft) { return editStationSettings(shell_.window(), draft, readOnly()); });
        break;
    case IDC_CFG_STATION_ADD: {
        const std::string added = draft_.addStation();
        if (!added.empty()) station_ = added;
        show(true);
        break;
    }
    case IDC_CFG_STATION_REMOVE:
        draft_.removeStation(station_);
        show(true);
        SetFocus(forms_[Stations]->control(IDC_CFG_STATIONS));
        break;
    default: break;
    }
}

void ConfigPage::setLine(const std::string& line, bool installed)
{
    draft_.set({"communications", line, "installed"}, installed ? "on" : "off");
    line_ = line;
    show(true);
    SetFocus(forms_[Lines]->control(IDC_CFG_LINES));
}

// The button opens a menu of sizes.  The new image goes into the draft.
void ConfigPage::createDisk()
{
    const std::vector<ConfigDraft::Choice> sizes = configuration::choices::blankDisks();
    HMENU menu = CreatePopupMenu();
    for (std::size_t i = 0; i < sizes.size(); ++i)
        AppendMenuW(menu, MF_STRING, IDM_CFG_DISK_SIZE_FIRST + i, widen(sizes[i].value).c_str());
    RECT at{};
    GetWindowRect(forms_[Storage]->control(IDC_CFG_DISK_CREATE), &at);
    const int picked = TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY, at.left, at.bottom, 0,
                                      shell_.window(), nullptr);
    DestroyMenu(menu);
    if (picked == 0) return;
    const std::string size = sizes[static_cast<std::size_t>(picked - IDM_CFG_DISK_SIZE_FIRST)].value;
    // It asks before an old file is replaced.
    const std::wstring path = chooseFile(shell_.window(), true, IDS_FILTER_DISK, {}, L"img");
    if (path.empty()) return;
    auto used = std::make_shared<bool>(false);
    shell_.run(
        [used, size, file = narrow(path)](monitor::SimulatorSession& session) {
            std::string why;
            std::error_code ec;
            const std::filesystem::path image = std::filesystem::u8path(file);
            *used = std::filesystem::exists(image, ec) &&
                    (std::filesystem::equivalent(image, std::filesystem::u8path(session.definition().volumePath), ec) ||
                     storage::BlankMedia::inUse(file, why));
            if (!*used) storage::BlankMedia::writeDisk(file, storage::BlankMedia::parseDiskBytes(size), true);
        },
        [this, used, path, session = session_](const Shell::Result& result) {
            if (session != session_ || result.cancelled) return;
            if (!result.ok() || *used) {
                showError(shell_.window(), *used ? text(IDS_DISK_IN_USE, path) : failureText(result));
                return;
            }
            draft_.set(forms_[Storage]->field(IDC_CFG_DISK), narrow(path));
            show(true);
        });
}

// The path goes in through the draft: a read-only control still shows it.
void ConfigPage::put(int edit, const std::wstring& path)
{
    draft_.set(forms_[static_cast<std::size_t>(form_)]->field(edit), narrow(path));
    show(true);
}

void ConfigPage::browse(int edit, UINT filter)
{
    const std::wstring path = chooseFile(shell_.window(), false, filter);
    if (!path.empty()) put(edit, path);
}

void ConfigPage::browseFolder(int edit)
{
    const std::wstring now = widen(draft_.value(forms_[static_cast<std::size_t>(form_)]->field(edit)));
    const std::wstring path = chooseFolder(shell_.window(), now);
    if (!path.empty()) put(edit, path);
}

void ConfigPage::download(int edit)
{
    const configuration::ConfigField field = forms_[Machine]->field(edit);
    const firmware::RosImage* image = firmware::findFirmwareItem(field.field);
    if (!askYesNo(shell_.window(), text(IDS_FIRMWARE_DOWNLOAD, widen(firmware::firmwareLabel(*image))), true)) return;
    auto path = std::make_shared<std::string>();
    shell_.run(
        [path, item = field.field](monitor::SimulatorSession& session) {
            *path = session.downloadFirmware(item, firmware::userFirmwareFolder());
        },
        [this, path, field, session = session_](const Shell::Result& result) {
            if (session != session_ || result.cancelled) return;
            if (!result.ok()) {
                showError(shell_.window(), failureText(result));
                return;
            }
            draft_.set(field, *path);
            show(true);
        });
}

void ConfigPage::showCommands()
{
    CommandsView view;
    for (const std::string& line : monitor::ConfigurationRenderer::renderCommands(draft_.config()))
        view.text += widen(line) + L"\r\n";
    DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_COMMANDS), shell_.window(), commandsProc,
                    reinterpret_cast<LPARAM>(&view));
}

}  // namespace sim36::gui
