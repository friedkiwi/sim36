// A 5250 display inside this program: the terminal's side of a
// LocalTerminalSession.
//
// Records from the machine go in at `receive` and the display's own come out
// through the function given to `connect`: cursor, AID and fields for a
// read, Attn and Sys Req, and the answers to Save Screen and Read Screen.
// TwinaxScreen has the screen, the format table and the field rules;
// ConsoleDisplay has DisplayWrite/36's text screens and edits them.
//
// Threads: any thread may call anything here.  Records are sent, and
// `changed` is called, with no lock held.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Devices/TwinaxScreen.h"
#include "Host/ConsoleDisplay.h"
#include "Host/LocalTerminals.h"

namespace sim36::gui {

class DisplayTerminal {
public:
    using Record = host::WorkstationRecord;
    using Send = std::function<void(const Record&)>;
    using Key = devices::TwinaxScreen::Key;

    enum class Color : uint8_t { Green, White, Red, Turquoise, Yellow, Pink, Blue };

    // What a display attribute (x'20'-x'3F') does to the cells after it.
    struct Look {
        Color color = Color::Green;
        bool reverse = false, underline = false, separators = false, hidden = false, blink = false;
        bool operator==(const Look& o) const
        {
            return color == o.color && reverse == o.reverse && underline == o.underline && separators == o.separators &&
                   hidden == o.hidden && blink == o.blink;
        }
        bool operator!=(const Look& o) const { return !(*this == o); }
    };
    static Look look(uint8_t attribute);

    struct Cell {
        char16_t character = u' ';
        uint8_t code = 0;   // a control character of a text screen, shown by its two digits
        Look look;
    };
    struct Picture {
        int rows = 0, cols = 0;
        std::vector<Cell> cells;
        int cursor = 0;
        bool connected = false, locked = false;
        bool inhibited = true, error = false, inserting = false, messageWaiting = false;
    };

    // `changed`: there is something new to draw.  On the thread that did it.
    explicit DisplayTerminal(std::function<void()> changed);

    // ---- the machine's side
    // Put the terminal on its station, unless it is there already or the
    // station has no session.  On the session thread.
    static void attach(const std::shared_ptr<DisplayTerminal>& terminal, host::LocalTerminals& stations,
                       const std::string& station);
    // Switched on with an empty screen.
    void connect(Send send);
    void disconnect();
    bool connected() const;
    void receive(const Record& record);

    // ---- the operator's
    // Keys are ignored, for an installation that has the display.
    void setLocked(bool locked);
    void key(Key key) { operate(key, 0); }
    void aid(uint8_t code) { operate(Key::Aid, code); }
    // PF1 to PF24.
    void function(int n) { aid(devices::TwinaxScreen::functionAid(n)); }
    // False when the character is not in the station's code page.
    bool type(char32_t character);
    // The cell after the last character of the field.
    void endOfField();
    // The function a text screen (DisplayWrite/36's editor) has for Cmd and a
    // letter; T shows the text's control characters, or only the cursor's.
    // False when it is not one, or not such a screen.
    bool textFunction(char letter);
    void pointTo(int position);
    // Types into the input fields from the cursor on.  A new line goes on
    // below, in the column of the first; what falls outside is left out.  On
    // a text screen it ends the line, as Field Exit does.
    void paste(const std::u32string& text);
    // The rectangle between two cells, a line a row.
    std::u16string copy(int from, int to) const;

    Picture picture() const;
    // The alarm is to sound, once.
    bool takeAlarm();

private:
    enum class Read { Fields, ModifiedFields };

    template <typename F> void act(F&& work);
    void operate(Key key, uint8_t value);
    static uint8_t encode(char32_t character);
    void apply(const std::vector<uint8_t>& data);
    void noteRead(const std::vector<uint8_t>& data);
    void clear();
    void saveScreen();
    void readImmediate();
    void restoreScreen(const std::vector<uint8_t>& data);
    // What the screen has to send.
    void collect();
    bool typable(int position) const;

    const std::function<void()> changed_;

    mutable std::mutex gate_;
    Send send_;
    std::vector<Record> outgoing_;
    bool locked_ = false, showCodes_ = false;
    devices::TwinaxScreen screen_;
    host::ConsoleDisplay text_{1, false};
    Read read_ = Read::ModifiedFields;
    struct Saved {
        std::vector<uint8_t> body;
        host::ConsoleDisplay::RetainedState text;
    };
    static constexpr std::size_t kSaved = 16;
    std::vector<Saved> saved_;
};

}  // namespace sim36::gui
