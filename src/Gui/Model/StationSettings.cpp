#include "Gui/Model/StationSettings.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

#include <fmt/format.h>

namespace sim36::gui {

namespace {

// Windows' virtual keys.
constexpr uint16_t kBack = 0x08, kTab = 0x09, kReturn = 0x0D, kPause = 0x13, kEscape = 0x1B, kSpace = 0x20, kPageUp = 0x21,
                   kPageDown = 0x22, kEnd = 0x23, kHome = 0x24, kLeft = 0x25, kUp = 0x26, kRight = 0x27, kDown = 0x28,
                   kInsert = 0x2D, kDelete = 0x2E, kApps = 0x5D, kMultiply = 0x6A, kAdd = 0x6B, kSubtract = 0x6D,
                   kDivide = 0x6F, kF1 = 0x70, kF4 = 0x73, kF24 = 0x87, kScroll = 0x91;

const char* const kNames[] = {"none",     "enter", "field-exit", "field-plus", "field-minus",   "error-reset",
                              "attn",     "sys-req", "help",     "print",      "clear",         "roll-up",
                              "roll-down", "home", "end-of-field", "tab",      "backtab",       "new-line",
                              "up",       "down",  "left",       "right",      "insert",        "delete",
                              "backspace", "dup",  "erase-input", "copy",      "paste"};
static_assert(sizeof kNames / sizeof *kNames == static_cast<std::size_t>(StationKey::Function1), "a name for each key");

std::string nameOf(StationKey key)
{
    const auto at = static_cast<std::size_t>(key);
    const auto first = static_cast<std::size_t>(StationKey::Function1);
    return at < first ? kNames[at] : "pf" + std::to_string(at - first + 1);
}

StationKey keyNamed(const std::string& name)
{
    for (int k = 1; k <= kStationKeys; ++k)
        if (nameOf(static_cast<StationKey>(k)) == name) return static_cast<StationKey>(k);
    return StationKey::None;
}

constexpr uint32_t rgb(int r, int g, int b) { return static_cast<uint32_t>(r << 16 | g << 8 | b); }

}  // namespace

bool KeyChord::assignable() const
{
    if (control && alt) return false;   // AltGr: a character
    if (alt) return code != 0 && code != kF4 && code != kSpace && code != kTab && code != kEscape;
    if (control) return code != 0 && code != kEscape;
    switch (code) {
    case kBack: case kTab: case kReturn: case kPause: case kEscape: case kInsert: case kDelete: case kApps:
    case kMultiply: case kAdd: case kSubtract: case kDivide: case kScroll: case kLeftControl: case kRightControl:
        return true;
    default: return (code >= kPageUp && code <= kDown) || (code >= kF1 && code <= kF24);
    }
}

KeyMap::KeyMap()
{
    using K = StationKey;
    const auto plain = [this](uint16_t code, K key) { keys_[{code}] = key; };
    const auto shift = [this](uint16_t code, K key) { keys_[{code, true}] = key; };
    const auto control = [this](uint16_t code, K key) { keys_[{code, false, true}] = key; };
    const auto alt = [this](uint16_t code, K key) { keys_[{code, false, false, true}] = key; };
    plain(kReturn, K::Enter);
    plain(KeyChord::kRightControl, K::FieldExit);
    control(kReturn, K::FieldExit);
    plain(kAdd, K::FieldPlus);
    plain(kSubtract, K::FieldMinus);
    plain(KeyChord::kLeftControl, K::ErrorReset);
    control('R', K::ErrorReset);
    plain(kEscape, K::Attention);
    shift(kEscape, K::SystemRequest);
    alt(kF1, K::Help);
    control('P', K::Print);
    plain(kPause, K::Clear);
    plain(kPageDown, K::RollUp);
    plain(kPageUp, K::RollDown);
    plain(kHome, K::Home);
    plain(kEnd, K::EndOfField);
    plain(kTab, K::Tab);
    shift(kTab, K::Backtab);
    shift(kReturn, K::NewLine);
    plain(kUp, K::Up);
    plain(kDown, K::Down);
    plain(kLeft, K::Left);
    plain(kRight, K::Right);
    plain(kInsert, K::Insert);
    plain(kDelete, K::Delete);
    plain(kBack, K::Backspace);
    alt(kInsert, K::Dup);
    alt(kEnd, K::EraseInput);
    control('C', K::Copy);
    control(kInsert, K::Copy);
    control('V', K::Paste);
    shift(kInsert, K::Paste);
    for (uint16_t f = 0; f < 12; ++f) {
        plain(static_cast<uint16_t>(kF1 + f), static_cast<K>(static_cast<int>(K::Function1) + f));
        shift(static_cast<uint16_t>(kF1 + f), static_cast<K>(static_cast<int>(K::Function1) + 12 + f));
    }
}

StationKey KeyMap::assigned(const KeyChord& chord) const
{
    const auto at = keys_.find(chord);
    return at == keys_.end() ? StationKey::None : at->second;
}

StationKey KeyMap::find(KeyChord chord) const
{
    StationKey key = assigned(chord);
    if (key == StationKey::None && chord.keypad) {
        chord.keypad = false;
        key = assigned(chord);
    }
    if (key == StationKey::None && chord.shift) {
        chord.shift = false;
        key = assigned(chord);
    }
    return key;
}

std::vector<KeyChord> KeyMap::chords(StationKey key) const
{
    std::vector<KeyChord> out;
    for (const auto& k : keys_)
        if (k.second == key) out.push_back(k.first);
    return out;
}

void KeyMap::clear(StationKey key)
{
    for (auto at = keys_.begin(); at != keys_.end();) at = at->second == key ? keys_.erase(at) : std::next(at);
}

const StationSettings::Colours& StationSettings::scheme(int which)
{
    // Green, white, red, turquoise, yellow, pink, blue, background.
    static const Colours kColour[kSchemes] = {
        {rgb(36, 216, 48), rgb(240, 240, 240), rgb(255, 72, 72), rgb(88, 240, 240), rgb(255, 255, 80), rgb(255, 120, 255),
         rgb(120, 144, 255), rgb(0, 0, 0)},
        {rgb(36, 216, 48), rgb(150, 255, 160), rgb(36, 216, 48), rgb(36, 216, 48), rgb(150, 255, 160), rgb(36, 216, 48),
         rgb(150, 255, 160), rgb(0, 0, 0)},
        {rgb(255, 176, 0), rgb(255, 224, 140), rgb(255, 176, 0), rgb(255, 176, 0), rgb(255, 224, 140), rgb(255, 176, 0),
         rgb(255, 224, 140), rgb(0, 0, 0)},
        {rgb(0, 110, 20), rgb(0, 0, 0), rgb(190, 0, 0), rgb(0, 110, 120), rgb(130, 90, 0), rgb(150, 0, 150), rgb(0, 50, 190),
         rgb(255, 255, 255)},
    };
    return kColour[which >= 0 && which < kSchemes ? which : 0];
}

bool StationSettings::operator==(const StationSettings& o) const
{
    return font == o.font && points == o.points && blockCursor == o.blockCursor && blinkingCursor == o.blinkingCursor &&
           separators == o.separators && alarm == o.alarm && colours == o.colours && keys == o.keys;
}

std::string StationSettings::text() const
{
    const auto yes = [](bool on) { return on ? "yes" : "no"; };
    std::string out = fmt::format("font={}\nsize={}\nblock-cursor={}\nblinking-cursor={}\nseparators={}\nalarm={}\ncolours=",
                                  font, points, yes(blockCursor), yes(blinkingCursor), yes(separators), yes(alarm));
    for (std::size_t i = 0; i < kColours; ++i) out += fmt::format("{}{:06X}", i == 0 ? "" : " ", colours[i]);
    out += "\n";
    // The default keys are not written, so that a later default reaches them.
    if (keys == KeyMap()) return out;
    out += "keys=own\n";
    for (const auto& k : keys.keys_)
        out += fmt::format("key={:02X}{}{}{}{} {}\n", k.first.code, k.first.shift ? "s" : "", k.first.control ? "c" : "",
                           k.first.alt ? "a" : "", k.first.keypad ? "k" : "", nameOf(k.second));
    return out;
}

StationSettings StationSettings::fromText(const std::string& text)
{
    StationSettings s;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        const std::string name = line.substr(0, equals), value = line.substr(equals + 1);
        const bool yes = value != "no";
        if (name == "font" && !value.empty()) s.font = value;
        else if (name == "size") {
            const int points = std::atoi(value.c_str());
            s.points = points >= 6 && points <= 72 ? points : 0;
        } else if (name == "block-cursor") s.blockCursor = yes;
        else if (name == "blinking-cursor") s.blinkingCursor = yes;
        else if (name == "separators") s.separators = yes;
        else if (name == "alarm") s.alarm = yes;
        else if (name == "colours") {
            std::istringstream words(value);
            Colours read{};
            words >> std::hex;
            const bool whole = std::all_of(read.begin(), read.end(), [&](uint32_t& c) { return words >> c && c <= 0xFFFFFF; });
            if (whole) s.colours = read;
        } else if (name == "keys") s.keys.keys_.clear();
        else if (name == "key") {
            const std::size_t space = value.find(' ');
            if (space == std::string::npos) continue;
            char* end = nullptr;
            KeyChord chord;
            // Two digits: "A" to "F" could be taken for a modifier.
            chord.code = static_cast<uint16_t>(std::strtoul(value.substr(0, 2).c_str(), &end, 16));
            const std::string flags = value.substr(std::min<std::size_t>(2, space), space - std::min<std::size_t>(2, space));
            chord.shift = flags.find('s') != std::string::npos;
            chord.control = flags.find('c') != std::string::npos;
            chord.alt = flags.find('a') != std::string::npos;
            chord.keypad = flags.find('k') != std::string::npos;
            const StationKey key = keyNamed(value.substr(space + 1));
            if (key != StationKey::None && chord.assignable()) s.keys.assign(chord, key);
        }
    }
    return s;
}

