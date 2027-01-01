// The console attachment's decoder and format table.
//
// On every 5250 machine work-station address 0.0 is the CONSOLE.  It is a
// terminal, and it has to be present for the IPL to complete.  The twinax /
// work-station bus is a generic device bus; what differs is the ATTACHMENT:
// a display is attached over telnet, and the console is attached to this
// emulator's own operator interface.
//
// This is deliberately NOT a 5250 renderer.  The console is silent almost
// all of the time, and the moment it is not is the moment something has gone
// badly wrong; what is useful then is a faithful log of the operations the
// guest issued, with their positions.  So each write decodes to lines like
//
//     console: PUT 6,56 'IPL SIGN ON'
//     console: CLEAR
//
// It DOES keep the one piece of display state a terminal cannot answer a
// read without: the FORMAT TABLE built from the guest's own Start-of-Field
// orders, and the screen image the fields draw their unmodified content
// from.
//
// THE RECORD CONTRACT.  The work station data manager treats the retained
// device record three ways by the SSP command it answers: for a Read MDT
// (0x22) it rewrites each SBA order into a screen offset, so the record is
// SBA + data per modified field; for 0x32 it lays down a header and a count;
// for Read Input Fields (0x42) it copies the retained record verbatim from
// +3.  The console sign-on read is command 0x42, so the record has to arrive
// already in the positional all-fields shape: cursor(2) + AID(1) + every
// input field's data concatenated in the order selected by SOH/FCWs, with no
// SBA orders.  That is what buildInput emits.  With resequencing disabled,
// the sign-on panel's fields are returned in normal screen order.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Host/DataStream5250.h"

namespace sim36::host {

// One entry of the display's format table, built from a Start-of-Field
// order.  row/col are 1-based and name the FIRST DATA position: the cell
// after the field's leading attribute byte.
struct ConsoleField {
    int row = 0, col = 0, length = 0;
    int ffw = -1;                 // -1 when the SF carried none
    int resequenceNext = -1;      // x'80nn' FCW, or -1 for normal successor
    uint8_t attribute = 0;
    bool mdt = false;             // Modify Data Tag
    bool hasPending = false;      // typed by `put console`, not yet sent
    std::string pending;

    // An SF with no Field Format Word only changes attributes; it defines
    // no input field and never appears in an input record.
    bool isInput() const { return ffw >= 0; }
    // FFW byte 0 bit x'20': keyboard entry bypassed (a badge reader field,
    // say).  A bypass field is still an INPUT field and is still transmitted
    // by a Read Input Fields, which is why the User ID lands at offset 9 and
    // not at offset 0.
    bool bypass() const { return ffw >= 0 && ((ffw >> 8) & 0x20) != 0; }
    // Attributes x'27' x'2F' x'37' x'3F' are non-display.
    bool nonDisplay() const { return (attribute & 0x07) == 0x07; }
    bool covers(int r, int c) const;
};

// One row of a text (WP mode) screen, as the last WRITE TEXT SCREEN line
// data for that row described it (SC30-3533 15.27.4.7, table 101).  Only a
// defined row is text the operator can key into and a READ TEXT SCREEN
// can return.
struct ConsoleTextLine {
    bool defined = false;
    uint8_t f1 = 0, f2 = 0, f3 = 0;
    uint16_t page = 0;
    uint32_t lineId = 0;          // three bytes
    uint8_t leftMarginOffset = 0, indentOffset = 0, scaleLineId = 0;

    // F1 bit 1 inhibits changes to the text, bit 2 all input.
    bool inputInhibited() const { return (f1 & 0x60) != 0; }
    // F1 bit 3: the operator modified the line.
    bool modified() const { return (f1 & 0x10) != 0; }
};

class ConsoleDisplay {
public:
    static constexpr int kRows = 24, kCols = 80;

    // The block of a copy, move or delete: its PENDING DATA flag, its start
    // and the characters displaced there.  It is held while the program shows
    // something else, until its next DEFINE PENDING OPERATIONS.
    struct TextBlock {
        uint8_t operation = 0;
        int row = 0, col = 0;   // 0: no block
        std::array<uint8_t, 3> displaced{};
        bool held = false;
    };

