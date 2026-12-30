// The Network Terminals tab: the multiplexer, its sessions, and the direct
// listeners and TWX1 buses.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "Gui/Page.h"
#include "Gui/RowList.h"
#include "Host/TerminalSession.h"

namespace sim36::gui {

class TerminalsPage final : public Page {
public:
    TerminalsPage(Shell& shell, HWND parent);
    ~TerminalsPage() override;

    std::wstring title() const override { return text(IDS_TAB_TERMINALS); }
    HWND window() const override { return window_; }
    void focus() override { SetFocus(sessions_->window()); }
    bool translate(MSG& message) override;
    void dpiChanged(int dpi) override;
    void sessionStarted() override { polled_ = 0; }
    void sessionEnded() override;
    void refresh(const monitor::SessionStatus& status) override;

private:
    struct Snapshot;

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    void layout();
    void poll();
    void take(const Snapshot& snapshot);
    void updateActions();
    const host::TerminalSessionInfo* selected() const;
    void disconnect();
    void reset();
    void contextMenu(LPARAM lp);

    HWND window_ = nullptr, multiplexer_ = nullptr, heading_ = nullptr;
    HWND disconnect_ = nullptr, reset_ = nullptr;
    std::unique_ptr<RowList> sessions_, listeners_;
    HFONT font_ = nullptr;
    std::vector<host::TerminalSessionInfo> shown_;
    bool constructed_ = false, microcodeCsp_ = false, sessionOpen_ = false;
    bool polling_ = false;
    ULONGLONG polled_ = 0;   // when; 0: at once
};

}  // namespace sim36::gui
