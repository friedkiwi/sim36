// Editing a text (WP mode) screen: what a 5494 does at the keyboard between
// two answers to READ TEXT SCREEN.
//
// Typing, deleting and moving within the lines shown is the controller's
// work.  Splitting a line, wrapping its last word, scrolling and Delete are
// the program's: the key sends the changed lines with an AID of its own.
#include <algorithm>
#include <utility>

#include "Host/ConsoleDisplay.h"

namespace sim36::host {

namespace {

// Control characters of a line image.
constexpr uint8_t kRequiredTab = 0x02, kLineEnd = 0x03, kTab = 0x05, kIndentTab = 0x08, kPageEnd = 0x0C,
                  kCarrierReturn = 0x0D, kRequiredReturn = 0x1F;
constexpr uint8_t kBlank = 0x40, kNormal = 0x20, kReverse = 0x21;

constexpr uint8_t kAidEnter = 0xF1, kAidWrap = 0xD7, kAidLeft = 0xD9, kAidRight = 0xDA, kAidDown = 0xDB, kAidUp = 0xDC,
                  kAidDelete = 0xE8, kAidFind = 0xEB, kAidSplit = 0xEE, kAidReturn = 0xEF, kAidMove = 0x32, kAidCopy = 0x33, kAidCancel = 0x38;

// PENDING DATA, F1.
constexpr uint8_t kMoving = 0x02, kCopying = 0x04, kDeleting = 0x08;

// DEFINE PENDING OPERATIONS, F1.
constexpr uint8_t kInsertMode = 0x80, kPending = 0x40, kHostDelete = 0x20;

// Operator errors: input inhibited here, and not at this cursor position.
constexpr int kInhibited = 5, kBadPosition = 72;

bool isTab(uint8_t b) { return b == kTab || b == kRequiredTab || b == kIndentTab; }

}  // namespace

// ---- what the program set up ------------------------------------------------------

// The fields that follow DEFINE TEXT SCREEN FORMAT are kept behind it, the
// last of each kind.
void ConsoleDisplay::keepTextField(const uint8_t* data, int start, int end)
{
    if (!textMode_) return;
    if (const std::size_t old = textField(data[start + 3]); old != 0) {
        const auto at = textFormat_.begin() + static_cast<std::ptrdiff_t>(old);
        textFormat_.erase(at, at + (at[0] << 8 | at[1]));
    }
    textFormat_.insert(textFormat_.end(), data + start, data + end);
    if (data[start + 3] != 0x33) return;
    block_.held = false;
    if (!textBlockPending()) block_ = TextBlock();
    else if (end - start >= 14) {
        std::copy(data + start + 7, data + start + 10, block_.displaced.begin());
        block_.row = data[start + 11];
        block_.col = data[start + 13];
    }
}

std::size_t ConsoleDisplay::textField(uint8_t type) const
{
    std::size_t p = 0;
    while (p + 4 <= textFormat_.size()) {
        const std::size_t length = static_cast<std::size_t>(textFormat_[p] << 8 | textFormat_[p + 1]);
        if (length < 4 || p + length > textFormat_.size()) return 0;
        if (p != 0 && textFormat_[p + 3] == type) return p;
        p += length;
    }
    return 0;
}

uint8_t ConsoleDisplay::textPendingFlags() const
{
    const std::size_t p = textField(0x33);
    return p != 0 && p + 5 < textFormat_.size() ? textFormat_[p + 5] : 0;
}

// F2 bit 0: the program has a copy, move or delete under way.
bool ConsoleDisplay::textBlockPending() const
{
    const std::size_t p = textField(0x33);
    return p != 0 && p + 6 < textFormat_.size() && (textFormat_[p + 6] & 0x80) != 0;
}

// A block's displaced characters are the one before its start, the first and
// the second: attributes take their place, and the program puts them back.
ConsoleDisplay::TextBlock ConsoleDisplay::textBlockAtCursor(uint8_t operation) const
{
    TextBlock block{operation, cursorRow_, cursorCol_, {}, false};
    for (int n = 0; n < 3; ++n) {
        const int col = cursorCol_ - 1 + n;
        const uint8_t b = col >= 1 && col <= kCols ? screen_[static_cast<std::size_t>(offset(cursorRow_, col))] : kBlank;
        block.displaced[static_cast<std::size_t>(n)] = (b & 0xE0) == 0x20 ? kBlank : b;
    }
    return block;
}

// After Help DW/36 defines the format anew and then says that a block is
// pending, without its start.  A block only marked here is gone.
void ConsoleDisplay::holdTextBlock()
{
    if (block_.held) return;
    if (textBlockPending()) block_.held = true;
    else block_ = TextBlock();
}

// The screen, with the block the operator is marking in reverse as the
// program shows it: an attribute before it and one behind it.
std::vector<uint8_t> ConsoleDisplay::textScreenBytes() const
{
    std::vector<uint8_t> cells = copyScreenBytes();
    if (!markingTextBlock()) return cells;
    int from = offset(block_.row, block_.col), to = offset(cursorRow_, cursorCol_);
    if (from > to) std::swap(from, to);
    if (from % kCols > 0) cells[static_cast<std::size_t>(from - 1)] = kReverse;
    for (int row = from / kCols + 1; row <= to / kCols; ++row) cells[static_cast<std::size_t>(row * kCols)] = kReverse;
    if (to % kCols < kCols - 1) cells[static_cast<std::size_t>(to + 1)] = kNormal;
    return cells;
}

bool ConsoleDisplay::textInserting() const { return textMode_ && (textPendingFlags() & kInsertMode) != 0; }

// DEFINE SPECIAL CHARACTERS: pairs of what and how it is shown; 1 is the
// Required Carrier Return.
bool ConsoleDisplay::endsLine(uint8_t b) const
{
    if (b == kLineEnd || b == kPageEnd || b == kCarrierReturn) return true;
    if (const std::size_t p = textField(0x37); p != 0)
        for (std::size_t n = p + 7; n + 1 < p + (textFormat_[p] << 8 | textFormat_[p + 1]); n += 2)
            if (textFormat_[n] == 1) return b == textFormat_[n + 1];
    return b == kRequiredReturn;
}

// DEFINE SCALE LINE: scale lines of a length (counting itself), flags, an
// id, and pairs of a column and what is there: 1 the left margin, 2 the
// right one, 3 to 8 a tab stop.  A margin that is not there is out of the
// window.
ConsoleDisplay::TextMargins ConsoleDisplay::textMargins(const ConsoleTextLine& line) const
{
    TextMargins m;
    const std::size_t p = textField(0x35);
    if (p == 0) return m;
    const std::size_t end = p + static_cast<std::size_t>(textFormat_[p] << 8 | textFormat_[p + 1]);
    for (std::size_t s = p + 8; s + 3 <= end && textFormat_[s] >= 3 && s + textFormat_[s] <= end; s += textFormat_[s]) {
        if (textFormat_[s + 2] != line.scaleLineId) continue;
        m.moreLeft = m.moreRight = true;
        for (std::size_t n = s + 3; n + 1 < s + textFormat_[s]; n += 2) {
            const int col = textFormat_[n], what = textFormat_[n + 1];
            if (col < 1 || col > kCols) continue;
            if (what == 1) {
                m.left = std::min(col + line.leftMarginOffset, static_cast<int>(kCols));
                m.moreLeft = false;
            } else if (what == 2) {
                m.right = col;
                m.moreRight = false;
            } else if (what >= 3 && what <= 8) {
                m.stops.push_back(col);
            }
        }
        std::sort(m.stops.begin(), m.stops.end());
        break;
    }
    return m;
}

// ---- a line -----------------------------------------------------------------------

bool ConsoleDisplay::onTextLine(int row) const
{
    if (row < 1 || row > kRows) return false;
    const ConsoleTextLine& line = textLines_[static_cast<std::size_t>(row - 1)];
    return line.defined && (line.f1 & 0x20) == 0;
}

// The characters between the margins, up to and with the line's end.  The
// nulls behind a tab only fill up to its stop.
ConsoleDisplay::TextRow ConsoleDisplay::textRow(int row) const
{
    TextRow t;
    t.row = row;
    t.margins = textMargins(textLines_[static_cast<std::size_t>(row - 1)]);
    const auto cell = [&](int col) { return screen_[static_cast<std::size_t>(offset(row, col))]; };
    int last = t.margins.right;
    while (last >= t.margins.left && cell(last) == 0x00) --last;
    for (int col = t.margins.left; col <= last; ++col) {
        const uint8_t b = cell(col);
        if (b == 0x00 && !t.characters.empty() && isTab(t.characters.back())) continue;
        t.characters.push_back(b);
        if (!endsLine(b)) continue;
        t.ended = true;
        break;
    }
    t.place();
    return t;
}

// columns[n] is where character n is; one more is the cell behind the last.
void ConsoleDisplay::TextRow::place()
{
    columns.clear();
    int col = margins.left;
    for (const uint8_t b : characters) {
        columns.push_back(col);
        if (isTab(b)) {
            const auto stop = std::upper_bound(margins.stops.begin(), margins.stops.end(), col);
            col = stop == margins.stops.end() ? col + 1 : *stop;
        } else {
            ++col;
        }
    }
    columns.push_back(col);
}

// The first character at the column or behind it.
std::size_t ConsoleDisplay::TextRow::at(int col) const
{
    const auto n = static_cast<std::size_t>(std::lower_bound(columns.begin(), columns.end() - 1, col) - columns.begin());
    return std::min(n, textLength());
}

bool ConsoleDisplay::putTextRow(TextRow& t)
{
    t.place();
    if (!t.characters.empty() && t.columns[t.characters.size() - 1] > t.margins.right) return false;
    for (int col = t.margins.left; col <= t.margins.right; ++col) poke(t.row, col, 0x00);
    for (std::size_t n = 0; n < t.characters.size(); ++n) poke(t.row, t.columns[n], t.characters[n]);
    ConsoleTextLine& line = textLines_[static_cast<std::size_t>(t.row - 1)];
    line.f1 = static_cast<uint8_t>(line.f1 | 0x18);
    return true;
}

// ---- the keys ----------------------------------------------------------------------

ConsoleDisplay::TextAnswer ConsoleDisplay::typeTextCharacter(uint8_t value)
{
    // An operation that waits for a place takes a character to look for.
    if ((textPendingFlags() & kPending) != 0) {
        textKey_ = value;
        return {kAidFind};
    }
    if (block_.row != 0 && !block_.held) return {0, kInhibited};
    TextRow t = textRow(cursorRow_);
    if (cursorCol_ < t.margins.left || cursorCol_ > t.margins.right) return {0, kBadPosition};
    std::size_t n = t.at(cursorCol_);
    if (n == t.textLength())
        for (int gap = cursorCol_ - t.columns[n]; gap > 0; --gap, ++n)
            t.characters.insert(t.characters.begin() + static_cast<std::ptrdiff_t>(n), kBlank);
    if (textInserting() || n == t.textLength() || isTab(t.characters[n]))
        t.characters.insert(t.characters.begin() + static_cast<std::ptrdiff_t>(n), value);
    else t.characters[n] = value;
    if (!putTextRow(t)) return {0, kBadPosition};
    ++n;
    setCursor(cursorRow_, std::min(t.columns[n], t.margins.right));
    if (t.columns[t.characters.size() - 1] < t.margins.right) return {};
    if (t.margins.moreRight) return {kAidRight};
    // The line is full: its last word goes to a line of its own.
    std::size_t word = t.textLength();
    while (word > 0 && t.characters[word - 1] == kBlank) --word;
    while (word > 0 && t.characters[word - 1] != kBlank && !isTab(t.characters[word - 1])) --word;
    if (word == 0) return {n == t.textLength() ? kAidSplit : static_cast<uint8_t>(0)};
    // The program puts the cursor behind the word.
    wrap_ = {true, textLines_[static_cast<std::size_t>(cursorRow_ - 1)].lineId, n < word ? cursorCol_ : 0,
             t.columns[t.textLength()] - t.columns[n]};
    return {kAidWrap};
}

ConsoleDisplay::TextAnswer ConsoleDisplay::backspaceText()
{
    TextRow t = textRow(cursorRow_);
    if (cursorCol_ < t.margins.left || cursorCol_ > t.margins.right) return {0, kBadPosition};
    const std::size_t n = t.at(cursorCol_);
    if (cursorCol_ > t.columns[t.textLength()]) {
        setCursor(cursorRow_, cursorCol_ - 1);
        return {};
    }
    if (n > 0) {
        t.characters.erase(t.characters.begin() + static_cast<std::ptrdiff_t>(n - 1));
        putTextRow(t);
        setCursor(cursorRow_, t.columns[n - 1]);
        return {};
    }
    // What is before a line's first character is the end of the line above.
    if (!onTextLine(cursorRow_ - 1) || textLines_[static_cast<std::size_t>(cursorRow_ - 2)].inputInhibited())
        return {0, kBadPosition};
    TextRow above = textRow(cursorRow_ - 1);
    if (above.characters.empty() || above.characters.back() == kPageEnd) return {0, kBadPosition};
    const bool soft = above.characters.back() == kLineEnd;
    if (soft && above.textLength() > 0) above.characters.erase(above.characters.end() - 2);
    else above.characters.pop_back();
    above.ended = soft && above.ended;
    putTextRow(above);
    setCursor(above.row, std::min(above.columns[above.textLength()], above.margins.right));
    return {soft ? static_cast<uint8_t>(0) : kAidEnter};
}

ConsoleDisplay::TextAnswer ConsoleDisplay::tabText(bool back)
{
    const TextRow t = textRow(cursorRow_);
    const std::vector<int>& stops = t.margins.stops;
    if (back) {
        const auto stop = std::lower_bound(stops.begin(), stops.end(), cursorCol_);
        setCursor(cursorRow_, stop == stops.begin() ? t.margins.left : std::max(*(stop - 1), t.margins.left));
        return {};
    }
    const auto stop = std::upper_bound(stops.begin(), stops.end(), cursorCol_);
    if (stop == stops.end()) return {0, kBadPosition};
    if (textInserting() && (textPendingFlags() & kPending) == 0) return typeTextCharacter(kTab);
    setCursor(cursorRow_, *stop);
    return {};
}

ConsoleDisplay::TextAnswer ConsoleDisplay::moveInText(TextKey key)
{
    const bool up = key == TextKey::Up || key == TextKey::Left;
    int row = cursorRow_ + (up ? -1 : 1);
    while (row >= 1 && row <= kRows && !onTextLine(row)) row += up ? -1 : 1;
    const bool found = row >= 1 && row <= kRows;
    const bool here = onTextLine(cursorRow_);
    if (key == TextKey::Left || key == TextKey::Right) {
        if (!here) {
            setCursor(cursorRow_, std::clamp(cursorCol_ + (up ? -1 : 1), 1, static_cast<int>(kCols)));
            return {};
        }
        const TextRow t = textRow(cursorRow_);
        const std::size_t n = t.at(cursorCol_);
        if (up && cursorCol_ > t.margins.left) {
            const bool inText = cursorCol_ <= t.columns[t.textLength()] && n > 0;
            setCursor(cursorRow_, inText ? t.columns[n - 1] : cursorCol_ - 1);
        } else if (!up && cursorCol_ < t.margins.right) {
            const bool inText = n < t.textLength();
            setCursor(cursorRow_, inText ? std::min(t.columns[n + 1], t.margins.right) : cursorCol_ + 1);
        } else if (up ? t.margins.moreLeft : t.margins.moreRight) {
            return {up ? kAidLeft : kAidRight};
        } else if (found) {
            const TextRow next = textRow(row);
            setCursor(row, up ? std::min(next.columns[next.textLength()], next.margins.right) : next.margins.left);
        }
        return {};
    }
    if (found) {
        const TextMargins m = textMargins(textLines_[static_cast<std::size_t>(row - 1)]);
        setCursor(row, std::clamp(cursorCol_, m.left, std::max(m.left, m.right)));
        return {};
    }
    if (!here) return {};
    if (up) return {kAidUp};
    const TextRow t = textRow(cursorRow_);
    return {t.ended && t.characters.back() == kPageEnd ? static_cast<uint8_t>(0) : kAidDown};
}

ConsoleDisplay::TextAnswer ConsoleDisplay::editText(TextKey key, uint8_t value)
{
    if (!textMode_) return {0, kInhibited};
    if (wrap_.row != 0) wrap_ = Wrap();
    switch (key) {
    case TextKey::Up:
    case TextKey::Down:
    case TextKey::Left:
    case TextKey::Right: return moveInText(key);
    case TextKey::Aid:
        // Cmd2 (Move) and Cmd3 (Copy) mark where the block starts; the next
        // key that sends an AID ends it.
        if ((value == kAidMove || value == kAidCopy) && !markingTextBlock() && !textBlockPending()) {
            if (!onTextLine(cursorRow_)) return {0, kInhibited};
            block_ = textBlockAtCursor(value == kAidMove ? kMoving : kCopying);
            return {};
        }
        // Cmd8 (Cancel) of a block the program has not seen.
        if (value == kAidCancel && markingTextBlock()) {
            block_ = TextBlock();
            return {};
        }
        if (value == kAidDelete && !markingTextBlock() && !textBlockPending()) block_ = textBlockAtCursor(kDeleting);
        return {value};
    case TextKey::Insert:
        if (const std::size_t p = textField(0x33); p != 0 && p + 5 < textFormat_.size()) textFormat_[p + 5] ^= kInsertMode;
        return {};
    case TextKey::Home:
        for (int row = 1; row <= kRows; ++row)
            if (onTextLine(row)) {
                setCursor(row, textMargins(textLines_[static_cast<std::size_t>(row - 1)]).left);
                break;
            }
        return {};
    case TextKey::NewLine:
        for (int row = cursorRow_ + 1; row <= kRows; ++row)
            if (onTextLine(row)) {
                setCursor(row, textMargins(textLines_[static_cast<std::size_t>(row - 1)]).left);
                break;
            }
        return {};
    default: break;
    }
    if (!onTextLine(cursorRow_)) return {0, kInhibited};
    const uint8_t flags = textPendingFlags();
    const bool pending = (flags & kPending) != 0 || (block_.row != 0 && !block_.held);
    const bool readOnly = textLines_[static_cast<std::size_t>(cursorRow_ - 1)].inputInhibited();
    if (key == TextKey::End) {
        const TextRow t = textRow(cursorRow_);
        setCursor(cursorRow_, std::min(t.columns[t.textLength()], t.margins.right));
        return {};
    }
    if (key == TextKey::Backtab) return tabText(true);
    if (readOnly && !pending) return {0, kInhibited};
    switch (key) {
    case TextKey::Character: return typeTextCharacter(value);
    case TextKey::Tab: return tabText(false);
    case TextKey::Backspace: return pending ? moveInText(TextKey::Left) : backspaceText();
    case TextKey::Return: {
        if (pending) return {0, kBadPosition};
        const TextRow t = textRow(cursorRow_);
        if (cursorCol_ < t.margins.left || cursorCol_ > t.margins.right) return {0, kBadPosition};
        setCursor(cursorRow_, std::min(cursorCol_, t.columns[t.textLength()]));
        return {kAidReturn};
    }
    case TextKey::Delete: {
        if (pending || (flags & kHostDelete) != 0) return {kAidDelete};
        TextRow t = textRow(cursorRow_);
        const std::size_t n = t.at(cursorCol_);
        if (cursorCol_ < t.margins.left || n == t.textLength()) return {0, kBadPosition};
        t.characters.erase(t.characters.begin() + static_cast<std::ptrdiff_t>(n));
        putTextRow(t);
        return {};
    }
    default: return {0, kInhibited};
    }
}

// Where the operator was, once the program has moved the last word of the
// line to the next one.
void ConsoleDisplay::cursorAfterWrap()
{
    Wrap& w = wrap_;
    if (!w.pending && w.row == 0) return;
    if (!w.pending) {
        // DW/36 ends its answer with an empty write, which homes the cursor.
        setCursor(w.row, w.col);
        return;
    }
    w.pending = false;
    if (w.column == 0) cursorCol_ = std::max(cursorCol_ - w.back, 1);
    else
        for (int row = 1; row <= kRows; ++row)
            if (onTextLine(row) && textLines_[static_cast<std::size_t>(row - 1)].lineId == w.lineId) {
                cursorRow_ = row;
                cursorCol_ = w.column;
            }
    w.row = cursorRow_;
    w.col = cursorCol_;
}

}  // namespace sim36::host