    struct RetainedState {
        std::vector<uint8_t> screen;
        std::vector<ConsoleField> fields;
        std::vector<uint8_t> operatorError;
        int row = 1, col = 1;
        int cursorRow = 1, cursorCol = 1;
        int firstInputField = 0;
        bool icSet = false;
        int icRow = 1, icCol = 1;
        // Text (WP) mode: the DEFINE TEXT SCREEN FORMAT that entered it,
        // the home position and each row's line description.
        bool textMode = false;
        std::vector<uint8_t> textFormat;
        int textHomeRow = 1, textHomeCol = 1;
        std::vector<ConsoleTextLine> textLines;
        TextBlock textBlock;
        // The display's 27x132 mode, as the controller tracks it.
        bool wideScreen = false;
    };

    explicit ConsoleDisplay(int limit = 500, bool writeLog = true);

    int cursorRow() const { return cursorRow_; }
    int cursorCol() const { return cursorCol_; }
    // Whether decoded guest writes are echoed as `console:` lines.  A
    // TN5250-attached system console disables this presentation; the
    // retained display state is still updated for monitor commands and
    // diagnostics.
    bool writeLog() const { return writeLog_; }
    void setWriteLog(bool on) { writeLog_ = on; }
    const std::vector<std::string>& log() const { return log_; }
    int logCount() const { return static_cast<int>(log_.size()); }
    void clearLog() { log_.clear(); }
    std::vector<ConsoleField>& fields() { return fields_; }
    const std::vector<ConsoleField>& fields() const { return fields_; }

    // The message-waiting indicator in the operator information area.  It is
    // terminal state, not screen content: no data stream paints it, the
    // controller turns it on and off (work station commands 33 and 43), and
    // a change is logged as one operation line.
    bool messageWaiting() const { return messageWaiting_; }
    void setMessageWaiting(bool on);

    // A non-mutating copy for crash diagnostics.
    std::vector<uint8_t> copyScreenBytes() const { return screen_; }
    // Render the retained 24x80 image without interpreting any additional
    // 5250 orders.  Diagnostic presentation only.
    std::string renderText() const;
    // Save/Restore Screen images belong to the terminal and may be opaque.
    // Keep a decoded counterpart without rolling diagnostic logs backward.
    RetainedState captureState() const;
    void restoreState(const RetainedState& state);

    // Decode one outbound 5250 record into operation lines, and keep the
    // screen image and format table it builds.  The stream is read by the
    // shared length-aware tokenizer (DataStream5250.h): Clear Unit (and
    // Alternate), Clear Format Table, Write To Display with its CC1, Write
    // Error Code, Roll, and the WTD orders SOH, SBA, IC, MC, SF, RA, EA, TD
    // and data cells.  A Write Structured Field's fields are taken by their
    // lengths; of them the text support fields DEFINE TEXT SCREEN FORMAT and
    // WRITE TEXT SCREEN paint (WP mode), the rest paint nothing.  The bytes
    // after a read command paint nothing.
    void apply(const uint8_t* data, int offset, int length);
    void apply(const std::vector<uint8_t>& data) { apply(data.data(), 0, static_cast<int>(data.size())); }

    // A full-screen data stream that reproduces this display (in WP mode,
    // in its own terms: Clear Unit and a Write Structured Field with the
    // text format and every text line).  Otherwise: ESC Clear
    // Unit, then one Write To Display with SOH (when resequencing), SBA, SF
    // orders carrying each field's FFW/FCW/attribute/length, every cell's
    // byte (nulls stay nulls) and an Insert Cursor at the current cursor.
    // CC2 unlocks the keyboard when keyboardUnlocked.  For a newly attached
    // client or a Save Screen image.  The Write Error Code overlay is not
    // part of the image.
    std::vector<uint8_t> screenImage(bool keyboardUnlocked) const;

    // Whether the cell at (row, col) is governed by a nondisplay attribute,
    // the nearest attribute byte before it on the screen.
    bool nonDisplayAt(int row, int col) const;
    static bool isNonDisplayAttribute(uint8_t attribute);

