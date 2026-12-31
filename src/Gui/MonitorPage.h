// The command line, under the operator panel: the output, and a line to type
// commands.
#pragma once

#include <string>
#include <vector>

#include "Gui/Page.h"

namespace sim36::gui {

class MonitorPage final : public Page {
public:
    MonitorPage(Shell& shell, HWND parent);
    ~MonitorPage() override;

    std::wstring title() const override { return {}; }
    HWND window() const override { return window_; }
    void setLocked(bool locked) override { EnableWindow(input_, !locked); }
    void focus() override { SetFocus(input_); }
    bool translate(MSG& message) override;
    void dpiChanged(int dpi) override;
    void output(const std::string& text) override;

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void layout();
    bool atNewest() const;
    void enter();
    void recall(int step);
    void complete();

    HWND window_ = nullptr, output_ = nullptr, input_ = nullptr;
    HFONT font_ = nullptr;
    int rowHeight_ = 0;
    int lineHeight_ = 1;
    std::vector<std::wstring> history_;
    std::size_t recalled_ = 0;
};

}  // namespace sim36::gui
