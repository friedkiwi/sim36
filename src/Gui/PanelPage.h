// The microcode CSP's operator panel: the `panel` commands as controls.
#pragma once

#include <optional>
#include <string>

#include "Gui/Page.h"

namespace sim36::gui {

class PanelPage final : public Page {
public:
    PanelPage(Shell& shell, HWND parent);
    ~PanelPage() override;

    std::wstring title() const override { return text(IDS_TAB_PANEL); }
    HWND window() const override { return window_; }
    void focus() override;
    bool translate(MSG& message) override;
    void dpiChanged(int dpi) override;
    void sessionEnded() override { show(std::nullopt); }
    void refresh(const monitor::SessionStatus& status) override;

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static INT_PTR CALLBACK dialogProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    void createDialog();
    void clicked(int id, int notification);
    void draw(const DRAWITEMSTRUCT& item);
    void show(const std::optional<monitor::PanelState>& state);

    HWND window_ = nullptr, dialog_ = nullptr;
    HFONT digits_ = nullptr;
    std::optional<monitor::PanelState> state_;
    bool running_ = false;
    bool polling_ = false;
};

}  // namespace sim36::gui
