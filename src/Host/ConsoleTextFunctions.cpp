// The functions a text (WP mode) screen has for Cmd and a letter, and the
// search a character key makes while the program waits for a place.
#include <algorithm>

#include "Host/ConsoleDisplay.h"

namespace sim36::host {

namespace {

constexpr uint8_t kHalfDown = 0x01, kHalfUp = 0x09, kPageEnd = 0x0C, kWordUnderline = 0x1D, kStopCode = 0x1E;
constexpr uint8_t kNormal = 0x20, kBold = 0x22, kUnderline = 0x24, kBlink = 0x28;
constexpr uint8_t kAidNextStop = 0xE0, kAidPageEnd = 0xE7, kAidFind = 0xEB, kAidCenter = 0xED;

// DEFINE PENDING OPERATIONS, F1.
constexpr uint8_t kPending = 0x40, kHostFinds = 0x04;

// Operator errors: not a function here, not at this cursor position,
// character not found, not now.
constexpr int kNoFunction = 3, kBadPosition = 72, kNotFound = 75, kNotNow = 77;

bool isAttribute(uint8_t b) { return (b & 0xE0) == 0x20; }

}  // namespace

// The program waits for a place, or the operator marks a block.
bool ConsoleDisplay::textSeeking() const
{
    return (textPendingFlags() & kPending) != 0 || markingTextBlock();
}

// DEFINE SPECIAL CHARACTERS: pairs of what and how it is shown; 1 is the
// Required Carrier Return.
uint8_t ConsoleDisplay::requiredReturn() const
{
    if (const std::size_t p = textField(0x37); p != 0)
        for (std::size_t n = p + 7; n + 1 < p + (textFormat_[p] << 8 | textFormat_[p + 1]); n += 2)
            if (textFormat_[n] == 1) return textFormat_[n + 1];
    return 0x1F;
}

// The cursor goes to the next such character shown.  The program looks in
// the rest of the document.
ConsoleDisplay::TextAnswer ConsoleDisplay::findInText(uint8_t value)
{
    for (int row = cursorRow_; row <= kRows; ++row) {
        if (!onTextLine(row)) continue;
        const TextMargins m = textMargins(textLines_[static_cast<std::size_t>(row - 1)]);
        for (int col = row == cursorRow_ ? std::max(cursorCol_ + 1, m.left) : m.left; col <= m.right; ++col) {
            if (screen_[static_cast<std::size_t>(offset(row, col))] != value) continue;
            setCursor(row, col);
            return {};
        }
    }
    if ((textPendingFlags() & kHostFinds) == 0) return {0, kNotFound};
    textKey_ = value;
    return {kAidFind};
}

// Bold and underline are display attributes, one cell each, and an attribute
// replaces the one before it.  On a cell that has one the two are combined,
// as the 5494 does; one that blinks stays.
ConsoleDisplay::TextAnswer ConsoleDisplay::typeTextAttribute(uint8_t value)
{
    TextRow t = textRow(cursorRow_);
    if (cursorCol_ < t.margins.left || cursorCol_ > t.margins.right) return {0, kBadPosition};
    const std::size_t n = t.at(cursorCol_);
    if (n == t.textLength() || t.columns[n] != cursorCol_ || !isAttribute(t.characters[n])) return typeTextCharacter(value);
    uint8_t& there = t.characters[n];
    if (value != kNormal && (there & kBlink) != kBlink) {
        there = static_cast<uint8_t>(there | value);
        // With reverse image the two would hide the text (nondisplay): the
        // 5494's text editor puts a blinking attribute there.
        if ((there & 0x27) == 0x27) there = kBlink;
    }
    putTextRow(t);
    setCursor(cursorRow_, std::min(t.columns[n + 1], t.margins.right));
    return {};
}

ConsoleDisplay::TextAnswer ConsoleDisplay::textFunction(char letter)
{
    uint8_t value = 0;
    switch (letter) {
    case 'B': value = kBold; break;
    case 'U': value = kUnderline; break;
    case 'J': value = kNormal; break;
    case 'W': value = kWordUnderline; break;
    case 'Y': value = kHalfUp; break;
    case 'H': value = kHalfDown; break;
    case 'S': value = kStopCode; break;
    case 'P': value = kPageEnd; break;
    case 'C':
    case 'N': break;
    default: return {0, kNoFunction};
    }
    if (textSeeking()) return value != 0 ? findInText(value) : TextAnswer{0, kNotNow};
    if (letter == 'P') return {kAidPageEnd};
    if (letter == 'C') return {kAidCenter};
    if (letter == 'N') return {kAidNextStop};
    return isAttribute(value) ? typeTextAttribute(value) : typeTextCharacter(value);
}

}  // namespace sim36::host
