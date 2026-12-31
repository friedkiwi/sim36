#include "Gui/StationDialog.h"

#include <algorithm>
#include <optional>
#include <set>

#include <commdlg.h>

#include "Gui/StationKeys.h"

namespace sim36::gui {

namespace {

constexpr int kSizes[] = {0, 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 32};   // 0: fit
constexpr int kCustom = StationSettings::kSchemes;

COLORREF colorRef(uint32_t rgb) { return RGB(rgb >> 16 & 0xFF, rgb >> 8 & 0xFF, rgb & 0xFF); }

// ---- the dialog that waits for a key ---------------------------------------------

struct KeyPrompt {
    std::wstring function;
    ChordReader reader;
    std::optional<KeyChord> chord;
};

LRESULT CALLBACK promptKey(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data)
{
    auto& prompt = *reinterpret_cast<KeyPrompt*>(data);
    switch (message) {
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        // Still down from opening this dialog.
        if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && (HIWORD(lp) & KF_REPEAT) != 0) return 0;
        const std::optional<KeyChord> chord = prompt.reader.read({window, message, wp, lp, 0, {}});
        if (chord && chord->assignable() && !chordName(*chord).empty()) {
            prompt.chord = chord;
            EndDialog(GetParent(window), IDOK);
            return 0;
        }
        // Alt+F4 and the like do what they do everywhere.
        return message == WM_SYSKEYDOWN ? DefWindowProcW(window, message, wp, lp) : 0;
    }
    case WM_CHAR:
    case WM_SYSCHAR: return 0;
    default: return DefSubclassProc(window, message, wp, lp);
    }
}

INT_PTR CALLBACK promptProc(HWND dialog, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_INITDIALOG) {
        auto* prompt = reinterpret_cast<KeyPrompt*>(lp);
        HWND field = GetDlgItem(dialog, IDC_STATION_KEY);
        SetWindowTextW(field, text(IDS_STATION_PRESS, prompt->function).c_str());
        SetWindowSubclass(field, promptKey, 1, reinterpret_cast<DWORD_PTR>(prompt));
        SetFocus(field);
        return FALSE;
    }
    if (message == WM_COMMAND && LOWORD(wp) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

// Whether a menu has the key, which a station's tab takes first.
bool shortcut(const KeyChord& chord)
{
    HACCEL table = LoadAcceleratorsW(instance(), MAKEINTRESOURCEW(IDR_ACCELERATORS));
    std::vector<ACCEL> keys(static_cast<std::size_t>(CopyAcceleratorTableW(table, nullptr, 0)));
    CopyAcceleratorTableW(table, keys.data(), static_cast<int>(keys.size()));
    return std::any_of(keys.begin(), keys.end(), [&](const ACCEL& a) {
        return (a.fVirt & FVIRTKEY) != 0 && a.key == chord.code && ((a.fVirt & FCONTROL) != 0) == chord.control &&
               ((a.fVirt & FALT) != 0) == chord.alt && ((a.fVirt & FSHIFT) != 0) == chord.shift;
    });
}

int CALLBACK addFont(const LOGFONTW* font, const TEXTMETRICW*, DWORD, LPARAM to)
{
    if ((font->lfPitchAndFamily & 3) == FIXED_PITCH && font->lfFaceName[0] != L'@')
        reinterpret_cast<std::set<std::wstring>*>(to)->insert(font->lfFaceName);
    return 1;
}

// ---- the dialog ------------------------------------------------------------------

class Dialog {
public:
    Dialog(StationProfiles profiles, const std::vector<std::pair<std::string, std::wstring>>& stations, const std::string& station)
        : profiles_(std::move(profiles)), stations_(stations), station_(station)
    {
        stations_.insert(stations_.begin(), {"", text(IDS_STATION_ALL)});
    }

    static INT_PTR CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(window, DWLP_USER, lp);
            auto* self = reinterpret_cast<Dialog*>(lp);
            self->window_ = window;
            self->create();
            return TRUE;
        }
        auto* self = reinterpret_cast<Dialog*>(GetWindowLongPtrW(window, DWLP_USER));
        return self != nullptr ? self->handle(message, wp, lp) : FALSE;
    }

    const StationProfiles& profiles() const { return profiles_; }

