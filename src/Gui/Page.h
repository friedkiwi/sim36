// One tab of the main window.
#pragma once

#include <functional>
#include <string>

#include "Gui/GuiIo.h"
#include "Gui/Win32.h"
#include "Monitor/SessionController.h"

namespace sim36::gui {

// What a page may use of the program around it.  Window thread only.
class Shell {
public:
    using Result = monitor::SessionController::Result;
    using Done = std::function<void(const Result&)>;

    virtual ~Shell() = default;
    virtual HWND window() const = 0;
    // The owner for a question while the New Machine wizard may be open.
    virtual HWND front() const = 0;
    virtual monitor::SessionController& controller() = 0;
    // Run a monitor command; an error is also shown in a message box.
    virtual void command(const std::string& line) = 0;
    // A line typed at the monitor: its error shows in the output only.
    virtual void typed(const std::string& line) = 0;
    // The same for work that is not a command.  `done` runs on the window
    // thread afterwards; it replaces the message box.
    virtual void run(monitor::SessionController::Work work,
                     Done done = nullptr) = 0;
    // For what a page polls: never counted as busy, its errors are dropped.
    virtual void poll(monitor::SessionController::Work work, Done done) = 0;
    // The session's terminals, at once, also while a command runs.
    virtual void withTerminals(const std::function<void(host::LocalTerminals&)>& use) = 0;
    // The same for work that IPLs: after what the IPL button asks first.
    virtual void startMachine(monitor::SessionController::Work work) = 0;
    // The definition was changed by something other than a command.
    virtual void definitionChanged() = 0;
    virtual void selectPage(class Page& page) = 0;
    // The page's title() has changed.
    virtual void titleChanged(class Page& page) = 0;
};

// An error's words for a dialog.
inline std::wstring failureText(const Shell::Result& result)
{
    return widen(result.failure.reason.empty() ? result.error : result.failure.reason);
}

class Page {
public:
    explicit Page(Shell& shell) : shell_(shell) {}
    virtual ~Page() = default;
    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;

    virtual std::wstring title() const = 0;
    // A child of the main window; the main window sizes and shows it.
    virtual HWND window() const = 0;
    virtual void focus() { SetFocus(window()); }
    // Before accelerators and dialog keys.  True when the page used it.
    virtual bool translate(MSG&) { return false; }
    // The pages' own accelerators are off while this one is shown, except
    // those with Ctrl; a terminal says true.
    virtual bool wantsAllKeys() const { return false; }
    virtual void dpiChanged(int /*dpi*/) {}
    virtual void sessionStarted() {}
    virtual void sessionEnded() {}
    // Text for the operator, as it is written.
    virtual void output(const std::string&) {}
    // Four times a second, and after each command.
    virtual void refresh(const monitor::SessionStatus&) {}
    // The session is about to be replaced or the program to end.  A page
    // with work that would be lost asks, and says whether to go on.
    virtual bool mayClose() { return true; }
    // It has work that a new machine would lose.
    virtual bool edited() const { return false; }
    // The definition is about to be used without what a page has not
    // applied.  The page asks `question` when that is so.
    virtual bool mayGoWithout(UINT /*question*/) { return true; }
    // An installation has the machine: show it, but take no input.
    virtual void setLocked(bool /*locked*/) {}

protected:
    Shell& shell_;
};

}  // namespace sim36::gui
