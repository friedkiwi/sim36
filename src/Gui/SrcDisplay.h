// The four digits of the Operator Panel tab, on the toolbar.
#pragma once

#include <windows.h>

#include <string>

namespace sim36::gui {

class SrcDisplay {
public:
    explicit SrcDisplay(HWND parent);
    HWND window() const { return window_; }
    // At most four characters; dark when empty.
    void show(const std::wstring& digits);
    // The size at the window's DPI.
    SIZE size() const;

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void paint();

    HWND window_ = nullptr;
    std::wstring digits_;
};

}  // namespace sim36::gui