private:
    HWND item(int id) const { return GetDlgItem(window_, id); }
    void add(int id, const std::wstring& s) const { SendDlgItemMessageW(window_, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.c_str())); }
    int chosen(int id) const { return static_cast<int>(SendDlgItemMessageW(window_, id, CB_GETCURSEL, 0, 0)); }
    void choose(int id, int at) const { SendDlgItemMessageW(window_, id, CB_SETCURSEL, static_cast<WPARAM>(at), 0); }

    void create()
    {
        int at = 0;
        for (std::size_t i = 0; i < stations_.size(); ++i) {
            add(IDC_STATION_WHICH, stations_[i].second);
            if (stations_[i].first == station_) at = static_cast<int>(i);
        }
        choose(IDC_STATION_WHICH, at);
        station_ = stations_[static_cast<std::size_t>(at)].first;

        std::set<std::wstring> fonts;
        LOGFONTW any{};
        any.lfCharSet = DEFAULT_CHARSET;
        HDC dc = GetDC(window_);
        EnumFontFamiliesExW(dc, &any, addFont, reinterpret_cast<LPARAM>(&fonts), 0);
        ReleaseDC(window_, dc);
        for (const std::wstring& f : fonts) add(IDC_STATION_FONT, f);
        for (int size : kSizes) add(IDC_STATION_SIZE, size == 0 ? text(IDS_STATION_FIT) : text(IDS_STATION_POINTS, std::to_wstring(size)));
        for (UINT id : {IDS_STATION_BLOCK, IDS_STATION_UNDERLINE}) add(IDC_STATION_CURSOR, text(id));
        for (int i = 0; i <= kCustom; ++i) add(IDC_STATION_SCHEME, text(static_cast<UINT>(IDS_STATION_SCHEME_FIRST + i)));

        HWND list = item(IDC_STATION_KEYS);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        RECT r{};
        GetClientRect(list, &r);
        const int first = r.right * 2 / 5;
        std::wstring names[] = {text(IDS_STATION_FUNCTION), text(IDS_STATION_KEYS)};
        for (int i = 0; i < 2; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.cx = i == 0 ? first : r.right - first - GetSystemMetrics(SM_CXVSCROLL);
            c.pszText = names[i].data();
            ListView_InsertColumn(list, i, &c);
        }
        for (int k = 1; k <= kStationKeys; ++k) {
            std::wstring name = stationKeyName(static_cast<StationKey>(k));
            LVITEMW row{};
            row.mask = LVIF_TEXT;
            row.iItem = k - 1;
            row.pszText = name.data();
            ListView_InsertItem(list, &row);
        }
        ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        show();
    }

    // All of the station's settings.
    void show()
    {
        showing_ = true;
        const StationSettings& s = profiles_.of(station_);
        const std::wstring font = widen(s.font);
        LRESULT at = SendDlgItemMessageW(window_, IDC_STATION_FONT, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1),
                                         reinterpret_cast<LPARAM>(font.c_str()));
        // One that is not installed stays chosen.
        if (at == CB_ERR) at = SendDlgItemMessageW(window_, IDC_STATION_FONT, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(font.c_str()));
        choose(IDC_STATION_FONT, static_cast<int>(at));
        const int* const size = std::find(std::begin(kSizes), std::end(kSizes), s.points);
        choose(IDC_STATION_SIZE, size == std::end(kSizes) ? 0 : static_cast<int>(size - std::begin(kSizes)));
        choose(IDC_STATION_CURSOR, s.blockCursor ? 0 : 1);
        CheckDlgButton(window_, IDC_STATION_BLINK, s.blinkingCursor ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(window_, IDC_STATION_SEPARATORS, s.separators ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(window_, IDC_STATION_ALARM, s.alarm ? BST_CHECKED : BST_UNCHECKED);
        showColours();
        for (int k = 1; k <= kStationKeys; ++k) showKey(static_cast<StationKey>(k));
        showing_ = false;
    }

    void showColours() const
    {
        const StationSettings& s = profiles_.of(station_);
        int scheme = 0;
        while (scheme < kCustom && StationSettings::scheme(scheme) != s.colours) ++scheme;
        choose(IDC_STATION_SCHEME, scheme);
        for (int i = 0; i < static_cast<int>(StationSettings::kColours); ++i)
            InvalidateRect(item(IDC_STATION_COLOUR_FIRST + i), nullptr, TRUE);
    }

    void showKey(StationKey key) const
    {
        std::wstring names;
        for (const KeyChord& c : profiles_.of(station_).keys.chords(key)) names += (names.empty() ? L"" : L", ") + chordName(c);
        ListView_SetItemText(item(IDC_STATION_KEYS), static_cast<int>(key) - 1, 1, names.data());
    }

    template <typename F> void change(F&& edit)
    {
        StationSettings s = profiles_.of(station_);
        edit(s);
        profiles_.set(station_, s);
    }

    StationKey selectedKey() const
    {
        const int at = ListView_GetNextItem(item(IDC_STATION_KEYS), -1, LVNI_SELECTED);
        return static_cast<StationKey>(at + 1);
    }

    void addKey()
    {
        const StationKey key = selectedKey();
        if (key == StationKey::None) return;
        KeyPrompt prompt;
        prompt.function = stationKeyName(key);
        if (DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_STATION_KEY), window_, promptProc, reinterpret_cast<LPARAM>(&prompt)) != IDOK)
            return;
        const StationKey had = profiles_.of(station_).keys.assigned(*prompt.chord);
        if (had == key) return;
        if (had != StationKey::None && !askYesNo(window_, text(IDS_STATION_KEY_USED, stationKeyName(had)))) return;
        if (had == StationKey::None && shortcut(*prompt.chord) &&
            !askYesNo(window_, text(IDS_STATION_KEY_MENU, chordName(*prompt.chord))))
            return;
        change([&](StationSettings& s) { s.keys.assign(*prompt.chord, key); });
        showKey(key);
        if (had != StationKey::None) showKey(had);
    }

    void pickColour(int which)
    {
        static COLORREF own[16] = {};
        CHOOSECOLORW c{};
        c.lStructSize = sizeof c;
        c.hwndOwner = window_;
        c.rgbResult = colorRef(profiles_.of(station_).colours[static_cast<std::size_t>(which)]);
        c.lpCustColors = own;
        c.Flags = CC_RGBINIT | CC_FULLOPEN;
        if (!ChooseColorW(&c)) return;
        change([&](StationSettings& s) {
            s.colours[static_cast<std::size_t>(which)] =
                static_cast<uint32_t>(GetRValue(c.rgbResult)) << 16 | static_cast<uint32_t>(GetGValue(c.rgbResult)) << 8 | GetBValue(c.rgbResult);
        });
        showColours();
    }

    // A swatch, and the colour's name beside it.
    void drawColour(const DRAWITEMSTRUCT& d) const
    {
        const auto which = static_cast<std::size_t>(d.CtlID - IDC_STATION_COLOUR_FIRST);
        FillRect(d.hDC, &d.rcItem, GetSysColorBrush(COLOR_BTNFACE));
        RECT box = d.rcItem;
        InflateRect(&box, -2, -2);
        RECT name = box;
        box.right = box.left + (box.bottom - box.top) * 2;
        HBRUSH brush = CreateSolidBrush(colorRef(profiles_.of(station_).colours[which]));
        FillRect(d.hDC, &box, brush);
        DeleteObject(brush);
        FrameRect(d.hDC, &box, GetSysColorBrush(COLOR_BTNSHADOW));
        name.left = box.right + 6;
        SetBkMode(d.hDC, TRANSPARENT);
        SetTextColor(d.hDC, GetSysColor(COLOR_BTNTEXT));
        const std::wstring label = windowText(d.hwndItem);
        DrawTextW(d.hDC, label.c_str(), -1, &name, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        if ((d.itemState & ODS_FOCUS) != 0) DrawFocusRect(d.hDC, &d.rcItem);
    }

    INT_PTR handle(UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_DRAWITEM) {
            drawColour(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
            return TRUE;
        }
        if (message == WM_NOTIFY) {
            const auto* n = reinterpret_cast<const NMHDR*>(lp);
            if (n->idFrom == IDC_STATION_KEYS && n->code == NM_DBLCLK) addKey();
            return FALSE;
        }
        if (message != WM_COMMAND) return FALSE;
        const int id = LOWORD(wp), code = HIWORD(wp);
        if (id >= IDC_STATION_COLOUR_FIRST && id < IDC_STATION_COLOUR_FIRST + static_cast<int>(StationSettings::kColours)) {
            if (code == BN_CLICKED) pickColour(id - IDC_STATION_COLOUR_FIRST);
            return TRUE;
        }
        switch (id) {
        case IDOK:
        case IDCANCEL: EndDialog(window_, id); return TRUE;
        case IDC_STATION_ADD: addKey(); return TRUE;
        case IDC_STATION_CLEAR: {
            const StationKey key = selectedKey();
            if (key == StationKey::None) return TRUE;
            change([&](StationSettings& s) { s.keys.clear(key); });
            showKey(key);
            return TRUE;
        }
        case IDC_STATION_RESET:
            profiles_.reset(station_);
            show();
            return TRUE;
        default: break;
        }
        if (showing_) return TRUE;
        if (code == CBN_SELCHANGE) {
            const int at = chosen(id);
            if (at < 0) return TRUE;
            if (id == IDC_STATION_WHICH) {
                station_ = stations_[static_cast<std::size_t>(at)].first;
                show();
            } else if (id == IDC_STATION_FONT) {
                std::wstring name(static_cast<std::size_t>(SendDlgItemMessageW(window_, id, CB_GETLBTEXTLEN, static_cast<WPARAM>(at), 0)) + 1, L'\0');
                SendDlgItemMessageW(window_, id, CB_GETLBTEXT, static_cast<WPARAM>(at), reinterpret_cast<LPARAM>(name.data()));
                name.pop_back();
                change([&](StationSettings& s) { s.font = narrow(name); });
            } else if (id == IDC_STATION_SIZE) {
                change([&](StationSettings& s) { s.points = kSizes[at]; });
            } else if (id == IDC_STATION_CURSOR) {
                change([&](StationSettings& s) { s.blockCursor = at == 0; });
            } else if (id == IDC_STATION_SCHEME) {
                if (at < kCustom) change([&](StationSettings& s) { s.colours = StationSettings::scheme(at); });
                showColours();
            }
        } else if (code == BN_CLICKED) {
            const bool on = IsDlgButtonChecked(window_, id) == BST_CHECKED;
            change([&](StationSettings& s) {
                if (id == IDC_STATION_BLINK) s.blinkingCursor = on;
                else if (id == IDC_STATION_SEPARATORS) s.separators = on;
                else if (id == IDC_STATION_ALARM) s.alarm = on;
            });
        }
        return TRUE;
    }

    StationProfiles profiles_;   // a copy: Cancel drops it
    std::vector<std::pair<std::string, std::wstring>> stations_;
    std::string station_;
    HWND window_ = nullptr;
    bool showing_ = false;
};

}  // namespace

bool editStations(HWND owner, StationProfiles& profiles, const std::vector<std::pair<std::string, std::wstring>>& stations,
                  const std::string& station)
{
    Dialog dialog(profiles, stations, station);
    if (DialogBoxParamW(instance(), MAKEINTRESOURCEW(IDD_STATION), owner, Dialog::proc, reinterpret_cast<LPARAM>(&dialog)) != IDOK)
        return false;
    profiles = dialog.profiles();
    return true;
}

}  // namespace sim36::gui
