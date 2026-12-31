#include "Gui/ConfigForm.h"

#include <algorithm>

namespace sim36::gui {

namespace {

constexpr COLORREF kProblem = RGB(196, 43, 28);

bool sameChoices(const std::vector<ConfigDraft::Choice>& a, const std::vector<ConfigDraft::Choice>& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
        return x.value == y.value;
    });
}

// The list opens as wide as its longest line.
void widenList(HWND list, int least)
{
    HDC dc = GetDC(list);
    HGDIOBJ before = SelectObject(dc, GetWindowFont(list));
    int width = least;
    for (int i = 0; i < ComboBox_GetCount(list); ++i) {
        std::wstring item(static_cast<std::size_t>(std::max(0, ComboBox_GetLBTextLen(list, i))) + 1, L'\0');
        ComboBox_GetLBText(list, i, item.data());
        SIZE size{};
        GetTextExtentPoint32W(dc, item.c_str(), static_cast<int>(item.size()) - 1, &size);
        width = std::max(width, static_cast<int>(size.cx) + scaled(list, 28));
    }
    SelectObject(dc, before);
    ReleaseDC(list, dc);
    SendMessageW(list, CB_SETDROPPEDWIDTH, static_cast<WPARAM>(width), 0);
}

}  // namespace

std::wstring labelText(const std::string& field, const std::string& value)
{
    const ChoiceLabel l = choiceLabel(field, value);
    return l.id != 0 ? text(l.id) : widen(l.text);
}

ConfigForm::ConfigForm(HWND parent, UINT dialog, const char* page, std::vector<FieldBinding> bindings, ConfigDraft& draft,
                       Events events)
    : page_(page), bindings_(std::move(bindings)), draft_(draft), events_(std::move(events))
{
    CreateDialogParamW(instance(), MAKEINTRESOURCEW(dialog), parent, proc, reinterpret_cast<LPARAM>(this));
    RECT whole{};
    GetClientRect(window_, &whole);
    natural_ = {whole.right, whole.bottom};
    createMessages();
}

ConfigForm::~ConfigForm()
{
    SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
    DestroyWindow(window_);
}

void ConfigForm::createMessages()
{
    RECT page{};
    GetClientRect(window_, &page);
    // Clear of the border of a group box, which ends 7 units from the edge.
    RECT line{0, 0, 10, 8};
    MapDialogRect(window_, &line);
    page.right -= line.right;
    const auto place = [this](int id) {
        RECT r{};
        GetWindowRect(control(id), &r);
        MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&r), 2);
        return r;
    };
    for (const FieldBinding& b : bindings_) {
        if (b.kind == FieldKind::Switch || b.kind == FieldKind::Option) continue;
        const RECT at = place(b.control);
        LONG right = page.right;
        for (const FieldBinding& other : bindings_) {
            const RECT r = place(other.control);
            if (r.top == at.top && r.left > at.left) right = std::min(right, r.left - scaled(window_, 8));
        }
        HWND message = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, at.left,
                                       at.bottom, right - at.left, line.bottom, window_, nullptr, instance(), nullptr);
        SendMessageW(message, WM_SETFONT, reinterpret_cast<WPARAM>(GetWindowFont(window_)), FALSE);
        messages_[b.control] = message;
    }
    for (HWND c = GetWindow(window_, GW_CHILD); c != nullptr; c = GetWindow(c, GW_HWNDNEXT)) {
        RECT r{};
        GetWindowRect(c, &r);
        MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&r), 2);
        tops_[c] = static_cast<int>(r.top);
    }
}

bool ConfigForm::used(int id) const
{
    const auto at = used_.find(id);
    return at != used_.end() && at->second;
}

void ConfigForm::showProblem(int id, const std::wstring& problem)
{
    messages_[id] = control(id);   // for its colour
    if (windowText(control(id)) != problem) SetWindowTextW(control(id), problem.c_str());
}

int ConfigForm::controlOf(const configuration::ConfigField& f) const
{
    for (const FieldBinding& b : bindings_)
        if (field(b) == f) return b.control;
    return 0;
}

