// Machine > Network Terminals: the multiplexer, its sessions, and the direct
// listeners and TWX1 buses.  A window of its own, hidden while closed.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "Gui/Page.h"
#include "Gui/RowList.h"
#include "Host/TerminalSession.h"

namespace sim36::gui {

class TerminalsWindow {
public:
    // Owned by the shell's window: it closes with that one.
    explicit TerminalsWindow(Shell& shell);
    ~TerminalsWindow();
    TerminalsWindow(const TerminalsWindow&) = delete;
    TerminalsWindow& operator=(const TerminalsWindow&) = delete;

    // Opens it, or brings it to the front.
    void show();
    // Its keys.  True when the window used the message.
    bool translate(MSG& message);
    void sessionStarted() { polled_ = 0; }
    void sessionEnded();
    // Four times a second, and after each command.
    void refresh(const monitor::SessionStatus& status);

private:
    struct Snapshot;

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    void close();
    void savePlace();
    void dpiChanged(int dpi);
    void layout();
    void poll();
    void take(const Snapshot& snapshot);
    void updateActions();
    const host::TerminalSessionInfo* selected() const;
    void disconnect();
    void reset();
    void contextMenu(LPARAM lp);

    Shell& shell_;
    HWND window_ = nullptr, multiplexer_ = nullptr, heading_ = nullptr;
    HWND disconnect_ = nullptr, reset_ = nullptr;
    std::unique_ptr<RowList> sessions_, listeners_;
    HWND focus_ = nullptr;   // when the window was last active
    HFONT font_ = nullptr;
    std::vector<host::TerminalSessionInfo> shown_;
    bool constructed_ = false, microcodeCsp_ = false, sessionOpen_ = false;
    bool polling_ = false;
    bool maximized_ = false;   // open it that way the first time
    ULONGLONG polled_ = 0;   // when; 0: at once
};

}  // namespace sim36::gui
