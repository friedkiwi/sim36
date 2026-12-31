// How a station's tab looks and what its keys do.  These are the user's own,
// not the machine's: they are kept per user, and not in the command file.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace sim36::gui {

// What a key can do.  The names are kept between runs.
enum class StationKey : uint8_t {
    None, Enter, FieldExit, FieldPlus, FieldMinus, ErrorReset, Attention, SystemRequest, Help, Print, Clear, RollUp,
    RollDown, Home, EndOfField, Tab, Backtab, NewLine, Up, Down, Left, Right, Insert, Delete, Backspace, Dup, EraseInput,
    Copy, Paste, Function1,
    Function24 = Function1 + 23,
};
constexpr int kStationKeys = static_cast<int>(StationKey::Function24);   // 1 to this

// A PC key with its modifiers; `code` is Windows' virtual key.  Left and right
// Ctrl by themselves are keys too: they count when they are let go.
struct KeyChord {
    static constexpr uint16_t kLeftControl = 0xA2, kRightControl = 0xA3;

    uint16_t code = 0;
    bool shift = false, control = false, alt = false;
    bool keypad = false;   // the keypad's Enter

    bool operator<(const KeyChord& o) const { return rank() < o.rank(); }
    bool operator==(const KeyChord& o) const { return rank() == o.rank(); }
    // Not a key that types, nor one that Windows keeps.
    bool assignable() const;

private:
    uint32_t rank() const
    {
        return static_cast<uint32_t>(code) << 4 | (shift ? 8U : 0U) | (control ? 4U : 0U) | (alt ? 2U : 0U) | (keypad ? 1U : 0U);
    }
};

class KeyMap {
public:
    // The keys docs/gui.md lists.
    KeyMap();

    // What the key does.  With Shift, or on the keypad, a key that has nothing
    // of its own does what it does without.
    StationKey find(KeyChord chord) const;
    // Without that.
    StationKey assigned(const KeyChord& chord) const;
    std::vector<KeyChord> chords(StationKey key) const;
    // One key does one thing: it stops doing another.
    void assign(const KeyChord& chord, StationKey key) { keys_[chord] = key; }
    void clear(StationKey key);

    bool operator==(const KeyMap& o) const { return keys_ == o.keys_; }
    bool operator!=(const KeyMap& o) const { return !(*this == o); }

private:
    friend struct StationSettings;
    std::map<KeyChord, StationKey> keys_;
};

struct StationSettings {
    // 0xRRGGBB, in the order of DisplayTerminal::Color, then the background.
    static constexpr std::size_t kColours = 8, kBackground = 7;
    using Colours = std::array<uint32_t, kColours>;
    enum Scheme { Standard, Green, Amber, Paper, kSchemes };
    static const Colours& scheme(int which);

    std::string font = "Consolas";
    int points = 0;              // 0: as large as fits
    bool blockCursor = true;     // else an underline
    bool blinkingCursor = true;
    bool separators = true;      // of columns
    bool alarm = true;
    Colours colours = scheme(Standard);
    KeyMap keys;

    bool operator==(const StationSettings& o) const;
    bool operator!=(const StationSettings& o) const { return !(*this == o); }

    std::string text() const;
    // A line it does not know, or that is wrong, leaves the default.
    static StationSettings fromText(const std::string& text);
};

// The settings of all stations, and of those that have their own.
class StationProfiles {
public:
    // "" for all stations.
    const StationSettings& of(const std::string& station) const;
    // The same as all stations is no setting of its own.
    void set(const std::string& station, const StationSettings& settings);
    // A station goes back to those of all stations, these to the defaults.
    void reset(const std::string& station);

    std::string text() const;
    static StationProfiles fromText(const std::string& text);

private:
    StationSettings all_;
    std::map<std::string, StationSettings> own_;
};

}  // namespace sim36::gui