void ConfigForm::stack(const std::vector<std::vector<int>>& rows)
{
    std::size_t next = 0;
    bool moved = false;
    for (const std::vector<int>& row : rows) {
        const int first = row.front();
        const bool shown = used(first);
        const int up = tops_[control(first)] - tops_[control(rows[next].front())];
        std::vector<HWND> all;
        for (int id : row) all.push_back(control(id));
        const auto message = messages_.find(first);
        if (message != messages_.end()) all.push_back(message->second);
        for (HWND c : all) {
            RECT r{};
            GetWindowRect(c, &r);
            MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&r), 2);
            const int top = tops_[c] - up - static_cast<int>(scrolled_.y);
            if (shown && r.top != top) {
                SetWindowPos(c, nullptr, r.left, top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
                moved = true;
            }
            const bool empty = message != messages_.end() && c == message->second && windowText(c).empty();
            ShowWindow(c, shown && !empty ? SW_SHOWNA : SW_HIDE);
        }
        if (shown) ++next;
    }
    if (moved) RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    HWND focus = GetFocus();
    if (focus != nullptr && IsChild(window_, focus) && !IsWindowVisible(focus) && IsWindowVisible(window_))
        SetFocus(GetNextDlgTabItem(window_, focus, TRUE));
}

void ConfigForm::place(int x, int y, int width, int height)
{
    ShowScrollBar(window_, SB_BOTH, FALSE);
    SetWindowPos(window_, nullptr, x, y, std::max(width, 0), std::max(height, 0), SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    // One bar takes room from the other.
    updateBars();
    updateBars();
    scrollTo(scrolled_.x, scrolled_.y);
}

void ConfigForm::updateBars()
{
    for (int bar : {SB_VERT, SB_HORZ}) {
        RECT view{};
        GetClientRect(window_, &view);
        const bool vertical = bar == SB_VERT;
        SCROLLINFO info{sizeof info, SIF_RANGE | SIF_PAGE | SIF_POS, 0, 0, 0, 0, 0};
        info.nMax = static_cast<int>(vertical ? natural_.cy : natural_.cx) - 1;
        info.nPage = static_cast<UINT>(vertical ? view.bottom : view.right);
        info.nPos = static_cast<int>(vertical ? scrolled_.y : scrolled_.x);
        SetScrollInfo(window_, bar, &info, TRUE);
    }
}

void ConfigForm::scrollTo(int x, int y)
{
    RECT view{};
    GetClientRect(window_, &view);
    const POINT to{std::clamp<LONG>(x, 0, std::max<LONG>(natural_.cx - view.right, 0)),
                   std::clamp<LONG>(y, 0, std::max<LONG>(natural_.cy - view.bottom, 0))};
    const int dx = static_cast<int>(scrolled_.x - to.x), dy = static_cast<int>(scrolled_.y - to.y);
    if (dx == 0 && dy == 0) return;
    scrolled_ = to;
    ScrollWindowEx(window_, dx, dy, nullptr, nullptr, nullptr, nullptr, SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    // Group boxes overlap what they hold: paint it all again.
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    updateBars();
}

void ConfigForm::scrollBar(int bar, int request)
{
    const bool vertical = bar == SB_VERT;
    SCROLLINFO info{sizeof info, SIF_ALL, 0, 0, 0, 0, 0};
    GetScrollInfo(window_, bar, &info);
    const int line = scaled(window_, 20), most = std::max(static_cast<int>(info.nPage) - line, line);
    int at = info.nPos;
    switch (request) {
    case SB_LINEUP: at -= line; break;
    case SB_LINEDOWN: at += line; break;
    case SB_PAGEUP: at -= most; break;
    case SB_PAGEDOWN: at += most; break;
    case SB_TOP: at = 0; break;
    case SB_BOTTOM: at = info.nMax; break;
    case SB_THUMBTRACK:
    case SB_THUMBPOSITION: at = info.nTrackPos; break;
    default: return;
    }
    if (vertical) scrollTo(scrolled_.x, at);
    else scrollTo(at, scrolled_.y);
}

void ConfigForm::reveal(HWND control)
{
    if (control == nullptr || !IsChild(window_, control)) return;
    while (GetParent(control) != window_) control = GetParent(control);   // the edit control of a list
    RECT at{}, view{};
    GetWindowRect(control, &at);
    MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&at), 2);
    GetClientRect(window_, &view);
    InflateRect(&at, 0, scaled(window_, 14));   // with the line for its problem
    LONG x = 0, y = 0;
    if (at.right > view.right) x = at.right - view.right;
    if (at.left < x) x = at.left;
    if (at.bottom > view.bottom) y = at.bottom - view.bottom;
    if (at.top < y) y = at.top;
    scrollTo(scrolled_.x + x, scrolled_.y + y);
}

