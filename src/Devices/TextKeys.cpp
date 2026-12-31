#include "Devices/TextKeys.h"

#include <optional>

#include "Devices/TwinaxScreen.h"
#include "Host/ConsoleDisplay.h"

namespace sim36::devices {

namespace {

std::optional<host::ConsoleDisplay::TextKey> textKey(TwinaxScreen::Key key)
{
    using From = TwinaxScreen::Key;
    using To = host::ConsoleDisplay::TextKey;
    switch (key) {
    case From::Character: return To::Character;
    case From::FieldExit: return To::Return;
    case From::Tab: return To::Tab;
    case From::Backtab: return To::Backtab;
    case From::Backspace: return To::Backspace;
    case From::Delete: return To::Delete;
    case From::Insert: return To::Insert;
    case From::Home: return To::Home;
    case From::End: return To::End;
    case From::NewLine: return To::NewLine;
    case From::Up: return To::Up;
    case From::Down: return To::Down;
    case From::Left: return To::Left;
    case From::Right: return To::Right;
    case From::Aid: return To::Aid;
    case From::TextFunction: return To::Function;
    default: return std::nullopt;
    }
}

}  // namespace

void showTextScreen(TwinaxScreen& screen, const host::ConsoleDisplay& display)
{
    if (display.textMode())
        screen.showText(display.textScreenBytes(), display.cursorRow(), display.cursorCol(), display.textInserting());
}

void editTextScreen(TwinaxScreen& screen, host::ConsoleDisplay& display)
{
    screen.setTextKeys([&screen, &display](TwinaxScreen::Key pressed, uint8_t value) {
        const auto key = textKey(pressed);
        if (!key) return TwinaxScreen::TextAnswer{0, 5};
        display.setCursor(screen.cursor() / screen.cols() + 1, screen.cursor() % screen.cols() + 1);
        const host::ConsoleDisplay::TextAnswer answer = display.editText(*key, value);
        showTextScreen(screen, display);
        return TwinaxScreen::TextAnswer{answer.aid, answer.error};
    });
}

}  // namespace sim36::devices
