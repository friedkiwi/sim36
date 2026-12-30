#include "Gui/PanelPage.h"

#include <memory>

#include "Processors/Microcode/OperatorPanel.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36Panel";
constexpr int kFunctions = 0xE;
constexpr int kLights = IDC_PANEL_LIGHT_LAST - IDC_PANEL_LIGHT_FIRST + 1;
constexpr COLORREF kLit = RGB(255, 60, 40);
constexpr COLORREF kDark = RGB(90, 40, 36);

bool same(const std::optional<monitor::PanelState>& a, const std::optional<monitor::PanelState>& b)
{
    if (a.has_value() != b.has_value()) return false;
    return !a || (a->card == b->card && a->function == b->function && a->key == b->key && a->display == b->display &&
                  a->lights == b->lights);
}

}  // namespace

PanelPage::PanelPage(Shell& shell, HWND parent) : Page(shell)
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, nullptr,
                              instance(), this);
    dpiChanged(dpiOf(parent));
}

PanelPage::~PanelPage()
{
    DestroyWindow(window_);
    DeleteObject(digits_);
}

// A dialog takes its size from the DPI it is created at.
void PanelPage::createDialog()
{
    if (dialog_ != nullptr) DestroyWindow(dialog_);
    dialog_ = CreateDialogParamW(instance(), MAKEINTRESOURCEW(IDD_PANEL), window_, dialogProc,
                                 reinterpret_cast<LPARAM>(this));
    HWND functions = GetDlgItem(dialog_, IDC_PANEL_FUNCTION);
    for (int f = 1; f <= kFunctions; ++f) {
        const std::wstring name = widen(processors::microcode::OperatorPanel::functionName(static_cast<uint8_t>(f)));
        const std::wstring digit(1, L"0123456789ABCDEF"[f]);
        ComboBox_AddString(functions, (digit + L"  " + name).c_str());
    }
    SendDlgItemMessageW(dialog_, IDC_PANEL_DATA, EM_SETLIMITTEXT, 8, 0);
    const std::optional<monitor::PanelState> state = std::move(state_);
    state_ = monitor::PanelState();
    show(state);
    ShowWindow(dialog_, SW_SHOW);
}

void PanelPage::dpiChanged(int dpi)
{
    if (digits_ != nullptr) DeleteObject(digits_);
    digits_ = fixedFont(dpi, 24);
    createDialog();
}

void PanelPage::focus() { SetFocus(GetDlgItem(dialog_, IDC_PANEL_FUNCTION)); }

bool PanelPage::translate(MSG& message)
{
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN &&
        message.hwnd == GetDlgItem(dialog_, IDC_PANEL_DATA)) {
        clicked(IDC_PANEL_DATA_SET, BN_CLICKED);
        return true;
    }
    return IsDialogMessageW(dialog_, &message) != FALSE;
}

LRESULT CALLBACK PanelPage::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(window, message, wp, lp);
}

INT_PTR CALLBACK PanelPage::dialogProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, GWLP_USERDATA, lp);
        return FALSE;
    }
    auto* self = reinterpret_cast<PanelPage*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
    if (self == nullptr) return FALSE;
    if (message == WM_COMMAND) {
        self->clicked(LOWORD(wp), HIWORD(wp));
        return TRUE;
    }
    if (message == WM_DRAWITEM) {
        self->draw(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    }
    return FALSE;
}

void PanelPage::clicked(int id, int notification)
{
    if (id == IDC_PANEL_FUNCTION) {
        if (notification != CBN_SELENDOK) return;
        const int chosen = ComboBox_GetCurSel(GetDlgItem(dialog_, id)) + 1;
        if (chosen > 0) shell_.command(std::string("set panel function ") + "0123456789ABCDEF"[chosen]);
        return;
    }
    if (notification != BN_CLICKED) return;
    switch (id) {
    case IDC_PANEL_KEY_NORMAL: shell_.command("set panel key normal"); break;
    case IDC_PANEL_KEY_SERVICE: shell_.command("set panel key service"); break;
    case IDC_PANEL_KEY_MANUAL: shell_.command("set panel key manual"); break;
    case IDC_PANEL_DATA_SET: {
        const std::string data = narrow(windowText(GetDlgItem(dialog_, IDC_PANEL_DATA)));
        if (!data.empty()) shell_.command("set panel data " + data);
        break;
    }
    case IDC_PANEL_CLEAR:
        SetDlgItemTextW(dialog_, IDC_PANEL_DATA, L"");
        shell_.command("clear panel");
        break;
    case IDC_PANEL_LOAD: shell_.command("press panel load"); break;
    case IDC_PANEL_START: shell_.command("press panel start"); break;
    case IDC_PANEL_STOP: shell_.command("press panel stop"); break;
    case IDC_PANEL_ENTER: shell_.command("press panel enter"); break;
    case IDC_PANEL_FLIP: shell_.command("press panel display"); break;
    default: break;
    }
}