INT_PTR CALLBACK ConfigForm::proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, GWLP_USERDATA, lp);
        reinterpret_cast<ConfigForm*>(lp)->window_ = dialog;
        return FALSE;
    }
    auto* self = reinterpret_cast<ConfigForm*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
    if (self == nullptr) return FALSE;
    switch (message) {
    case WM_COMMAND: return self->command(LOWORD(wp), HIWORD(wp)) ? TRUE : FALSE;
    case WM_NOTIFY:
        if (self->events_.notify) self->events_.notify(*reinterpret_cast<const NMHDR*>(lp));
        return FALSE;
    case WM_VSCROLL: self->scrollBar(SB_VERT, LOWORD(wp)); return TRUE;
    case WM_HSCROLL: self->scrollBar(SB_HORZ, LOWORD(wp)); return TRUE;
    case WM_MOUSEWHEEL: {
        self->wheel_ += GET_WHEEL_DELTA_WPARAM(wp);
        const int notches = self->wheel_ / WHEEL_DELTA;
        self->wheel_ -= notches * WHEEL_DELTA;
        self->scrollTo(self->scrolled_.x, self->scrolled_.y - notches * scaled(dialog, 60));
        return TRUE;
    }
    case WM_CTLCOLORSTATIC:
        for (const auto& [id, window] : self->messages_)
            if (window == reinterpret_cast<HWND>(lp)) {
                HDC dc = reinterpret_cast<HDC>(wp);
                SetTextColor(dc, kProblem);
                SetBkMode(dc, TRANSPARENT);
                return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_BTNFACE));
            }
        return FALSE;
    default: return FALSE;
    }
}

const FieldBinding* ConfigForm::binding(int id) const
{
    const auto at = std::find_if(bindings_.begin(), bindings_.end(), [id](const FieldBinding& b) { return b.control == id; });
    return at == bindings_.end() ? nullptr : &*at;
}

configuration::ConfigField ConfigForm::field(const FieldBinding& b) const
{
    const auto at = fields_.find(b.control);
    return {b.page != nullptr ? b.page : page_, b.object != nullptr ? b.object : object_, at != fields_.end() ? at->second : b.field};
}

configuration::ConfigField ConfigForm::field(int id) const { return field(*binding(id)); }

bool ConfigForm::command(int id, int notification)
{
    const FieldBinding* b = binding(id);
    if (b == nullptr) {
        if (!showing_ && events_.command) events_.command(id, notification);
        return true;
    }
    if (showing_) return true;
    HWND c = control(id);
    const configuration::ConfigField f = field(*b);
    std::optional<std::string> value;
    switch (b->kind) {
    case FieldKind::Edit:
        if (notification == EN_CHANGE) value = narrow(windowText(c));
        else if (notification == EN_KILLFOCUS) events_.changed();   // shown as it is stored
        break;
    case FieldKind::EditList:
        if (notification == CBN_EDITCHANGE) {
            const std::wstring typed = windowText(c);
            value = narrow(typed);
            for (const ConfigDraft::Choice& o : offered_[id])
                if (lstrcmpiW(labelText(b->field, o.value).c_str(), typed.c_str()) == 0) value = o.value;
        }
        else if (notification == CBN_KILLFOCUS) events_.changed();
        [[fallthrough]];
    case FieldKind::List:
        if (notification == CBN_SELCHANGE) {
            const auto& all = offered_[id];
            const int chosen = ComboBox_GetCurSel(c);
            if (chosen >= 0 && chosen < static_cast<int>(all.size())) value = all[static_cast<std::size_t>(chosen)].value;
        }
        break;
    case FieldKind::Switch:
        if (notification == BN_CLICKED) value = Button_GetCheck(c) == BST_CHECKED ? "on" : "off";
        break;
    case FieldKind::Option:
        // A radio button that only gets the focus reports a click too.
        if (notification == BN_CLICKED) value = b->value;
        break;
    }
    if (value && *value != draft_.value(f)) {
        draft_.set(f, *value);
        events_.changed();
    }
    return true;
}