    // Text support (SC30-3533 15.27.4, the 5250 text support data streams
    // DisplayWrite/36 writes).  DEFINE TEXT SCREEN FORMAT enters WP mode;
    // a Write To Display leaves it.
    bool textMode() const { return textMode_; }
    const std::vector<ConsoleTextLine>& textLines() const { return textLines_; }
    int textHomeRow() const { return textHomeRow_; }
    int textHomeCol() const { return textHomeCol_; }
    // Key text onto a text line in WP mode, as an operator would: the cells
    // from (row, col) take the text up to the end of the row and the line is
    // marked modified for the next READ TEXT SCREEN.  False when not in WP
    // mode, the row is not a text line, or the line inhibits input.
    bool typeText(int row, int col, const std::string& text);
    // A key on a text screen, at the cursor.
    enum class TextKey {
        Character, Return, Tab, Backtab, Backspace, Delete, Insert, Home, End, NewLine, Up, Down, Left, Right,
        Aid,   // `value` is the AID; none in the answer: the key stays here
        Function,   // `value` is the letter pressed with Cmd, one of kTextFunctions
    };
    // Bold, center, half index down, end of an attribute, next stop code,
    // page end, stop code, underline, word underline, half index up.
    static constexpr std::string_view kTextFunctions = "BCHJNPSUWY";
    // The AID the key sends or the operator error it is, or neither.
    struct TextAnswer {
        uint8_t aid = 0;
        int error = 0;
    };
    // `value` is Character's EBCDIC byte, or a control character of the text.
    TextAnswer editText(TextKey key, uint8_t value = 0);
    bool textInserting() const;
    // The cells as shown, a block being marked included.
    std::vector<uint8_t> textScreenBytes() const;

    // The controller's record of the display's screen size: true after an
    // output stream that begins with Clear Unit Alternate (27x132), false
    // after one that begins with Clear Unit (24x80).  The controller, not
    // this decoder, decides when it changes (VirtualWorkstation); the image
    // here stays 24x80 either way.  Work station command 22 converts
    // addresses with it.
    bool wideScreen() const { return wideScreen_; }
    void setWideScreen(bool wide) { wideScreen_ = wide; }

    // The record a Read MDT Fields reply has: cursor row, cursor column,
    // AID, then SBA(row, column) and the data of each modified input field,
    // the address naming the field's first data position.  This is what
    // work station command 22 (Read modified fields) reads.  A record that
    // is already in that shape (a TN5250 client's reply to Read MDT Fields)
    // is merged into the screen image and returned unchanged.  The monitor
    // console sends every input field positionally instead; that record is
    // cut into fields in format-table return order, and a field is modified
    // when its MDT is on or its content differs from the screen image.
    std::vector<uint8_t> modifiedFieldsResponse(const std::vector<uint8_t>& response);

    // Place the cursor, as `put console` does before typing.
    void setCursor(int row, int col) { cursorRow_ = row; cursorCol_ = col; }
    // The input field covering a screen position, or nullptr.
    ConsoleField* fieldAt(int row, int col);
    // The format table's input fields in the order selected by the SOH and
    // x'80nn' resequencing FCWs (screen order when resequencing is disabled).
    std::vector<ConsoleField> inputFields() const;
    // Type into the field covering (row, col), as an operator would.  The
    // value is held per field, so a session that fills User ID, Date and
    // Time transmits all three.  nullptr when no input field covers that
    // position.
    ConsoleField* typeInto(int row, int col, const std::string& text);
    // Merge a terminal Read-MDT reply into the device's screen image and
    // construct the later Read-Input-Fields result: cursor(2), AID(1), then
    // every input field contiguously, including keyboard-bypass fields and
    // honoring the format table's input-field resequencing chain.
    std::vector<uint8_t> expandModifiedInput(const std::vector<uint8_t>& response);
    // The 5250 input record the guest expects: cursor row, cursor column,
    // AID, then EVERY input field's data in format-table return order with no
    // SBA orders.  In WP mode it is instead the READ TEXT SCREEN response:
    // cursor, AID, then a D932 structured field with the home position and
    // each line the operator modified.
    std::vector<uint8_t> buildInput(uint8_t aid) const;
    // Drop the typed values and the MDTs after a record is sent, exactly as
    // a display does when it transmits.
    void clearPending();
    // The changed lines a display sent from its text screen: they stay on it,
    // and a Save Screen that follows has them.  In the answer to a Read
    // Immediate (no key) they stay marked as changed.
    void takeTextInput(const std::vector<uint8_t>& record);
    // What the operator typed, from the terminal's answer to Read Screen: an
    // input field that is different there is modified.  Not for a text screen.
    void takeTyped(const std::vector<uint8_t>& cells, int row, int col);
    // AID codes an operator can send from the monitor.
    static bool tryParseAid(const std::string& name, uint8_t& aid);

private:
    void clearScreen();
    void clearUnit();
    void advance();
    void applyCc1(uint8_t cc1);
    void homeCursor();
    void roll(uint8_t direction, uint8_t top, uint8_t bottom);
    void startField(const ds5250::Token& t);
    static int offset(int row, int col);
    void poke(int row, int col, uint8_t value) { screen_[static_cast<std::size_t>(offset(row, col))] = value; }
    void emit(const std::string& line);
    static char ebcdicChar(uint8_t b);
    static uint8_t ebcdicByte(char ch);
    std::vector<uint8_t> screenContent(const ConsoleField& f) const;
    void applyStructuredField(const uint8_t* data, int start, int end);
    void defineTextScreenFormat(const uint8_t* data, int start, int end);
    void writeTextScreen(const uint8_t* data, int start, int end);
    void paintTextLine(int row, const uint8_t* image, int length);
    void leaveTextMode();

