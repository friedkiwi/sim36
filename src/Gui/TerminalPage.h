// The tab of one display station: the picture of a DisplayTerminal, and the
// PC keyboard as a 5250 one.
//
// Keys: Enter; Field Exit is right Ctrl or Ctrl+Enter; Field+ and Field- are
// the keypad's; F1-F12, with Shift PF13-PF24; Page Up and Down roll; Esc is
// Attn, Shift+Esc Sys Req; left Ctrl or Ctrl+R is Error Reset; Shift+Enter is
// New Line; Home, End, Tab, Shift+Tab, the arrows, Insert, Delete,
// Backspace; Alt+F1 Help, Alt+Insert Dup, Alt+End Erase Input, Ctrl+P Print,
// Pause Clear.  A Ctrl key counts when it is let go with no other key in
// between, so Ctrl+C, Ctrl+V and Ctrl+1 stay what they are.
#pragma once

#include <atomic>
#include <memory>
#include <string>

#include "Gui/DisplayTerminal.h"
#include "Gui/Page.h"

namespace sim36::gui {

class TerminalPage final : public Page {
public:
    // Made while a session is open; takes its station at once.
    TerminalPage(Shell& shell, HWND parent, std::string station);
    ~TerminalPage() override;

    const std::string& station() const { return station_; }
    bool isConsole() const { return station_ == "0.0"; }
    // Shows the display but takes no keys, while an installation uses it.
    void setLocked(bool locked) override { terminal_->setLocked(locked); }

    std::wstring title() const override;
    HWND window() const override { return window_; }
    bool translate(MSG& message) override;
    bool wantsAllKeys() const override { return true; }
    void dpiChanged(int dpi) override;
    void sessionStarted() override { attach(); }
    void refresh(const monitor::SessionStatus& status) override;

private:
    enum class Control { None, Left, Right };

    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    void attach();
    bool keyDown(WPARAM key, LPARAM lp);
    bool controlKey(WPARAM key);
    bool altKey(WPARAM key);
    bool plainKey(WPARAM key, bool shift);
    void character(wchar_t c);
    void copy();
    void paste();
    void contextMenu(LPARAM at);
    void resetDisplay();

    int cellAt(LPARAM point) const;
    void select(int from, int to);
    bool hasSelection() const { return selectedFrom_ >= 0; }

    void screenChanged();
    void redraw();
    void paint();
    void render(HDC dc);
    void drawCells(HDC dc, int row, int first, int count);
    void drawSelection(HDC dc);
    void drawCursor(HDC dc);
    void drawStatus(HDC dc);
    void fitFont();
    void dropBitmap();

    const std::string station_;
    std::shared_ptr<DisplayTerminal> terminal_;
    // A change has been posted and not yet drawn.
    std::shared_ptr<std::atomic<bool>> posted_ = std::make_shared<std::atomic<bool>>(false);
    HWND window_ = nullptr;
    DisplayTerminal::Picture picture_;
    int dpi_ = 96;

    HFONT font_ = nullptr;
    int cellWidth_ = 0, cellHeight_ = 0, left_ = 0, top_ = 0;
    int fittedRows_ = 0, fittedCols_ = 0;
    HBITMAP bitmap_ = nullptr;
    int width_ = 0, height_ = 0;
    bool dirty_ = true;
    bool blinkOn_ = true;

    Control control_ = Control::None;
    wchar_t highSurrogate_ = 0;
    int pressedAt_ = -1;       // the cell the mouse button went down on
    int selectedFrom_ = -1, selectedTo_ = -1;
    bool constructed_ = false;
    bool microcodeCsp_ = false;
    ULONGLONG attachedAt_ = 0;   // when it was last tried
};

}  // namespace sim36::gui