void PanelPage::draw(const DRAWITEMSTRUCT& item)
{
    HDC dc = item.hDC;
    RECT r = item.rcItem;
    if (item.CtlID == IDC_PANEL_DISPLAY) {
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        if (!state_) return;
        std::wstring shown = widen(state_->display);
        if (state_->card) shown = std::wstring(1, L" 123456789ABCDEF"[state_->function]) + L"  " + shown;
        HGDIOBJ before = SelectObject(dc, digits_);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, kLit);
        SIZE size{};
        GetTextExtentPoint32W(dc, shown.c_str(), static_cast<int>(shown.size()), &size);
        // What the modelled panel shows can be longer than four digits.
        if (size.cx > r.right - r.left) SelectObject(dc, GetWindowFont(item.hwndItem));
        DrawTextW(dc, shown.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, before);
        return;
    }
    const int light = static_cast<int>(item.CtlID) - IDC_PANEL_LIGHT_FIRST;
    if (light < 0 || light >= kLights) return;
    FillRect(dc, &r, GetSysColorBrush(COLOR_BTNFACE));
    const bool lit = state_ && state_->lights[static_cast<std::size_t>(light)];
    const int size = scaled(window_, 10);
    const int top = (r.top + r.bottom - size) / 2;
    HBRUSH brush = CreateSolidBrush(lit ? kLit : kDark);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, r.left, top, r.left + size + 1, top + size + 1);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
    r.left += size + scaled(window_, 6);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(state_ ? COLOR_BTNTEXT : COLOR_GRAYTEXT));
    const int first = IDS_PANEL_LIGHT_FIRST + (state_ && !state_->card ? kLights : 0);
    DrawTextW(dc, text(static_cast<UINT>(first + light)).c_str(), -1, &r, DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

void PanelPage::refresh(const monitor::SessionStatus& status)
{
    if (running_ != status.running) {
        running_ = status.running;
        EnableWindow(GetDlgItem(dialog_, IDC_PANEL_LOAD), state_ && !running_);
    }
    if (!status.constructed || !status.microcodeCsp) {
        show(std::nullopt);
        return;
    }
    if (polling_ || !IsWindowVisible(window_)) return;
    polling_ = true;
    auto state = std::make_shared<std::optional<monitor::PanelState>>();
    shell_.poll([state](monitor::SimulatorSession& session) { *state = session.panelState(); },
                [this, state](const Shell::Result&) {
                    polling_ = false;
                    show(*state);
                });
}

void PanelPage::show(const std::optional<monitor::PanelState>& state)
{
    if (same(state, state_)) return;
    state_ = state;
    for (HWND child = GetWindow(dialog_, GW_CHILD); child != nullptr; child = GetWindow(child, GW_HWNDNEXT))
        EnableWindow(child, state_.has_value());
    EnableWindow(GetDlgItem(dialog_, IDC_PANEL_LOAD), state_ && !running_);
    const bool card = state_ && state_->card;
    // The card's switch has two positions, and its keys no Stop.
    ShowWindow(GetDlgItem(dialog_, IDC_PANEL_KEY_MANUAL), card ? SW_HIDE : SW_SHOW);
    ShowWindow(GetDlgItem(dialog_, IDC_PANEL_STOP), card ? SW_HIDE : SW_SHOW);
    ShowWindow(GetDlgItem(dialog_, IDC_PANEL_FLIP), card ? SW_SHOW : SW_HIDE);
    HWND functions = GetDlgItem(dialog_, IDC_PANEL_FUNCTION);
    if (!ComboBox_GetDroppedState(functions)) ComboBox_SetCurSel(functions, state_ ? state_->function - 1 : -1);
    const std::string key = state_ ? state_->key : std::string();
    CheckDlgButton(dialog_, IDC_PANEL_KEY_NORMAL, key == "normal" ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog_, IDC_PANEL_KEY_SERVICE, key == "service" ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog_, IDC_PANEL_KEY_MANUAL, key == "manual" ? BST_CHECKED : BST_UNCHECKED);
    InvalidateRect(dialog_, nullptr, FALSE);
}

}  // namespace sim36::gui
