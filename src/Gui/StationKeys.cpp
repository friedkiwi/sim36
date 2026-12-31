#include "Gui/StationKeys.h"

#include <utility>

namespace sim36::gui {

namespace {

bool down(int key) { return (GetKeyState(key) & 0x8000) != 0; }

// Of the keys that are on the keypad too, those apart from it.
bool extended(uint16_t code) { return (code >= VK_PRIOR && code <= VK_DOWN) || code == VK_INSERT || code == VK_DELETE || code == VK_DIVIDE || code == VK_APPS; }

}  // namespace

std::optional<KeyChord> ChordReader::read(const MSG& m)
{
    const auto key = static_cast<uint16_t>(m.wParam);
    const bool isExtended = (HIWORD(m.lParam) & KF_EXTENDED) != 0;
    if (m.message == WM_KEYUP || m.message == WM_SYSKEYUP) {
        if (key != VK_CONTROL) return std::nullopt;
        const uint16_t was = std::exchange(control_, static_cast<uint16_t>(0));
        return was != 0 ? std::optional<KeyChord>(KeyChord{was}) : std::nullopt;
    }
    if (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN) return std::nullopt;
    if (key == VK_CONTROL) {
        if ((HIWORD(m.lParam) & KF_REPEAT) == 0)
            control_ = isExtended || down(VK_RCONTROL) ? KeyChord::kRightControl : KeyChord::kLeftControl;
        return std::nullopt;
    }
    control_ = 0;
    if (key == VK_SHIFT || key == VK_MENU) return std::nullopt;
    KeyChord chord{key, down(VK_SHIFT), down(VK_CONTROL), down(VK_MENU), key == VK_RETURN && isExtended};
    // Both is AltGr: a character.
    if (chord.control && chord.alt) return std::nullopt;
    return chord;
}

std::wstring chordName(const KeyChord& chord)
{
    if (chord.code == KeyChord::kLeftControl) return text(IDS_KEY_LEFT_CTRL);
    if (chord.code == KeyChord::kRightControl) return text(IDS_KEY_RIGHT_CTRL);
    std::wstring name;
    if (chord.control) name += text(IDS_KEY_CTRL);
    if (chord.alt) name += text(IDS_KEY_ALT);
    if (chord.shift) name += text(IDS_KEY_SHIFT);
    if (chord.keypad) return name + text(IDS_KEY_KEYPAD_ENTER);
    if (chord.code == VK_PAUSE) return name + text(IDS_KEY_PAUSE);   // it shares a scan code
    if (chord.code >= VK_F1 && chord.code <= VK_F24) return name + L"F" + std::to_wstring(chord.code - VK_F1 + 1);
    const UINT scan = MapVirtualKeyW(chord.code, MAPVK_VK_TO_VSC);
    wchar_t key[64] = L"";
    GetKeyNameTextW(static_cast<LONG>(scan << 16 | (extended(chord.code) ? 1U << 24 : 0U)), key, 64);
    return key[0] == L'\0' ? std::wstring() : name + key;
}

std::wstring stationKeyName(StationKey key)
{
    const int at = static_cast<int>(key), first = static_cast<int>(StationKey::Function1);
    return at < first ? text(static_cast<UINT>(IDS_STATION_KEY_FIRST + at - 1)) : text(IDS_STATION_KEY_PF, std::to_wstring(at - first + 1));
}

}  // namespace sim36::gui
