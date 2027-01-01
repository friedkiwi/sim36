#include "Host/ConsoleDisplay.h"

#include <algorithm>
#include <cctype>

#include <fmt/format.h>

#include "Host/OperatorIo.h"
#include "Storage/Ebcdic.h"

namespace sim36::host {

bool ConsoleField::covers(int r, int c) const
{
    int start = (row - 1) * ConsoleDisplay::kCols + (col - 1);
    int here = (r - 1) * ConsoleDisplay::kCols + (c - 1);
    int span = ConsoleDisplay::kRows * ConsoleDisplay::kCols;
    int delta = ((here - start) % span + span) % span;
    return delta < length;
}

ConsoleDisplay::ConsoleDisplay(int limit, bool writeLog)
    : screen_(static_cast<std::size_t>(kRows * kCols), 0x40),
      textLines_(static_cast<std::size_t>(kRows)),
      limit_(limit),
      writeLog_(writeLog)
{
    clearScreen();
}

ConsoleDisplay::RetainedState ConsoleDisplay::captureState() const
{
    RetainedState state;
    state.screen = screen_;
    state.fields = fields_;
    state.operatorError = operatorError_;
    state.row = row_;
    state.col = col_;
    state.cursorRow = cursorRow_;
    state.cursorCol = cursorCol_;
    state.firstInputField = firstInputField_;
    state.icSet = icSet_;
    state.icRow = icRow_;
    state.icCol = icCol_;
    state.textMode = textMode_;
    state.textFormat = textFormat_;
    state.textHomeRow = textHomeRow_;
    state.textHomeCol = textHomeCol_;
    state.textLines = textLines_;
    state.textBlock = block_;
    state.wideScreen = wideScreen_;
    return state;
}

void ConsoleDisplay::restoreState(const RetainedState& state)
{
    screen_ = state.screen;
    fields_ = state.fields;
    operatorError_ = state.operatorError;
    row_ = state.row;
    col_ = state.col;
    cursorRow_ = state.cursorRow;
    cursorCol_ = state.cursorCol;
    firstInputField_ = state.firstInputField;
    icSet_ = state.icSet;
    icRow_ = state.icRow;
    icCol_ = state.icCol;
    textMode_ = state.textMode;
    textFormat_ = state.textFormat;
    textHomeRow_ = state.textHomeRow;
    textHomeCol_ = state.textHomeCol;
    textLines_ = state.textLines;
    textLines_.resize(static_cast<std::size_t>(kRows));
    block_ = state.textBlock;
    wrap_ = Wrap();
    textKey_ = 0;
    wideScreen_ = state.wideScreen;
}

std::string ConsoleDisplay::renderText() const
{
    std::string text;
    for (int row = 0; row < kRows; row++) {
        for (int col = 0; col < kCols; col++)
            text += row == kRows - 1 && col < static_cast<int>(operatorError_.size())
                        ? ebcdicChar(operatorError_[static_cast<std::size_t>(col)])
                        : ebcdicChar(screen_[static_cast<std::size_t>(row * kCols + col)]);
        text += '\n';
    }
    return text;
}

// An attribute byte (x'20'..x'3F') governs every cell after it, wrapping at
// the end of the screen, up to the next attribute byte.  With bits 5-7 all
// on - x'27', x'2F', x'37', x'3F' - the cells are nondisplay: the display
// shows them as blanks (SA21-9247 attribute byte; SC30-3533 "Display
// attributes").  No other attribute hides text: underscore, reverse image,
// high intensity, blink and column separators all leave it visible.
bool ConsoleDisplay::isNonDisplayAttribute(uint8_t b) { return b >= 0x20 && b <= 0x3F && (b & 0x07) == 0x07; }

bool ConsoleDisplay::nonDisplayAt(int row, int col) const
{
    const int span = kRows * kCols;
    const int at = offset(row, col);
    for (int n = 1; n <= span; n++) {
        const uint8_t b = screen_[static_cast<std::size_t>(((at - n) % span + span) % span)];
        if (b >= 0x20 && b <= 0x3F) return isNonDisplayAttribute(b);
    }
    return false;
}

void ConsoleDisplay::clearScreen()
{
    // Clear Unit leaves every cell null, not blank (SA21-9247-06 2-9, 2-10).
    // screenContent still returns a null cell of an input field as a blank.
    std::fill(screen_.begin(), screen_.end(), 0x00);
    operatorError_.clear();
    firstInputField_ = 0;
    // The text lines were cells of the screen just cleared.
    std::fill(textLines_.begin(), textLines_.end(), ConsoleTextLine());
}

int ConsoleDisplay::offset(int row, int col)
{
    int p = (row - 1) * kCols + (col - 1);
    int span = kRows * kCols;
    return ((p % span) + span) % span;
}

void ConsoleDisplay::emit(const std::string& line)
{
    log_.push_back(line);
    while (static_cast<int>(log_.size()) > limit_) log_.erase(log_.begin());
    if (writeLog_) host::print("console: {}\n", line);
}

void ConsoleDisplay::setMessageWaiting(bool on)
{
    if (messageWaiting_ == on) return;
    messageWaiting_ = on;
    emit(on ? "MESSAGE WAITING ON" : "MESSAGE WAITING OFF");
}

void ConsoleDisplay::advance()
{
    if (++col_ > kCols) {
        col_ = 1;
        if (++row_ > kRows) row_ = 1;
    }
}

void ConsoleDisplay::clearUnit()
{
    clearScreen();
    fields_.clear();
    row_ = col_ = 1;
    // SA21-9247-06 2-9: Clear Unit puts the cursor at row 1 column 1 and
    // forgets any earlier Insert Cursor address.
    cursorRow_ = cursorCol_ = 1;
    icSet_ = false;
}

// WTD control character byte 1 (SA21-9247 WTD CC1): bits 0-2 select which
// MDT bits are reset and which input fields are nulled before the orders
// are processed.
void ConsoleDisplay::applyCc1(uint8_t cc1)
{
    bool resetNonBypassMdt = false, resetAllMdt = false, nullNonBypassMdt = false, nullNonBypass = false;
    switch (cc1 & 0xE0) {
    case 0x40: resetNonBypassMdt = true; break;
    case 0x60: resetAllMdt = true; break;
    case 0x80: nullNonBypassMdt = true; break;
    case 0xA0: resetNonBypassMdt = true; nullNonBypass = true; break;
    case 0xC0: resetNonBypassMdt = true; nullNonBypassMdt = true; break;
    case 0xE0: resetAllMdt = true; nullNonBypass = true; break;
    default: break;
    }
    for (ConsoleField& f : fields_) {
        if (!f.isInput()) continue;
        if (!f.bypass() && (nullNonBypass || (nullNonBypassMdt && f.mdt))) {
            int start = offset(f.row, f.col);
            for (int n = 0; n < f.length; n++)
                screen_[static_cast<std::size_t>((start + n) % static_cast<int>(screen_.size()))] = 0x00;
            f.pending.clear();
            f.hasPending = false;
        }
        if (resetAllMdt || (resetNonBypassMdt && !f.bypass())) f.mdt = false;
    }
}

// Where the cursor goes when a Write To Display carries no Insert Cursor:
// the address of the last IC since the unit was cleared, else the first
// position of the first non-bypass input field, else row 1 column 1
// (SA21-9247-06 2-40).
void ConsoleDisplay::homeCursor()
{
    if (icSet_) {
        cursorRow_ = icRow_;
        cursorCol_ = icCol_;
        return;
    }
    for (const ConsoleField& f : inputFields()) {
        if (f.bypass()) continue;
        int p = offset(f.row, f.col);
        cursorRow_ = p / kCols + 1;
        cursorCol_ = p % kCols + 1;
        return;
    }
    cursorRow_ = cursorCol_ = 1;
}

void ConsoleDisplay::apply(const uint8_t* data, int offset0, int length)
{
    std::string text;
    int textRow = row_, textCol = col_;
    bool sawWtd = false, wtdPlacedCursor = false;
    bool inError = false;
    std::vector<uint8_t> message;

    auto flush = [&]() {
        if (text.empty()) return;
        bool blank = true;
        for (char c : text)
            if (!std::isspace(static_cast<unsigned char>(c))) blank = false;
        // A run under a nondisplay attribute is not visible on a display,
        // so its text is not logged either: the operation and its size are.
        if (!blank && nonDisplayAt(textRow, textCol))
            emit(fmt::format("PUT {},{} (nondisplay, {} bytes)", textRow, textCol, text.size()));
        else if (!blank)
            emit(fmt::format("PUT {},{} '{}'", textRow, textCol, text));
        text.clear();
    };
    auto finishError = [&]() {
        if (!inError) return;
        inError = false;
        // A terminal saves the message row and overlays it until X-II is
        // cleared.  It is not field data and must never enter buildInput or
        // expandModifiedInput.
        operatorError_ = message;
        emit(fmt::format("operator error '{}'", storage::Ebcdic::toAscii(operatorError_.data(), operatorError_.size())));
    };
    // One cell at the current address.  Text runs are logged; a null or an
    // attribute byte still takes its cell but ends the logged run.
    auto putCell = [&](uint8_t b) {
        if (b < 0x40) {
            flush();
            poke(row_, col_, b);
            advance();
            textRow = row_;
            textCol = col_;
            return;
        }
        if (text.empty()) {
            textRow = row_;
            textCol = col_;
        }
        text += ebcdicChar(b);
        poke(row_, col_, b);
        advance();
    };

    ds5250::Tokenizer tokens(data, offset0, offset0 + length);
    ds5250::Token t;
    while (tokens.next(t)) {
        switch (t.kind) {
        case ds5250::Kind::Command: {
            flush();
            finishError();
            const uint8_t cmd = t.code;
            if (cmd == ds5250::kClearUnit || cmd == 0x4F || cmd == ds5250::kClearUnitAlternate) {
                emit("CLEAR");
                clearUnit();
            } else if (cmd == ds5250::kClearFormatTable) {
                fields_.clear();
                firstInputField_ = 0;
            } else if (cmd == ds5250::kWriteToDisplay) {
                // WRITE TO DISPLAY is a DP-mode command: it ends WP mode.
                leaveTextMode();
                sawWtd = true;
                if (t.paramLength() >= 1) applyCc1(data[t.paramStart]);
                // CC2 unlock clears X-system/inhibit, restoring the message
                // line saved by Write Error Code.
                if (t.paramLength() >= 2 && (data[t.paramStart + 1] & 0x08) != 0) operatorError_.clear();
            } else if (cmd == ds5250::kWriteErrorCode || cmd == ds5250::kWriteErrorCodeWindow) {
                inError = true;
                message.clear();
            } else if (cmd == ds5250::kRoll && t.paramLength() == 3) {
                roll(data[t.paramStart], data[t.paramStart + 1], data[t.paramStart + 2]);
            } else if (cmd == ds5250::kWriteStructuredField) {
                // Each field was taken by its own length.  The text
                // support fields paint and define the WP-mode screen; the
                // others paint nothing here.
                for (const auto& field : t.structuredFields) applyStructuredField(data, field.first, field.second);
            }
            break;
        }
        case ds5250::Kind::ErrorText:
            // Every byte of the message takes a position on the error line,
            // a null or an attribute included.
            message.push_back(t.code);
            break;
        case ds5250::Kind::InsertCursor:
            // IC carries the address it places the cursor at; it does not
            // move the buffer address.  Under Write Error Code it moves the
            // visible cursor only and is not part of the message text.
            cursorRow_ = t.row;
            cursorCol_ = t.col;
            if (!inError) {
                icSet_ = true;
                icRow_ = t.row;
                icCol_ = t.col;
                wtdPlacedCursor = true;
            }
            break;
        case ds5250::Kind::MoveCursor:
            cursorRow_ = t.row;
            cursorCol_ = t.col;
            wtdPlacedCursor = true;
            break;
        case ds5250::Kind::SetAddress:
            flush();
            row_ = t.row;
            col_ = t.col;
            textRow = row_;
            textCol = col_;
            break;
        case ds5250::Kind::Header:
            // Start of Header clears the format table before its bytes are
            // read (SA21-9247 SOH).  Header byte 3 is the one-based number of
            // the first input field to return.  Zero disables resequencing.
            // The field's x'80nn' FCW then selects its successor; absent FCWs
            // imply the next field in normal screen order.
            flush();
            fields_.clear();
            icSet_ = false;
            firstInputField_ = t.paramLength() >= 3 ? data[t.paramStart + 2] : 0;
            break;
        case ds5250::Kind::Field:
            flush();
            startField(t);
            textRow = row_;
            textCol = col_;
            break;
        case ds5250::Kind::Repeat: {
            flush();
            int from = offset(row_, col_), to = offset(t.row, t.col);
            for (int p = from;; p = (p + 1) % static_cast<int>(screen_.size())) {
                screen_[static_cast<std::size_t>(p)] = t.fill;
                if (p == to) break;
            }
            // Like any write, the repeat leaves the address on the cell
            // after the last one it wrote.
            row_ = t.row;
            col_ = t.col;
            advance();
            textRow = row_;
            textCol = col_;
            break;
        }
        case ds5250::Kind::Erase: {
            flush();
            bool all = false;
            for (int p = t.paramStart; p < t.paramEnd; p++)
                if (data[p] == 0xFF) all = true;
            int from = offset(row_, col_), to = offset(t.row, t.col);
            if (all && to >= from)
                for (int p = from; p <= to; p++) screen_[static_cast<std::size_t>(p)] = 0x00;
            int next = (to + 1) % static_cast<int>(screen_.size());
            row_ = next / kCols + 1;
            col_ = next % kCols + 1;
            textRow = row_;
            textCol = col_;
            break;
        }
        case ds5250::Kind::Transparent:
            for (int p = t.paramStart; p < t.paramEnd; p++) putCell(data[p]);
            break;
        case ds5250::Kind::Data:
            putCell(t.code);
            break;
        case ds5250::Kind::Outside:
        case ds5250::Kind::ExtendedAttribute:
        case ds5250::Kind::DisplayStructuredField:
        case ds5250::Kind::Truncated:
            break;
        }
    }
    flush();
    finishError();
    if (sawWtd && !wtdPlacedCursor) homeCursor();
}

void ConsoleDisplay::roll(uint8_t direction, uint8_t topByte, uint8_t bottomByte)
{
    // ROLL (ESC 23), 5494 Functions Reference SC30-3533 section 15.25: byte
    // 1 bit 0 is the direction (0 up, 1 down) and bits 3-7 the line count;
    // bytes 2 and 3 are the LINE NUMBERS of the top and bottom lines of the
    // area, so they count from 1.  Its parameter errors are a top line of
    // zero, a bottom line past the last display line, a top line not above
    // the bottom one, and a count larger than bottom minus top; a display
    // rejects those and changes nothing.  A count of zero changes nothing.
    // Vacated lines are not cleared and the format table and cursor are
    // untouched.
    const int top = topByte, bottom = bottomByte;
    const int count = direction & 0x1F;
    const int lines = (direction & 0x80) == 0 ? -count : count;
    if (top == 0 || bottom > kRows || top >= bottom || count > bottom - top) {
        emit(fmt::format("ROLL top={} bottom={} lines={} rejected (parameter error)", top, bottom, lines));
        return;
    }
    const int first = top - 1, last = bottom - 1;   // screen row indexes
    if (lines < 0) {   // up
        for (int row = first - lines; row <= last; row++)
            std::copy(screen_.begin() + row * kCols, screen_.begin() + (row + 1) * kCols,
                      screen_.begin() + (row + lines) * kCols);
    } else if (lines > 0) {   // down
        for (int row = last - lines; row >= first; row--)
            std::copy(screen_.begin() + row * kCols, screen_.begin() + (row + 1) * kCols,
                      screen_.begin() + (row + lines) * kCols);
    }
    emit(fmt::format("ROLL top={} bottom={} lines={}", top, bottom, lines));
}

void ConsoleDisplay::startField(const ds5250::Token& t)
{
    // 5250 Start of Field: SF, optional Field Format Word (2), optional
    // Field Control Words (2 each), attribute (1), field length (2).
    // Resequencing FCWs are retained because they determine the logical
    // order of a later input record.
    int attrRow = row_, attrCol = col_;
    poke(attrRow, attrCol, t.attribute);
    advance();

    // The two length bytes describe the field; they occupy no screen cell.
    // The field's content is whatever the guest writes next, starting at the
    // cell after the attribute, so the buffer address must NOT be advanced
    // past it here.
    ConsoleField f;
    f.row = attrRow;
    f.col = attrCol + 1;
    f.length = t.fieldLength;
    f.ffw = t.ffw;
    f.resequenceNext = t.resequenceNext;
    f.attribute = t.attribute;
    f.mdt = t.ffw >= 0 && ((t.ffw >> 8) & 0x08) != 0;
    auto same = [&](const ConsoleField& x) { return x.row == f.row && x.col == f.col; };
    const bool redefines = std::any_of(fields_.begin(), fields_.end(), same);
    fields_.erase(std::remove_if(fields_.begin(), fields_.end(), same), fields_.end());
    fields_.push_back(f);
    // The station writes the ending attribute x'20' in the cell after the
    // field's last, for input and output fields alike, but not when the
    // order redefines a field already defined at this address (SA21-9247
    // SF).  Its write address stays on the first data cell.
    if (!redefines) {
        int endField = (offset(f.row, f.col) + f.length) % static_cast<int>(screen_.size());
        screen_[static_cast<std::size_t>(endField)] = 0x20;
    }
    emit(fmt::format("FIELD {},{} length: {}{}", f.row, f.col, f.length,
                     f.isInput() ? (f.bypass() ? " input bypass" : " input") : " protected"));
}

// ---- text support (WP mode) ------------------------------------------------------------
//
// SC30-3533 15.27.4: DisplayWrite's text support data streams are 5250
// structured fields of class x'D9'.  DEFINE TEXT SCREEN FORMAT (x'34')
// enters WP mode, WRITE TEXT SCREEN (x'36') writes whole lines of the
// text screen, and READ TEXT SCREEN (x'32') reads back the lines the
// operator changed.  DEFINE PENDING OPERATIONS (x'33'), SCALE LINE (x'35')
// and SPECIAL CHARACTERS (x'37') configure the editing at the keyboard
// (ConsoleTextEditing.cpp).  The others (audit window, command keys, error
// messages, pitch table) are taken by their lengths.

void ConsoleDisplay::applyStructuredField(const uint8_t* data, int start, int end)
{
    if (end - start < 4 || data[start + 2] != 0xD9) return;
    switch (data[start + 3]) {
    case 0x34: defineTextScreenFormat(data, start, end); break;
    case 0x36: writeTextScreen(data, start, end); break;
    case 0x33:
    case 0x35:
    case 0x37: keepTextField(data, start, end); break;
    default: break;
    }
}

void ConsoleDisplay::leaveTextMode()
{
    if (!textMode_) return;
    textMode_ = false;
    holdTextBlock();
    textFormat_.clear();
    wrap_ = Wrap();
    std::fill(textLines_.begin(), textLines_.end(), ConsoleTextLine());
}

// Table 98: LL, D9 34, partition, F1, F2, then the text body description.
// F1 bit 5 (x'04') keeps the screen; otherwise it is cleared as normal.
// WP mode has no DP format table.
void ConsoleDisplay::defineTextScreenFormat(const uint8_t* data, int start, int end)
{
    const uint8_t f1 = end - start > 5 ? data[start + 5] : 0;
    holdTextBlock();
    textMode_ = true;
    textFormat_.assign(data + start, data + end);
    textHomeRow_ = textHomeCol_ = 1;
    fields_.clear();
    firstInputField_ = 0;
    icSet_ = false;
    if ((f1 & 0x04) == 0) {
        clearScreen();
        row_ = col_ = 1;
        cursorRow_ = cursorCol_ = 1;
        emit("CLEAR");
    }
    emit("TEXT FORMAT (WP mode)");
}

// Table 100: LL, D9 36, partition, F1, F2, F3, the home position (row and
// column, two bytes each) when LL reaches it, then line data (table 101).
// Each line: its length (two bytes when the format said the screen data
// has extended attributes, F2 bit 1, else one; it counts itself), F1, F2,
// the row (two bytes), F3, page number (2), line id (3), left margin
// offset, indent offset, scale line id, then the line image from column
// 1.  F1 bit 0 nulls the row first.  The cursor goes to the home position,
// given here or before: DisplayWrite/36 relies on it whatever F3 bit 1 says.
void ConsoleDisplay::writeTextScreen(const uint8_t* data, int start, int end)
{
    constexpr int kHeader = 8, kHome = 4, kLineFields = 13;
    if (end - start < kHeader) return;
    int p = start + kHeader;
    bool home = false;
    if (end - start >= kHeader + kHome) {
        const int homeRow = (data[p] << 8) | data[p + 1];
        const int homeCol = (data[p + 2] << 8) | data[p + 3];
        if (homeRow >= 1 && homeRow <= kRows && homeCol >= 1 && homeCol <= kCols) {
            textHomeRow_ = homeRow;
            textHomeCol_ = homeCol;
            home = true;
        }
        p += kHome;
    }
    const bool twoByteLength = textFormat_.size() > 6 && (textFormat_[6] & 0x40) != 0;
    const int lengthBytes = twoByteLength ? 2 : 1;
    while (p + lengthBytes <= end) {
        const int length = twoByteLength ? (data[p] << 8) | data[p + 1] : data[p];
        if (length < lengthBytes + kLineFields || p + length > end) break;
        const int h = p + lengthBytes;
        const int row = (data[h + 2] << 8) | data[h + 3];
        if (row >= 1 && row <= kRows) {
            ConsoleTextLine line;
            line.defined = true;
            line.f1 = data[h];
            line.f2 = data[h + 1];
            line.f3 = data[h + 4];
            line.page = static_cast<uint16_t>((data[h + 5] << 8) | data[h + 6]);
            line.lineId = (static_cast<uint32_t>(data[h + 7]) << 16) | (data[h + 8] << 8) | data[h + 9];
            line.leftMarginOffset = data[h + 10];
            line.indentOffset = data[h + 11];
            line.scaleLineId = data[h + 12];
            if ((line.f1 & 0x80) != 0)
                std::fill(screen_.begin() + (row - 1) * kCols, screen_.begin() + row * kCols, static_cast<uint8_t>(0x00));
            paintTextLine(row, data + h + kLineFields, length - lengthBytes - kLineFields);
            textLines_[static_cast<std::size_t>(row - 1)] = line;
        }
        p += length;
    }
    cursorRow_ = textHomeRow_;
    cursorCol_ = textHomeCol_;
    cursorAfterWrap(home);
}

// A line image takes one cell per byte from column 1; what reaches past
// the screen width is not shown.  Runs are logged as a WTD's are.
void ConsoleDisplay::paintTextLine(int row, const uint8_t* image, int length)
{
    std::string text;
    int textCol = 1;
    auto flush = [&]() {
        bool blank = std::all_of(text.begin(), text.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
        if (!blank) {
            if (nonDisplayAt(row, textCol))
                emit(fmt::format("PUT {},{} (nondisplay, {} bytes)", row, textCol, text.size()));
            else
                emit(fmt::format("PUT {},{} '{}'", row, textCol, text));
        }
        text.clear();
    };
    const int cells = std::min(length, static_cast<int>(kCols));
    for (int n = 0; n < cells; n++) {
        const uint8_t b = image[n];
        poke(row, n + 1, b);
        if (b < 0x40) {
            flush();
            textCol = n + 2;
            continue;
        }
        if (text.empty()) textCol = n + 1;
        text += ebcdicChar(b);
    }
    flush();
}

bool ConsoleDisplay::typeText(int row, int col, const std::string& text)
{
    if (!textMode_ || row < 1 || row > kRows || col < 1 || col > kCols) return false;
    ConsoleTextLine& line = textLines_[static_cast<std::size_t>(row - 1)];
    if (!line.defined || line.inputInhibited()) return false;
    int c = col;
    for (char ch : text) {
        if (c > kCols) break;
        poke(row, c++, ebcdicByte(ch));
    }
    // F1 bit 3: this line was modified by the operator; bit 4: so was the
    // text body.
    line.f1 = static_cast<uint8_t>(line.f1 | 0x18);
    setCursor(row, std::min(c, static_cast<int>(kCols)));
    return true;
}

// Table 95/96: cursor row and column, the AID, then a D932 structured
// field: LL (the whole field), D9 32, partition 00, F1 B'11010000' (a
// structured field in 5250 line format, pending data follows), two null flag
// bytes, the home position and each modified line: its length (counting
// itself), F1 and F2, the row, F3, page number, line id, left margin
// offset, indent offset, scale line id and the row's cells.
//
// The pending data is a D938 field of its own, 16 bytes: F1 has insert mode
// (bit 0) and an operation the program has begun (bit 1), byte 14 the
// character to look for.  Without it DisplayWrite/36 takes what is left in
// its buffer.
std::vector<uint8_t> ConsoleDisplay::readTextScreen(uint8_t aid) const
{
    std::vector<uint8_t> field = {0x00, 0x00, 0xD9, 0x32, 0x00, 0xD0, 0x00, 0x00,
                                  0x00, static_cast<uint8_t>(textHomeRow_), 0x00, static_cast<uint8_t>(textHomeCol_)};
    const bool twoByteLength = textFormat_.size() > 6 && (textFormat_[6] & 0x40) != 0;
    for (int row = 1; row <= kRows; row++) {
        const ConsoleTextLine& line = textLines_[static_cast<std::size_t>(row - 1)];
        if (!line.defined || !line.modified()) continue;
        const int length = (twoByteLength ? 2 : 1) + 13 + kCols;
        if (twoByteLength) field.push_back(static_cast<uint8_t>(length >> 8));
        field.push_back(static_cast<uint8_t>(length & 0xFF));
        field.insert(field.end(), {line.f1, line.f2, static_cast<uint8_t>(row >> 8), static_cast<uint8_t>(row & 0xFF),
                                   line.f3, static_cast<uint8_t>(line.page >> 8), static_cast<uint8_t>(line.page & 0xFF),
                                   static_cast<uint8_t>(line.lineId >> 16), static_cast<uint8_t>((line.lineId >> 8) & 0xFF),
                                   static_cast<uint8_t>(line.lineId & 0xFF), line.leftMarginOffset, line.indentOffset,
                                   line.scaleLineId});
        field.insert(field.end(), screen_.begin() + (row - 1) * kCols, screen_.begin() + row * kCols);
    }
    field[0] = static_cast<uint8_t>(field.size() >> 8);
    field[1] = static_cast<uint8_t>(field.size() & 0xFF);
    std::vector<uint8_t> bytes = {static_cast<uint8_t>(cursorRow_), static_cast<uint8_t>(cursorCol_), aid};
    bytes.insert(bytes.end(), field.begin(), field.end());
    std::vector<uint8_t> pending(16, 0x00);
    pending[1] = static_cast<uint8_t>(pending.size());
    pending[2] = 0xD9;
    pending[3] = 0x38;
    pending[5] = static_cast<uint8_t>(textPendingFlags() & 0xC0);
    // Bytes 10 to 13: where a block starts, and 7 to 9 what is there.
    // Without a start the program takes the rest of the document.
    TextBlock block = block_.held ? TextBlock() : block_;
    if (block.row == 0 && (aid == 0xE8 || aid == 0x32 || aid == 0x33 || textBlockPending()))
        block = textBlockAtCursor(aid == 0xE8 ? 0x08 : block.operation);
    if (block.operation == 0 && aid == 0x31) pending[5] |= 0x40;
    pending[5] = static_cast<uint8_t>(pending[5] | block.operation);
    std::copy(block.displaced.begin(), block.displaced.end(), pending.begin() + 7);
    pending[11] = static_cast<uint8_t>(block.row);
    pending[13] = static_cast<uint8_t>(block.col);
    pending[14] = textKey_;
    bytes.insert(bytes.end(), pending.begin(), pending.end());
    return bytes;
}

// A WP-mode screen reproduced in its own terms: Clear Unit, then one Write
// Structured Field carrying the DEFINE TEXT SCREEN FORMAT that entered the
// mode (told not to clear again), the fields that configure the editing and
// a WRITE TEXT SCREEN of every text line as it now stands, each nulled first.
// The keyboard reset (F3 bit 4) follows keyboardUnlocked; the home position
// is the cursor's, because that is where the display puts it.
std::vector<uint8_t> ConsoleDisplay::textScreenImage(bool keyboardUnlocked) const
{
    std::vector<uint8_t> s = {ds5250::kEsc, ds5250::kClearUnit, ds5250::kEsc, ds5250::kWriteStructuredField};
    std::vector<uint8_t> format = textFormat_;
    if (format.size() > 5) format[5] = static_cast<uint8_t>(format[5] | 0x04);
    // A pending block's start goes with it, though the program need not have
    // repeated it.
    if (const std::size_t p = textField(0x33); textBlockPending() && block_.row != 0 && !block_.held) {
        std::vector<uint8_t> pending = {0x00, 0x0E, 0xD9, 0x33, format[p + 4], format[p + 5], format[p + 6]};
        pending.insert(pending.end(), block_.displaced.begin(), block_.displaced.end());
        pending.insert(pending.end(), {0x00, static_cast<uint8_t>(block_.row), 0x00, static_cast<uint8_t>(block_.col)});
        const auto at = format.begin() + static_cast<std::ptrdiff_t>(p);
        const auto length = static_cast<std::ptrdiff_t>(format[p] << 8 | format[p + 1]);
        format.insert(format.erase(at, at + length), pending.begin(), pending.end());
    }
    s.insert(s.end(), format.begin(), format.end());
    const bool twoByteLength = textFormat_.size() > 6 && (textFormat_[6] & 0x40) != 0;
    std::vector<uint8_t> write = {0x00, 0x00, 0xD9, 0x36, 0x00, 0x80, 0x20,
                                  static_cast<uint8_t>(keyboardUnlocked ? 0x08 : 0x00),
                                  0x00, static_cast<uint8_t>(cursorRow_), 0x00, static_cast<uint8_t>(cursorCol_)};
    for (int row = 1; row <= kRows; row++) {
        const ConsoleTextLine& line = textLines_[static_cast<std::size_t>(row - 1)];
        if (!line.defined) continue;
        const int length = (twoByteLength ? 2 : 1) + 13 + kCols;
        if (twoByteLength) write.push_back(static_cast<uint8_t>(length >> 8));
        write.push_back(static_cast<uint8_t>(length & 0xFF));
        write.insert(write.end(), {static_cast<uint8_t>(line.f1 | 0x80), line.f2, static_cast<uint8_t>(row >> 8),
                                   static_cast<uint8_t>(row & 0xFF), line.f3, static_cast<uint8_t>(line.page >> 8),
                                   static_cast<uint8_t>(line.page & 0xFF), static_cast<uint8_t>(line.lineId >> 16),
                                   static_cast<uint8_t>((line.lineId >> 8) & 0xFF), static_cast<uint8_t>(line.lineId & 0xFF),
                                   line.leftMarginOffset, line.indentOffset, line.scaleLineId});
        write.insert(write.end(), screen_.begin() + (row - 1) * kCols, screen_.begin() + row * kCols);
    }
    write[0] = static_cast<uint8_t>(write.size() >> 8);
    write[1] = static_cast<uint8_t>(write.size() & 0xFF);
    s.insert(s.end(), write.begin(), write.end());
    return s;
}

std::vector<uint8_t> ConsoleDisplay::screenImage(bool keyboardUnlocked) const
{
    if (textMode_) return textScreenImage(keyboardUnlocked);
    std::vector<uint8_t> s = {ds5250::kEsc, ds5250::kClearUnit, ds5250::kEsc, ds5250::kWriteToDisplay, 0x00, 0x00};
    if (firstInputField_ != 0) {
        s.insert(s.end(), {ds5250::kStartOfHeader, 0x03, 0x00, 0x00, static_cast<uint8_t>(firstInputField_)});
    }
    const int span = kRows * kCols;
    // Fields by the offset of their attribute cell.
    std::vector<const ConsoleField*> byAttr(static_cast<std::size_t>(span), nullptr);
    for (const ConsoleField& f : fields_) {
        int attr = (offset(f.row, f.col) - 1 + span) % span;
        byAttr[static_cast<std::size_t>(attr)] = &f;
    }
    auto sba = [&](int p) {
        s.insert(s.end(), {ds5250::kSetBufferAddress, static_cast<uint8_t>(p / kCols + 1), static_cast<uint8_t>(p % kCols + 1)});
    };
    // A cell holding an order byte cannot be written as data; a Repeat to
    // Address that ends on the current address writes exactly that cell.
    auto cell = [&](int p, uint8_t b) {
        if (ds5250::isOrder(b))
            s.insert(s.end(), {ds5250::kRepeatToAddress, static_cast<uint8_t>(p / kCols + 1),
                               static_cast<uint8_t>(p % kCols + 1), b});
        else
            s.push_back(b);
    };
    // The format table first, each field addressed by its own SBA and
    // carrying no data, as the guest builds its panels.  A stream that runs
    // the screen's text straight through each SF depends on how a station
    // advances the write address over data that follows a field, and a 3477
    // (em34xx's firmware) does not advance it the way the decoder here does:
    // every later field landed packed after the one before it.
    for (int p = 0; p < span; p++) {
        const ConsoleField* f = byAttr[static_cast<std::size_t>(p)];
        if (f == nullptr) continue;
        sba(p);
        s.push_back(ds5250::kStartOfField);
        if (f->ffw >= 0) {
            int ffw = (f->ffw & ~0x0800) | (f->mdt ? 0x0800 : 0);
            s.push_back(static_cast<uint8_t>(ffw >> 8));
            s.push_back(static_cast<uint8_t>(ffw & 0xFF));
        }
        if (f->resequenceNext >= 0) {
            s.push_back(0x80);
            s.push_back(static_cast<uint8_t>(f->resequenceNext));
        }
        s.push_back(f->attribute);
        s.push_back(static_cast<uint8_t>(f->length >> 8));
        s.push_back(static_cast<uint8_t>(f->length & 0xFF));
    }
    // Then the content: every run of non-null cells, each behind its own SBA.
    // Clear Unit already left every other cell null, and a field's attribute
    // cell belongs to its SF.
    for (int p = 0; p < span;) {
        const bool skip = byAttr[static_cast<std::size_t>(p)] != nullptr || screen_[static_cast<std::size_t>(p)] == 0x00;
        if (skip) {
            p++;
            continue;
        }
        sba(p);
        while (p < span && byAttr[static_cast<std::size_t>(p)] == nullptr && screen_[static_cast<std::size_t>(p)] != 0x00) {
            cell(p, screen_[static_cast<std::size_t>(p)]);
            p++;
        }
    }
    // Replay what was built and patch every cell it does not reproduce: an
    // attribute cell overwritten after its SF, or an ending attribute that
    // wrapped onto a cell already written.
    ConsoleDisplay check(0, false);
    check.apply(s);
    for (int p = 0; p < span; p++) {
        uint8_t want = screen_[static_cast<std::size_t>(p)];
        if (check.screen_[static_cast<std::size_t>(p)] == want) continue;
        sba(p);
        s.insert(s.end(), {ds5250::kRepeatToAddress, static_cast<uint8_t>(p / kCols + 1),
                           static_cast<uint8_t>(p % kCols + 1), want});
    }
    int row = std::min(std::max(cursorRow_, 1), kRows), col = std::min(std::max(cursorCol_, 1), kCols);
    s.insert(s.end(), {ds5250::kInsertCursor, static_cast<uint8_t>(row), static_cast<uint8_t>(col)});
    // CC2 x'08' unlocks the keyboard when the WTD completes.
    if (keyboardUnlocked) s[5] = 0x08;
    return s;
}

// One EBCDIC byte as a printable character, using the same code page table
// the VTOC reader uses.
char ConsoleDisplay::ebcdicChar(uint8_t b)
{
    std::string s = storage::Ebcdic::toAscii(&b, 1);
    char ch = s.empty() ? ' ' : s[0];
    return ch < ' ' || ch > '~' ? ' ' : ch;
}

uint8_t ConsoleDisplay::ebcdicByte(char ch)
{
    std::vector<uint8_t> b = storage::Ebcdic::fromAscii(std::string(1, ch));
    return b.empty() ? static_cast<uint8_t>(0x40) : b[0];
}

ConsoleField* ConsoleDisplay::fieldAt(int row, int col)
{
    for (ConsoleField& f : fields_)
        if (f.isInput() && f.covers(row, col)) return &f;
    return nullptr;
}

std::vector<ConsoleField> ConsoleDisplay::inputFields() const
{
    std::vector<ConsoleField> list;
    for (const ConsoleField& f : fields_)
        if (f.isInput()) list.push_back(f);
    std::stable_sort(list.begin(), list.end(),
                     [](const ConsoleField& x, const ConsoleField& y) { return offset(x.row, x.col) < offset(y.row, y.col); });
    if (firstInputField_ == 0) return list;

    // SA21-9247 defines field numbers by normal screen order.  Resequencing
    // starts at SOH byte 3 and follows x'80nn'; a missing FCW means the next
    // normal field and x'80FF' terminates the chain.  Bound the traversal so
    // a malformed closed loop cannot hang the emulator.
    std::vector<ConsoleField> ordered;
    std::vector<bool> seen(list.size(), false);
    int number = firstInputField_;
    while (number >= 1 && number <= static_cast<int>(list.size()) && ordered.size() < list.size()) {
        std::size_t index = static_cast<std::size_t>(number - 1);
        if (seen[index]) break;
        seen[index] = true;
        ordered.push_back(list[index]);
        int next = list[index].resequenceNext;
        if (next == 0xFF) break;
        number = next >= 0 ? next : number + 1;
    }
    return ordered;
}

ConsoleField* ConsoleDisplay::typeInto(int row, int col, const std::string& text)
{
    ConsoleField* f = fieldAt(row, col);
    if (f == nullptr) return nullptr;
    f->pending = text;
    f->hasPending = true;
    f->mdt = true;
    // A display echoes keystrokes into its own buffer as they are typed, so
    // the value survives the transmission and answers the NEXT read too,
    // which is what `Press Enter to continue` depends on.
    int start = offset(f->row, f->col);
    for (int n = 0; n < f->length; n++)
        screen_[static_cast<std::size_t>((start + n) % static_cast<int>(screen_.size()))] =
            n < static_cast<int>(f->pending.size()) ? ebcdicByte(f->pending[static_cast<std::size_t>(n)])
                                                    : static_cast<uint8_t>(0x40);
    setCursor(row, col);
    return f;
}

// The bytes a field currently holds on the screen.
std::vector<uint8_t> ConsoleDisplay::screenContent(const ConsoleField& f) const
{
    std::vector<uint8_t> bytes(static_cast<std::size_t>(std::max(0, f.length)));
    int start = offset(f.row, f.col);
    for (int n = 0; n < f.length; n++) {
        uint8_t value = screen_[static_cast<std::size_t>((start + n) % static_cast<int>(screen_.size()))];
        // A null is an unwritten display cell.  A 5250 controller returns
        // it to the application as an EBCDIC blank when it materializes a
        // fixed-width input field.  Keeping the raw null is observable when
        // a client omits an unchanged field from a Read-MDT response:
        // CATALOG's blank output-file field then becomes an invalid utility
        // control-statement character (SYS-4109).
        bytes[static_cast<std::size_t>(n)] = value == 0 ? static_cast<uint8_t>(0x40) : value;
    }
    return bytes;
}

std::vector<uint8_t> ConsoleDisplay::expandModifiedInput(const std::vector<uint8_t>& response)
{
    if (response.size() < 3) return response;
    bool sawSba = false;
    std::size_t i = 3;
    while (i + 2 < response.size() && response[i] == 0x11) {
        sawSba = true;
        int row = response[i + 1], col = response[i + 2];
        i += 3;
        ConsoleField* f = fieldAt(row, col);
        // A real Read-MDT reply can name an unchanged/bypass field with SBA
        // and ZERO following data bytes; the next byte is another SBA.  The
        // SBA orders delimit what the client actually supplied.  A wholly
        // omitted field retains its display content; a nonempty field's
        // suppressed tail is blank-padded below.
        std::size_t next = i;
        while (next < response.size() && response[next] != 0x11) next++;
        if (f != nullptr) {
            int take = std::min(f->length, static_cast<int>(next - i));
            int start = offset(f->row, f->col);
            for (int n = 0; n < take; n++)
                screen_[static_cast<std::size_t>((start + n) % static_cast<int>(screen_.size()))] =
                    response[i + static_cast<std::size_t>(n)] == 0 ? static_cast<uint8_t>(0x40)
                                                                  : response[i + static_cast<std::size_t>(n)];
            // A zero-length bypass SBA names an unchanged badge/profile
            // field and retains its value.  A zero-length ordinary input
            // field is different: the terminal returned an empty modified
            // field, so Read Input Fields materializes its full width as
            // blanks.  FSEDIT's 50-byte option field is the concrete case.
            if (take == 0 && !f->bypass())
                for (int n = 0; n < f->length; n++)
                    screen_[static_cast<std::size_t>((start + n) % static_cast<int>(screen_.size()))] = 0x40;
            // TN5250 clients suppress the trailing null/blank cells of a
            // modified field.  Once at least one byte was returned, the
            // unsent tail is the field's blank padding, not the null-filled
            // panel image that happened to precede the edit.  HISTORY's
            // eight-byte SYSTEM field is the concrete case: the wire record
            // carries six characters, and passing through the two retained
            // nulls produces SYS-4109 in the utility parser.  Clients that
            // do return those null cells are normalized to blanks above for
            // the same reason: a null is an empty display cell, not a valid
            // utility-control-statement character.
            //
            // Keep a zero-length bypass SBA unchanged.  Real clients name
            // unmodified bypass fields that way, and their existing content
            // must survive (the case covered above).
            if (take > 0)
                for (int n = take; n < f->length; n++)
                    screen_[static_cast<std::size_t>((start + n) % static_cast<int>(screen_.size()))] = 0x40;
        }
        i = next;
    }
    if (!sawSba) {
        // A Read-MDT answer with no newly modified fields is exactly
        // cursor+AID.  Command 42 still returns EVERY input field from the
        // retained format/screen state; zero wire field bytes does not mean
        // a zero-length input area.  Monitor console input is already in
        // the expanded positional shape, so only the three-byte wire form
        // needs expansion here.
        if (response.size() != 3) return response;
        std::vector<uint8_t> retained = {response[0], response[1], response[2]};
        for (const ConsoleField& f : inputFields()) {
            std::vector<uint8_t> c = screenContent(f);
            retained.insert(retained.end(), c.begin(), c.end());
        }
        return retained;
    }

    std::vector<uint8_t> result = {response[0], response[1], response[2]};
    for (const ConsoleField& f : inputFields()) {
        std::vector<uint8_t> c = screenContent(f);
        result.insert(result.end(), c.begin(), c.end());
    }
    return result;
}

std::vector<uint8_t> ConsoleDisplay::modifiedFieldsResponse(const std::vector<uint8_t>& response)
{
    if (response.size() <= 3) return response;
    if (response[3] == ds5250::kSetBufferAddress) {
        // Already SBA + data per modified field: keep the image current, as
        // a Read Input Fields would, and hand the record on unchanged.
        (void)expandModifiedInput(response);
        return response;
    }
    std::vector<uint8_t> result = {response[0], response[1], response[2]};
    std::size_t at = 3;
    for (const ConsoleField& f : inputFields()) {
        if (at >= response.size()) break;
        const std::size_t take = std::min(static_cast<std::size_t>(std::max(0, f.length)), response.size() - at);
        std::vector<uint8_t> sent(response.begin() + static_cast<std::ptrdiff_t>(at),
                                  response.begin() + static_cast<std::ptrdiff_t>(at + take));
        at += take;
        std::vector<uint8_t> shown = screenContent(f);
        shown.resize(take);
        if (!f.mdt && sent == shown) continue;
        result.push_back(ds5250::kSetBufferAddress);
        result.push_back(static_cast<uint8_t>(f.row));
        result.push_back(static_cast<uint8_t>(f.col));
        result.insert(result.end(), sent.begin(), sent.end());
    }
    return result;
}

std::vector<uint8_t> ConsoleDisplay::buildInput(uint8_t aid) const
{
    if (textMode_) return readTextScreen(aid);
    std::vector<uint8_t> bytes = {static_cast<uint8_t>(cursorRow_), static_cast<uint8_t>(cursorCol_), aid};
    for (const ConsoleField& f : inputFields()) {
        std::vector<uint8_t> c = screenContent(f);
        bytes.insert(bytes.end(), c.begin(), c.end());
    }
    return bytes;
}

// F1 of a line the operator changed.  The controller clears both bits when
// it has sent the line.
namespace {
constexpr uint8_t kLineChanged = 0x18;
}

void ConsoleDisplay::clearPending()
{
    // A READ TEXT SCREEN has carried the modified lines.
    textKey_ = 0;
    for (ConsoleTextLine& line : textLines_) line.f1 = static_cast<uint8_t>(line.f1 & ~kLineChanged);
    for (ConsoleField& f : fields_) {
        f.pending.clear();
        f.hasPending = false;
        f.mdt = false;
    }
}

void ConsoleDisplay::takeTextInput(const std::vector<uint8_t>& record)
{
    // A Read Immediate has the cursor of now, on any screen.
    if (record.size() >= 3 && record[2] == 0) setCursor(record[0], record[1]);
    constexpr std::size_t kField = 3, kLines = kField + 12, kLineFields = 13;
    if (!textMode_ || record.size() < kLines || record[kField + 2] != 0xD9 || record[kField + 3] != 0x32) return;
    const std::size_t end = std::min(record.size(), kField + static_cast<std::size_t>(record[kField] << 8 | record[kField + 1]));
    const std::size_t lengthBytes = textFormat_.size() > 6 && (textFormat_[6] & 0x40) != 0 ? 2 : 1;
    std::size_t p = kLines;
    while (p + lengthBytes <= end) {
        const std::size_t length = lengthBytes == 2 ? static_cast<std::size_t>(record[p] << 8 | record[p + 1]) : record[p];
        if (length < lengthBytes + kLineFields || p + length > end) break;
        const std::size_t h = p + lengthBytes;
        const int row = record[h + 2] << 8 | record[h + 3];
        const std::size_t cells = std::min(length - lengthBytes - kLineFields, static_cast<std::size_t>(kCols));
        if (row >= 1 && row <= kRows && textLines_[static_cast<std::size_t>(row - 1)].defined) {
            // Read Immediate: the program does not have them yet.
            if (record[2] == 0) textLines_[static_cast<std::size_t>(row - 1)].f1 |= record[h] & kLineChanged;
            for (std::size_t n = 0; n < static_cast<std::size_t>(kCols); ++n)
                poke(row, static_cast<int>(n) + 1, n < cells ? record[h + kLineFields + n] : static_cast<uint8_t>(0x00));
        }
        p += length;
    }
    if (record[2] != 0) clearPending();
}

void ConsoleDisplay::takeTyped(const std::vector<uint8_t>& cells, int row, int col)
{
    if (textMode_ || cells.size() != screen_.size()) return;
    const auto shown = [](uint8_t b) { return b == 0x00 ? static_cast<uint8_t>(0x40) : b; };
    for (ConsoleField& f : fields_) {
        if (!f.isInput() || f.bypass()) continue;
        for (int n = 0; n < f.length; n++) {
            const std::size_t at = static_cast<std::size_t>(offset(f.row, f.col) + n) % screen_.size();
            if (shown(cells[at]) == shown(screen_[at])) continue;
            screen_[at] = cells[at];
            f.mdt = true;
        }
    }
    setCursor(row, col);
}

bool ConsoleDisplay::tryParseAid(const std::string& name, uint8_t& aid)
{
    aid = 0;
    if (name.empty()) return false;
    std::string n;
    for (char c : name) n += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    while (!n.empty() && std::isspace(static_cast<unsigned char>(n.front()))) n.erase(n.begin());
    while (!n.empty() && std::isspace(static_cast<unsigned char>(n.back()))) n.pop_back();
    if (n == "ENTER") { aid = 0xF1; return true; }
    if (n == "CLEAR") { aid = 0xBD; return true; }
    if (n == "HELP") { aid = 0xF3; return true; }
    if (n == "ROLLUP") { aid = 0xF5; return true; }
    if (n == "ROLLDOWN") { aid = 0xF4; return true; }
    if (n.rfind("PF", 0) == 0 || n.rfind("F", 0) == 0) {
        std::string digits = n;
        while (!digits.empty() && (digits[0] == 'P' || digits[0] == 'F')) digits.erase(digits.begin());
        bool numeric = !digits.empty();
        for (char c : digits)
            if (!std::isdigit(static_cast<unsigned char>(c))) numeric = false;
        if (numeric) {
            int k = std::stoi(digits);
            if (k >= 1 && k <= 24) {
                // PF1-12 are 0x31-0x3C, PF13-24 are 0xB1-0xBC.
                aid = k <= 12 ? static_cast<uint8_t>(0x30 + k) : static_cast<uint8_t>(0xB0 + (k - 12));
                return true;
            }
        }
    }
    return false;
}

}  // namespace sim36::host
