// What a work station controller holds for one display station: the screen
// as the program sees it, the format table, and the state of the keyboard.
//
// A display station on the twinax cable knows nothing of fields: it has a
// buffer of cells, a cursor and some lights, and its keys come back as scan
// codes.  Everything else is the controller's work and is done here: the
// commands and orders of the 5250 data stream, which key means what, what a
// field accepts, when the keyboard is locked, the operator errors on the
// error line, and the record a program's read gets.  The rules are those of
// IBM SC30-3533 (5494 Functions Reference) chapters 15 and 16; the operator
// error numbers are those of GA27-3960 section 2.4.4.
//
// It does no I/O and has no lock of its own (TwinaxWorkstation has one).
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sim36::devices {

class TwinaxScreen {
public:
    static constexpr int kRows = 24, kCols = 80;
    static constexpr int kWideRows = 27, kWideCols = 132;

    // A key that ended an input operation, and what the screen held then.
    // Both records begin with the cursor's row and column, from 1, and the
    // AID.
    struct Input {
        uint8_t row = 1, col = 1, aid = 0;
        // SBA, row, column and data for each modified field.
        std::vector<uint8_t> modified;
        // Every input field at its full length.
        std::vector<uint8_t> all;
        bool hasFields() const { return modified.size() > 3; }
    };

    enum class Request { None, Attention, SystemRequest };

    TwinaxScreen() { clearUnit(false); }

    // ---- the program's side ---------------------------------------------
    void apply(const uint8_t* data, int length);
    // A read is outstanding: the next AID answers it.  Unlocks the keyboard
    // unless an AID is already waiting.
    void beginRead();
    // The read is withdrawn and the keyboard locked.
    void cancelRead();
    bool reading() const { return reading_; }
    std::optional<Input> takeInput();
    // What a Read Immediate returns: the same without a key.
    Input inputNow() const { return answer(0); }
    Request takeRequest();
    bool requestPending() const { return request_ != Request::None; }
    void setMessageWaiting(bool on) { messageWaiting_ = on; }
    // A text (word processing) screen: 24 x 80 cells painted by someone
    // else, who also has the editing keys (setTextKeys).  There is no format
    // table.
    void showText(const std::vector<uint8_t>& cells, int row, int col, bool inserting = false);
    bool text() const { return text_; }
    // Lines of text over a cleared screen, with the keyboard locked.
    void showLines(const std::vector<std::string>& lines);
    // Switched off, or the session ended.  The message-waiting light stays.
    void reset();
    // The whole state as bytes, beginning 04 12 as a terminal's save-screen
    // answer does, and back.  Restore refuses bytes that save did not make.
    std::vector<uint8_t> save() const;
    bool restore(const uint8_t* data, int length);
    // The cells, as Read Screen returns them.
    const std::vector<uint8_t>& cells() const { return cells_; }

    // ---- the keyboard ---------------------------------------------------
    // The keyboard identification the station answered; bit 80 is the
    // Enhanced keyboard, which has its own scan codes.
    void setKeyboard(uint8_t id);
    void key(uint8_t scanCode);

    // The same keys for a terminal with a key map of its own: what a key
    // means, without a scan code or shift state.
    enum class Key {
        None, Character, Aid, Attention, SystemRequest, Reset, FieldExit, FieldPlus, FieldMinus, Tab, Backtab, Backspace,
        NewLine, Home, End, Up, Down, Left, Right, Insert, Delete, EraseInput, Dup, Overrun, Undefined,
        TextFunction,
    };
    static constexpr uint8_t kAidEnter = 0xF1, kAidHelp = 0xF3, kAidRollDown = 0xF4, kAidRollUp = 0xF5, kAidPrint = 0xF6,
                             kAidRecordBackspace = 0xF8, kAidClear = 0xBD, kAidAutoEnter = 0x3F;
    // The AID of PF1 to PF24.
    static uint8_t functionAid(int n) { return static_cast<uint8_t>(n <= 12 ? 0x30 + n : 0xB0 + n - 12); }
    // What a key does on a text screen: it sends an AID, is an operator
    // error, or neither.  The function shows the screen anew itself.  Keys
    // pressed while the program answers such an AID wait for it.
    struct TextAnswer {
        uint8_t aid = 0;
        int error = 0;
    };
    using TextKeys = std::function<TextAnswer(Key key, uint8_t value)>;
    void setTextKeys(TextKeys keys) { textKeys_ = std::move(keys); }
    // `value` is Character's EBCDIC byte, Aid's AID or TextFunction's letter.
    void operate(Key key, uint8_t value = 0) { press({key, value}); }
    // Put the cursor on a cell, as the cursor keys would.
    void pointTo(int position)
    {
        if (!inhibited()) move(position);
    }

    // ---- what the station is to show -------------------------------------
    bool wide() const { return wide_; }
    int rows() const { return wide_ ? kWideRows : kRows; }
    int cols() const { return wide_ ? kWideCols : kCols; }
    int size() const { return rows() * cols(); }
    // A cell, with the error line over the screen while there is an error.
    uint8_t shown(int position) const;
    // The row the error line covers, from 0, or -1.
    int errorLine() const { return !inError() ? -1 : (errorRow_ >= 1 && errorRow_ <= rows() ? errorRow_ : rows()) - 1; }
    int cursor() const { return cursor_; }
    bool inhibited() const { return locked_ || inError(); }
    bool inserting() const { return inserting_; }
    bool inError() const { return !errorText_.empty(); }
    bool messageWaiting() const { return messageWaiting_; }
    bool takeAlarm()
    {
        const bool alarm = alarm_;
        alarm_ = false;
        return alarm;
    }

    struct Field {
        int start = 0, length = 0;
        uint16_t ffw = 0;
        int next = -1;   // x'80nn' resequencing, or -1
        bool bypass() const { return (ffw & 0x2000) != 0; }
        bool modified() const { return (ffw & kModified) != 0; }
        int shift() const { return (ffw >> 8) & 7; }
        int adjust() const { return ffw & 7; }
        bool rightAdjust() const { return adjust() == 5 || adjust() == 6; }
        bool isSigned() const { return shift() == kSigned; }
        // A signed field's last cell is its sign, unless it is the only one.
        bool signCell() const { return isSigned() && length > 1; }
        // The cells keys can reach.
        int typable() const { return signCell() ? length - 1 : length; }
        static constexpr uint16_t kModified = 0x0800;
        static constexpr int kSigned = 7;
    };
    const std::vector<Field>& fields() const { return fields_; }

private:
    struct KeyMeaning {
        Key key = Key::None;
        uint8_t value = 0;   // Character: the EBCDIC byte; Aid: the AID
    };

    // The data stream.
    void clearUnit(bool wide);
    void writeControl1(uint8_t cc1);
    void writeControl2(uint8_t cc2);
    void startField(int ffw, int next, uint8_t attribute, int length);
    void roll(uint8_t direction, int top, int bottom);
    void put(uint8_t b);
    int at(int row, int col) const;
    void lock();
    void unlock() { locked_ = false; }
    void dropAid();
    void homeCursor();
    int homePosition() const;

    // The keyboard.
    static KeyMeaning textFunctionKey(char letter);
    static KeyMeaning typewriterKey(uint8_t code, bool shift, bool lock, bool command);
    static KeyMeaning enhancedKey(uint8_t code, bool shift, bool lock, bool alt);
    bool shiftKey(uint8_t code);
    void press(const KeyMeaning& k);
    void textKey(const KeyMeaning& k);
    void type(uint8_t b);
    void fieldExit(Key how);
    void duplicate();
    void erase();
    void removeCharacter();
    void toggleInsert();
    void move(int to);
    void tab(bool back);
    void newLine();
    void backspace();
    void home();
    void aid(uint8_t code);
    Input answer(uint8_t aid) const;
    void deliver();
    void operatorError(int number);
    void clearError();
    bool mayLeave(const Field* f);

    Field* fieldAt(int position);
    Field* inputFieldAt(int position);
    const Field* nextInput(int position) const;
    void toNextInput(const Field& after);
    bool partlyFilled(const Field& f) const;
    std::vector<const Field*> inSequence() const;
    std::vector<uint8_t> content(const Field& f, bool full) const;

    std::vector<uint8_t> cells_;
    std::vector<Field> fields_;   // in screen order
    bool wide_ = false;
    int address_ = 0;             // where the next data byte goes
    int fieldEnd_ = -1;           // where an SF with no SBA before it goes
    int cursor_ = 0;
    int insertCursor_ = -1;       // the IC address, or -1
    int first_ = 0;               // SOH's first field to return, 0 for none
    int errorRow_ = 0;            // SOH's error line, 0 for the last
    uint32_t silentKeys_ = 0;     // SOH: bit n-1 set, PFn returns no data

    bool locked_ = true;
    bool reading_ = false;
    bool text_ = false;
    TextKeys textKeys_;
    bool keepsKeys_ = false;      // the AID outstanding is a text key's
    std::deque<KeyMeaning> kept_;
    uint8_t aid_ = 0;             // pressed, and not yet read
    std::optional<Input> input_;
    Request request_ = Request::None;
    std::vector<uint8_t> errorText_;
    bool inserting_ = false;
    bool exitRequired_ = false;   // the last cell is typed; a field exit key must follow
    bool adjustPending_ = false;  // a right-adjust field was typed into and not exited
    bool alarm_ = false;
    bool messageWaiting_ = false;

    uint8_t keyboard_ = 0x02;
    bool shift_ = false, shiftLock_ = false, alt_ = false, command_ = false;
};

}  // namespace sim36::devices
