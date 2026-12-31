// PC keys as KeyChords, from the messages of a window with the focus.
#pragma once

#include <optional>
#include <string>

#include "Gui/Model/StationSettings.h"
#include "Gui/Win32.h"

namespace sim36::gui {

class ChordReader {
public:
    // The key a message completes: a Ctrl key by itself when it is let go.
    std::optional<KeyChord> read(const MSG& message);
    // Ctrl was used for something else.
    void reset() { control_ = 0; }

private:
    uint16_t control_ = 0;
};

// "Ctrl+R", with the names of the user's keyboard; empty when a key has none.
std::wstring chordName(const KeyChord& chord);
std::wstring stationKeyName(StationKey key);

}  // namespace sim36::gui