const StationSettings& StationProfiles::of(const std::string& station) const
{
    const auto own = own_.find(station);
    return own == own_.end() ? all_ : own->second;
}

void StationProfiles::set(const std::string& station, const StationSettings& settings)
{
    if (station.empty()) all_ = settings;
    else if (settings == all_) own_.erase(station);
    else own_[station] = settings;
}

void StationProfiles::reset(const std::string& station)
{
    if (station.empty()) all_ = {};
    else own_.erase(station);
}

std::string StationProfiles::text() const
{
    std::string out = "[]\n" + all_.text();
    for (const auto& s : own_) out += "[" + s.first + "]\n" + s.second.text();
    return out;
}

StationProfiles StationProfiles::fromText(const std::string& text)
{
    StationProfiles out;
    std::istringstream in(text);
    std::string station, part;
    bool any = false;
    const auto end = [&] {
        if (!any) return;
        if (station.empty()) out.all_ = StationSettings::fromText(part);
        else out.own_[station] = StationSettings::fromText(part);
    };
    for (std::string line; std::getline(in, line);) {
        if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
            end();
            station = line.substr(1, line.size() - 2);
            part.clear();
            any = true;
        } else {
            part += line + "\n";
        }
    }
    end();
    return out;
}

}  // namespace sim36::gui