    // ConsoleTextEditing.cpp
    struct TextMargins {
        int left = 2, right = kCols - 1;
        bool moreLeft = false, moreRight = false;   // the text goes on outside the window
        std::vector<int> stops;
    };
    struct TextRow {
        int row = 0;
        TextMargins margins;
        std::vector<uint8_t> characters;
        std::vector<int> columns;
        bool ended = false;   // the last character is the line's end

        void place();
        std::size_t textLength() const { return characters.size() - (ended ? 1 : 0); }
        std::size_t at(int col) const;
    };
    void keepTextField(const uint8_t* data, int start, int end);
    std::size_t textField(uint8_t type) const;
    uint8_t textPendingFlags() const;
    bool textBlockPending() const;
    void holdTextBlock();
    bool markingTextBlock() const { return block_.row != 0 && !block_.held && !textBlockPending(); }
    bool endsLine(uint8_t b) const;
    TextMargins textMargins(const ConsoleTextLine& line) const;
    bool onTextLine(int row) const;
    TextRow textRow(int row) const;
    bool putTextRow(TextRow& t);
    TextAnswer typeTextCharacter(uint8_t value);
    TextAnswer backspaceText();
    TextAnswer tabText(bool back);
    TextAnswer moveInText(TextKey key);
    void cursorAfterWrap(bool home);

    // ConsoleTextFunctions.cpp
    bool textSeeking() const;
    uint8_t requiredReturn() const;
    TextAnswer findInText(uint8_t value);
    TextAnswer typeTextAttribute(uint8_t value);
    TextAnswer textFunction(char letter);

    std::vector<uint8_t> textScreenImage(bool keyboardUnlocked) const;
    std::vector<uint8_t> readTextScreen(uint8_t aid) const;

    int row_ = 1, col_ = 1;
    int cursorRow_ = 1, cursorCol_ = 1;
    int firstInputField_ = 0;     // SOH byte 3; zero disables resequencing
    bool icSet_ = false;          // an IC address stands until Clear Unit / SOH
    int icRow_ = 1, icCol_ = 1;
    std::vector<uint8_t> screen_;
    std::vector<uint8_t> operatorError_;
    std::vector<ConsoleField> fields_;
    std::vector<std::string> log_;
    bool textMode_ = false;
    // The whole D934 field, then the last D933, D935 and D937 fields.
    std::vector<uint8_t> textFormat_;
    int textHomeRow_ = 1, textHomeCol_ = 1;
    std::vector<ConsoleTextLine> textLines_;
    TextBlock textBlockAtCursor(uint8_t operation) const;
    TextBlock block_;
    uint8_t textKey_ = 0;   // the character to look for, for the next answer
    // The word wrap the program was asked for: the line, and the cursor's
    // column in it, or 0 and its distance from the end of the word.
    struct Wrap {
        bool pending = false;
        uint32_t lineId = 0;
        int column = 0, back = 0;
        bool answered = false;  // it ends with the next key
        int row = 0, col = 0;   // behind the word, once the program has said where
    };
    Wrap wrap_;
    int limit_;
    bool writeLog_;
    bool messageWaiting_ = false;
    bool wideScreen_ = false;
};

}  // namespace sim36::host
