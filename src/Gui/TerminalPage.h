// The tab of one display station: the picture of a DisplayTerminal, and the
// PC keyboard as a 5250 one.
//
// The keys, the font and the colours are StationSettings.  A Ctrl key counts
// when it is let go with no other key in between, so Ctrl+C, Ctrl+V and
// Ctrl+1 stay what they are.
#pragma once

#include <atomic>
#include <memory>
#include <string>

#include "Gui/DisplayTerminal.h"
#include "Gui/Page.h"
#include "Gui/StationKeys.h"

namespace sim36::gui {

class TerminalPage final : public Page {
public:
    // Made while a session is open; takes its station at once.
    TerminalPage(Shell& shell, HWND parent, std::string station, StationSettings settings);
    ~TerminalPage() override;

    const std::string& station() const { return station_; }
    void setSettings(StationSettings settings);
    // No beep, whatever the settings say: an installation is running.
    void setQuiet(bool quiet) { quiet_ = quiet; }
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
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    void attach();
    void perform(StationKey key);
    void character(wchar_t c);
    void beep() const;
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
    void drawCode(HDC dc, int x, int y, uint8_t code) const;
    void drawSelection(HDC dc);
    void drawCursor(HDC dc);
    void drawStatus(HDC dc);
    void fitFont();
    void createBar();
    void updateBar();
    void barFont();
    COLORREF colour(std::size_t which) const;
    COLORREF background() const { return colour(StationSettings::kBackground); }
    // Between a colour and the background.
    COLORREF faint(DisplayTerminal::Color color, int percent) const;
    void dropBitmap();

    const std::string station_;
    StationSettings settings_;
    std::shared_ptr<DisplayTerminal> terminal_;
    // A change has been posted and not yet drawn.
    std::shared_ptr<std::atomic<bool>> posted_ = std::make_shared<std::atomic<bool>>(false);
    HWND window_ = nullptr;
    HWND bar_ = nullptr;     // the keys a PC keyboard has no obvious place for
    HFONT barFont_ = nullptr;
    int barHeight_ = 0;
    DisplayTerminal::Picture picture_;
    int dpi_ = 96;

    HFONT font_ = nullptr;
    HFONT codeFont_ = nullptr;   // two digits in one cell
    int cellWidth_ = 0, cellHeight_ = 0, left_ = 0, top_ = 0;
    int fittedRows_ = 0, fittedCols_ = 0;
    HBITMAP bitmap_ = nullptr;
    int width_ = 0, height_ = 0;
    bool dirty_ = true;
    bool blinkOn_ = true;

    ChordReader reader_;
    wchar_t highSurrogate_ = 0;
    int pressedAt_ = -1;       // the cell the mouse button went down on
    int selectedFrom_ = -1, selectedTo_ = -1;
    bool constructed_ = false;
    bool quiet_ = false;
    bool microcodeCsp_ = false;
    ULONGLONG attachedAt_ = 0;   // when it was last tried
};

}  // namespace sim36::gui
