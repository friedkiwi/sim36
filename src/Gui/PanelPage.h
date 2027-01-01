// The first tab: the 5362's operator panel, and under it the monitor.
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>

#include "Gui/Model/FrontPanel.h"
#include "Gui/MonitorPage.h"
#include "Gui/Page.h"

namespace sim36::gui {

class PanelPage final : public Page {
public:
    // `digits` gets what the display shows, for the toolbar.
    PanelPage(Shell& shell, HWND parent, std::function<void(const std::wstring&)> digits);
    ~PanelPage() override;

    std::wstring title() const override { return text(IDS_TAB_PANEL); }
    HWND window() const override { return window_; }
    void focus() override { monitor_->focus(); }
    bool translate(MSG& message) override { return monitor_->translate(message); }
    void dpiChanged(int dpi) override;
    void sessionStarted() override;
    void sessionEnded() override;
    void output(const std::string& text) override { monitor_->output(text); }
    void refresh(const monitor::SessionStatus& status) override;
    void setLocked(bool locked) override;

private:
    static constexpr int kButtons = 10;

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    // From the panel's own units to the window's pixels.
    int at(int units) const { return MulDiv(units, scale_, 1000); }
    RECT place(int x, int y, int width, int height) const;
    void layout();
    void makeFonts();
    void paint();
    void drawPanel(HDC dc) const;
    void drawButton(const DRAWITEMSTRUCT& item) const;
    void label(HDC dc, UINT id, int x, int y, int width) const;
    void clicked(int id);
    void act(FrontPanel::Action action, const std::string& command = {});
    void load();
    std::wstring digits() const;
    void showDigits();
    void showInUse();
    void show(const std::optional<monitor::PanelState>& state);
    void update();

    HWND window_ = nullptr, tips_ = nullptr;
    std::array<HWND, kButtons> buttons_{};
    std::unique_ptr<MonitorPage> monitor_;
    HFONT labels_ = nullptr, words_ = nullptr;
    int scale_ = 1000;   // pixels for 1000 units
    int left_ = 0, height_ = 0;
    std::optional<monitor::PanelState> state_;
    FrontPanel panel_;
    ULONGLONG codeAt_ = 0;   // when the reference code last changed on the panel
    std::wstring shownDigits_;
    bool shownInUse_ = false;
    std::function<void(const std::wstring&)> digits_;
    monitor::SessionStatus status_;
    bool locked_ = false;
    bool polling_ = false;
    ULONGLONG polled_ = 0;
};

}  // namespace sim36::gui
