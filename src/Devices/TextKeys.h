// A text (word processing) screen on a work station screen: ConsoleDisplay
// has the text and edits it, TwinaxScreen the keyboard.
#pragma once

namespace sim36::host { class ConsoleDisplay; }

namespace sim36::devices {

class TwinaxScreen;

// Show the display's text screen, if it has one.
void showTextScreen(TwinaxScreen& screen, const host::ConsoleDisplay& display);
// The screen's keys edit the display's text screen from now on.  Both must
// stay where they are.
void editTextScreen(TwinaxScreen& screen, host::ConsoleDisplay& display);

}  // namespace sim36::devices