void ConfigForm::showList(const FieldBinding& b, const std::string& value)
{
    HWND list = control(b.control);
    std::vector<ConfigDraft::Choice> choices = draft_.choices(field(b));
    auto& offered = offered_[b.control];
    if (!sameChoices(offered, choices)) {
        ComboBox_ResetContent(list);
        for (const ConfigDraft::Choice& c : choices) ComboBox_AddString(list, labelText(b.field, c.value).c_str());
        offered = std::move(choices);
        RECT r{};
        GetClientRect(list, &r);
        widenList(list, r.right);
    }
    const auto at = std::find_if(offered.begin(), offered.end(), [&](const auto& c) { return c.value == value; });
    const int index = at == offered.end() ? -1 : static_cast<int>(at - offered.begin());
    if (ComboBox_GetCurSel(list) != index) ComboBox_SetCurSel(list, index);
    const std::wstring label = labelText(b.field, value);
    if (b.kind == FieldKind::EditList && windowText(list) != label) SetWindowTextW(list, label.c_str());
}

void ConfigForm::show(bool all, bool readOnly)
{
    showing_ = true;
    const HWND focus = GetFocus();
    const std::vector<ConfigDraft::Problem> problems = draft_.problems();
    for (const FieldBinding& b : bindings_) {
        HWND c = control(b.control);
        const configuration::ConfigField f = field(b);
        const std::string value = draft_.value(f);
        const bool typing = !all && (focus == c || (b.kind == FieldKind::EditList && IsChild(c, focus)));
        const auto problem = std::find_if(problems.begin(), problems.end(), [&f](const auto& p) { return p.field == f; });
        switch (b.kind) {
        case FieldKind::Edit:
            if (!typing && windowText(c) != widen(value)) SetWindowTextW(c, widen(value).c_str());
            break;
        case FieldKind::EditList:
            if (!typing) showList(b, value);
            break;
        case FieldKind::List: showList(b, value); break;
        case FieldKind::Switch: Button_SetCheck(c, value == "on" ? BST_CHECKED : BST_UNCHECKED); break;
        case FieldKind::Option: Button_SetCheck(c, value == b.value ? BST_CHECKED : BST_UNCHECKED); break;
        }
        // A field with a problem can be put right wherever the problem came from.
        const bool on = draft_.applies(f) || problem != problems.end() || (typing && used(b.control));
        used_[b.control] = on;
        if (b.kind == FieldKind::Edit) {
            Edit_SetReadOnly(c, readOnly);
            EnableWindow(c, on);
        } else {
            EnableWindow(c, on && !readOnly);
        }
        const auto message = messages_.find(b.control);
        if (message == messages_.end()) continue;
        std::wstring text;
        if (problem != problems.end())
            text = problem->onlyStopsIpl ? gui::text(IDS_CONFIG_NO_DISK) : widen(ConfigDraft::shortMessage(*problem));
        if (windowText(message->second) != text) SetWindowTextW(message->second, text.c_str());
        ShowWindow(message->second, text.empty() ? SW_HIDE : SW_SHOWNA);
    }
    showing_ = false;
}

}  // namespace sim36::gui
