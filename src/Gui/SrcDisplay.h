// The system reference code, as the red digits of the machine's panel.
#pragma once

#include <windows.h>

namespace sim36::gui {

class SrcDisplay {
public:
    explicit SrcDisplay(HWND parent);
    HWND window() const { return window_; }
    // Four hexadecimal digits; dark when negative.
    void show(int code);
    // The size at the window's DPI.
    SIZE size() const;

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void paint();

    HWND window_ = nullptr;
    int code_ = -1;
};

}  // namespace sim36::gui
