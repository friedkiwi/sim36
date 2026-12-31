#include "Gui/TaskWindow.h"

#include <algorithm>

#include "Gui/Model/TaskFeed.h"

namespace sim36::gui {

namespace {

constexpr int kRange = 1000;

}  // namespace

TaskWindow::TaskWindow(HWND owner, Form form, std::function<void()> cancel, const std::wstring& caption)
    : owner_(owner), form_(form), cancel_(std::move(cancel))
{
    create();
    if (!caption.empty()) SetWindowTextW(window_, caption.c_str());
}

TaskWindow::~TaskWindow()
{
    SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
    // The owner first: else Windows gives another program the focus.
    if (form_ == Form::Dialog) EnableWindow(owner_, TRUE);
    DestroyWindow(window_);
}

void TaskWindow::create()
{
    window_ = CreateDialogParamW(instance(), MAKEINTRESOURCEW(form_ == Form::Dialog ? IDD_TASK : IDD_INSTALL_BAR), owner_,
                                 proc, reinterpret_cast<LPARAM>(this));
    SendDlgItemMessageW(window_, IDC_TASK_BAR, PBM_SETRANGE32, 0, kRange);
    position_ = -2;
    if (form_ == Form::Dialog) EnableWindow(owner_, FALSE);
}

INT_PTR CALLBACK TaskWindow::proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, GWLP_USERDATA, lp);
        return TRUE;
    }
    auto* self = reinterpret_cast<TaskWindow*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
    if (self == nullptr || message != WM_COMMAND || LOWORD(wp) != IDCANCEL) return FALSE;
    if (self->cancelled_) return TRUE;
    self->cancelled_ = true;
    EnableWindow(GetDlgItem(dialog, IDCANCEL), FALSE);
    self->cancel_();
    return TRUE;
}

void TaskWindow::begin(const std::wstring& label)
{
    label_ = label;
    SetDlgItemTextW(window_, IDC_TASK_LABEL, label.c_str());
    advance({});
    ShowWindow(window_, SW_SHOW);
}

void TaskWindow::advance(const host::TaskProgress& progress)
{
    progress_ = progress;
    setPosition(taskPosition(progress, kRange));
    if (form_ != Form::Bar) return;
    std::wstring now;
    if (progress.steps > 0) {
        now = text(IDS_INSTALL_STEP, std::to_wstring(progress.step));
        now.replace(now.find(L"%2"), 2, std::to_wstring(progress.steps));
        now.replace(now.find(L"%3"), 2, widen(progress.text));
    } else {
        now = widen(progress.text);
    }
    HWND line = GetDlgItem(window_, IDC_TASK_TEXT);
    if (windowText(line) != now) SetWindowTextW(line, now.c_str());
}

void TaskWindow::setPosition(int position)
{
    if (position == position_) return;
    HWND bar = GetDlgItem(window_, IDC_TASK_BAR);
    const bool marquee = position < 0;
    if (marquee != (position_ < 0) || position_ == -2) {
        const LONG_PTR style = GetWindowLongPtrW(bar, GWL_STYLE);
        SetWindowLongPtrW(bar, GWL_STYLE, marquee ? style | PBS_MARQUEE : style & ~static_cast<LONG_PTR>(PBS_MARQUEE));
        SendMessageW(bar, PBM_SETMARQUEE, marquee, 0);
    }
    if (!marquee) SendMessageW(bar, PBM_SETPOS, static_cast<WPARAM>(position), 0);
    position_ = position;
}

int TaskWindow::height() const
{
    RECT r{0, 0, 0, 24};
    MapDialogRect(window_, &r);
    return r.bottom;
}

void TaskWindow::place(int x, int y, int width)
{
    SetWindowPos(window_, HWND_TOP, x, y, width, height(), SWP_NOACTIVATE);
    HWND cancel = GetDlgItem(window_, IDCANCEL);
    RECT b{}, at{0, 5, 6, 0};
    GetClientRect(cancel, &b);
    MapDialogRect(window_, &at);
    const int left = std::max(width - static_cast<int>(b.right + at.right), 0);
    SetWindowPos(cancel, nullptr, left, at.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void TaskWindow::dpiChanged()
{
    SetWindowLongPtrW(window_, GWLP_USERDATA, 0);
    DestroyWindow(window_);
    create();
    const host::TaskProgress progress = progress_;
    begin(label_);
    advance(progress);
    EnableWindow(GetDlgItem(window_, IDCANCEL), !cancelled_);
}

}  // namespace sim36::gui
