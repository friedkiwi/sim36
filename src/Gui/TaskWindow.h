// The progress of a download or an installation, with Cancel: a dialog
// that keeps its owner from working, or the bar above the tabs.
#pragma once

#include <functional>
#include <string>

#include "Gui/Win32.h"
#include "Host/OperatorIo.h"

namespace sim36::gui {

class TaskWindow {
public:
    enum class Form { Dialog, Bar };

    // The dialog's title is `caption`, or "Download".
    TaskWindow(HWND owner, Form form, std::function<void()> cancel, const std::wstring& caption = {});
    ~TaskWindow();
    TaskWindow(const TaskWindow&) = delete;
    TaskWindow& operator=(const TaskWindow&) = delete;

    HWND window() const { return window_; }
    // A new task: its progress is not known yet.
    void begin(const std::wstring& label);
    void advance(const host::TaskProgress& progress);
    bool translate(MSG& message) { return IsDialogMessageW(window_, &message) != FALSE; }

    // The bar only.
    int height() const;
    void place(int x, int y, int width);
    void dpiChanged();

private:
    static INT_PTR CALLBACK proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    void create();
    void setPosition(int position);

    HWND owner_;
    Form form_;
    std::function<void()> cancel_;
    HWND window_ = nullptr;
    std::wstring label_;
    host::TaskProgress progress_;
    int position_ = -2;        // -1 is a marquee
    bool cancelled_ = false;
};

}  // namespace sim36::gui
