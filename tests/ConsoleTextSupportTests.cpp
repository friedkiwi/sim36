// The console display's text support (WP mode): the 5250 text support data
// streams of SC30-3533 15.27.4 that DisplayWrite/36 writes for its editor.
// Every stream here is built from the published field layouts; none is a
// copy of a program's output.
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "Host/ConsoleDisplay.h"
#include "Storage/Ebcdic.h"

using namespace sim36;

namespace {

std::vector<uint8_t> ebcdic(const std::string& ascii) { return storage::Ebcdic::fromAscii(ascii); }

// DEFINE TEXT SCREEN FORMAT, the 13-byte form: partition, F1, F2, body
// height (12), body width, LINE command field size, pitch location.
std::vector<uint8_t> defineFormat(uint8_t f1 = 0x00, uint8_t f2 = 0x00)
{
    return {0x00, 0x0D, 0xD9, 0x34, 0x00, f1, f2, 0x00, 0x0C, 0x00, 0x50, 0x00, 0x10};
}

// One WRITE TEXT SCREEN line: length, F1, F2, row, F3, page, line id,
// left margin offset, indent offset, scale line id, image.
std::vector<uint8_t> line(int row, uint8_t f1, const std::vector<uint8_t>& image, bool twoByteLength = false,
                          uint32_t lineId = 0)
{
    if (lineId == 0) lineId = 0x000100 + static_cast<uint32_t>(row);
    std::vector<uint8_t> l;
    const int length = (twoByteLength ? 2 : 1) + 13 + static_cast<int>(image.size());
    if (twoByteLength) l.push_back(static_cast<uint8_t>(length >> 8));
    l.push_back(static_cast<uint8_t>(length & 0xFF));
    l.insert(l.end(), {f1, 0x01, static_cast<uint8_t>(row >> 8), static_cast<uint8_t>(row & 0xFF), 0x00, 0x00, 0x01,
                       static_cast<uint8_t>(lineId >> 16), static_cast<uint8_t>((lineId >> 8) & 0xFF),
                       static_cast<uint8_t>(lineId & 0xFF), 0x02, 0x00, 0x01});
    l.insert(l.end(), image.begin(), image.end());
    return l;
}

// WRITE TEXT SCREEN: partition, F1 (5250 format), F2 (keyboard locked),
// F3, then the home position when homeRow is not zero, then the lines.
std::vector<uint8_t> writeText(uint8_t f3, int homeRow, int homeCol, const std::vector<std::vector<uint8_t>>& lines)
{
    std::vector<uint8_t> f = {0x00, 0x00, 0xD9, 0x36, 0x00, 0x80, 0x20, f3};
    if (homeRow != 0) f.insert(f.end(), {0x00, static_cast<uint8_t>(homeRow), 0x00, static_cast<uint8_t>(homeCol)});
    for (const auto& l : lines) f.insert(f.end(), l.begin(), l.end());
    f[0] = static_cast<uint8_t>(f.size() >> 8);
    f[1] = static_cast<uint8_t>(f.size() & 0xFF);
    return f;
}

// ESC Clear Unit, then one Write Structured Field of the given fields.
std::vector<uint8_t> stream(const std::vector<std::vector<uint8_t>>& fields, bool clear = true)
{
    std::vector<uint8_t> s;
    if (clear) s.insert(s.end(), {0x04, 0x40});
    s.insert(s.end(), {0x04, 0xF3});
    for (const auto& f : fields) s.insert(s.end(), f.begin(), f.end());
    return s;
}

std::string row(const host::ConsoleDisplay& d, int r)
{
    const std::string text = d.renderText();
    return text.substr(static_cast<std::size_t>((r - 1) * (host::ConsoleDisplay::kCols + 1)),
                       static_cast<std::size_t>(host::ConsoleDisplay::kCols));
}

std::string trimmed(std::string s)
{
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// A small editor screen: a status line that inhibits input, an empty text
// line at row 3 (home 3,2), an inhibited body line and a key legend.
std::vector<uint8_t> editorScreen(uint8_t f3 = 0x00)
{
    std::vector<uint8_t> status = {0x00, 0x20};
    auto name = ebcdic("DOC1,FOLDER");
    status.insert(status.end(), name.begin(), name.end());
    std::vector<uint8_t> legend = ebcdic(" 7=End/Save");
    legend.push_back(0x20);
    return stream({defineFormat(),
                   writeText(f3, 3, 2,
                             {line(1, 0xA0, status), line(3, 0x80, {}), line(4, 0xA0, {}), line(20, 0xA0, legend)}),
                   // Pending operations and a scale line: they configure the
                   // keyboard and paint nothing.
                   {0x00, 0x07, 0xD9, 0x33, 0x00, 0xA7, 0x00},
                   {0x00, 0x0A, 0xD9, 0x35, 0x00, 0x00, 0x00, 0x05, 0x00, 0x01}});
}

}  // namespace

TEST_CASE("console text support: DEFINE TEXT SCREEN FORMAT and WRITE TEXT SCREEN draw the editor screen")
{
    host::ConsoleDisplay display(100, false);
    // A DP panel with an input field first: WP mode has no format table.
    display.apply({0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x05, 0x05, 0x1D, 0x40, 0x00, 0x20, 0x00, 0x04});
    REQUIRE(!display.inputFields().empty());

    display.apply(editorScreen());
    CHECK(display.textMode());
    CHECK(display.inputFields().empty());
    CHECK(trimmed(row(display, 1)) == "  DOC1,FOLDER");
    CHECK(trimmed(row(display, 3)).empty());
    CHECK(trimmed(row(display, 20)) == " 7=End/Save");
    CHECK(display.textHomeRow() == 3);
    CHECK(display.textHomeCol() == 2);
    // The cursor goes home though F3 bit 1 is off.
    CHECK(display.cursorRow() == 3);
    CHECK(display.cursorCol() == 2);

    const auto& lines = display.textLines();
    REQUIRE(lines.size() == static_cast<std::size_t>(host::ConsoleDisplay::kRows));
    CHECK(lines[0].defined);
    CHECK(lines[0].inputInhibited());
    CHECK(lines[2].defined);
    CHECK_FALSE(lines[2].inputInhibited());
    CHECK(lines[2].lineId == 0x000103);
    CHECK(lines[2].page == 1);
    CHECK(lines[2].leftMarginOffset == 2);
    CHECK_FALSE(lines[1].defined);

    // The writes are logged as a WTD's are.
    bool sawStatus = false;
    for (const std::string& l : display.log())
        if (l == "PUT 1,3 'DOC1,FOLDER'") sawStatus = true;
    CHECK(sawStatus);
}

TEST_CASE("console text support: a write homes the cursor, F1 nulls a row first, a long image is clipped")
{
    host::ConsoleDisplay display(0, false);
    display.apply(editorScreen(0x40));
    CHECK(display.cursorRow() == 3);
    CHECK(display.cursorCol() == 2);

    // Row 20 rewritten without nulling: the old tail survives.
    display.apply(stream({writeText(0x00, 3, 2, {line(20, 0x00, ebcdic("XY"))})}, false));
    CHECK(trimmed(row(display, 20)) == "XY=End/Save");
    // With F1 bit 0 the row is nulled first.
    display.apply(stream({writeText(0x00, 3, 2, {line(20, 0x80, ebcdic("XY"))})}, false));
    CHECK(trimmed(row(display, 20)) == "XY");
    // A write without lines may leave out the home position; the previous
    // home stands.
    display.apply(stream({writeText(0x28, 0, 0, {})}, false));
    CHECK(display.textHomeRow() == 3);
    CHECK(display.textHomeCol() == 2);

    // An image longer than the screen shows its first 80 cells.
    std::vector<uint8_t> wide(90, 0xC1);
    wide[80] = 0xC2;
    display.apply(stream({writeText(0x00, 3, 2, {line(5, 0x80, wide)})}, false));
    CHECK(row(display, 5) == std::string(80, 'A'));
    CHECK(trimmed(row(display, 6)).empty());

    // A row outside the screen and a truncated line change nothing.
    std::vector<uint8_t> bad = writeText(0x00, 3, 2, {line(30, 0x80, ebcdic("NO"))});
    std::vector<uint8_t> cut = line(6, 0x80, ebcdic("CUT"));
    cut[0] = 0x40;
    std::vector<uint8_t> truncated = writeText(0x00, 0, 0, {cut});
    display.apply(stream({bad, truncated}, false));
    CHECK(trimmed(row(display, 6)).empty());
    CHECK_FALSE(display.textLines()[5].defined);
}

TEST_CASE("console text support: keyed text is returned by READ TEXT SCREEN as a modified line")
{
    host::ConsoleDisplay display(0, false);
    CHECK_FALSE(display.typeText(3, 2, "early"));
    display.apply(editorScreen(0x40));

    CHECK_FALSE(display.typeText(1, 2, "status"));   // input inhibited
    CHECK_FALSE(display.typeText(2, 2, "nothing"));  // not a text line
    CHECK_FALSE(display.typeText(0, 2, "off"));
    CHECK(display.typeInto(3, 2, "Hello") == nullptr);   // no DP field
    REQUIRE(display.typeText(3, 2, "Hello"));
    CHECK(trimmed(row(display, 3)) == " Hello");
    CHECK(display.textLines()[2].modified());
    CHECK(display.cursorRow() == 3);
    CHECK(display.cursorCol() == 7);

    const std::vector<uint8_t> input = display.buildInput(0xF1);
    // Cursor, AID, then LL D9 32 00 D0 0000 and the home position.
    REQUIRE(input.size() == 3 + 12 + 14 + 80 + 16);
    CHECK(input[0] == 3);
    CHECK(input[1] == 7);
    CHECK(input[2] == 0xF1);
    CHECK(((input[3] << 8) | input[4]) == 12 + 14 + 80);
    CHECK(std::vector<uint8_t>(input.begin() + 5, input.begin() + 15) ==
          std::vector<uint8_t>{0xD9, 0x32, 0x00, 0xD0, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02});
    // The line: length, F1 (written x'80' plus modified x'18'), F2, row,
    // F3, page, line id, margins, scale line id, then the row's cells.
    CHECK(std::vector<uint8_t>(input.begin() + 15, input.begin() + 29) ==
          std::vector<uint8_t>{94, 0x98, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x02, 0x00, 0x01});
    CHECK(storage::Ebcdic::toAscii(input.data() + 29 + 1, 5) == "Hello");
    // The pending data: insert mode is on.
    CHECK(std::vector<uint8_t>(input.end() - 16, input.end() - 10) == std::vector<uint8_t>{0x00, 0x10, 0xD9, 0x38, 0x00, 0x80});

    // Sent: the line is no longer modified, so the next read has no lines.
    display.clearPending();
    CHECK_FALSE(display.textLines()[2].modified());
    const std::vector<uint8_t> again = display.buildInput(0x37);
    REQUIRE(again.size() == 15 + 16);
    CHECK(((again[3] << 8) | again[4]) == 12);
    CHECK(again[2] == 0x37);
}

TEST_CASE("console text support: two-byte line lengths follow the format's F2 bit 1")
{
    host::ConsoleDisplay display(0, false);
    display.apply(stream({defineFormat(0x00, 0x40),
                          writeText(0x40, 4, 1, {line(4, 0x80, ebcdic("Two byte"), true)})}));
    CHECK(trimmed(row(display, 4)) == "Two byte");
    REQUIRE(display.typeText(4, 10, "!"));
    const std::vector<uint8_t> input = display.buildInput(0xF1);
    REQUIRE(input.size() == 3 + 12 + 15 + 80 + 16);
    CHECK(input[15] == 0x00);
    CHECK(input[16] == 15 + 80);
}

TEST_CASE("console text support: F1 bit 5 keeps the screen, and WRITE TO DISPLAY leaves WP mode")
{
    host::ConsoleDisplay display(0, false);
    display.apply({0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x01, 0xC1, 0xC2});
    display.apply(stream({defineFormat(0x04)}, false));
    CHECK(display.textMode());
    CHECK(trimmed(row(display, 2)) == "AB");

    display.apply(stream({writeText(0x00, 3, 2, {line(3, 0x80, ebcdic("text"))})}, false));
    display.apply({0x04, 0x11, 0x00, 0x00, 0x11, 0x06, 0x05, 0x1D, 0x40, 0x00, 0x20, 0x00, 0x02});
    CHECK_FALSE(display.textMode());
    CHECK_FALSE(display.textLines()[2].defined);
    CHECK_FALSE(display.typeText(3, 2, "x"));
    // A DP read again: cursor, AID and the field.
    CHECK(display.buildInput(0xF1).size() == 3 + 2);

    // Other structured fields do not enter WP mode.
    display.apply({0x04, 0xF3, 0x00, 0x07, 0xD9, 0x33, 0x00, 0xA7, 0x00});
    CHECK_FALSE(display.textMode());
}

TEST_CASE("console text support: the screen image and the retained state reproduce a WP screen")
{
    host::ConsoleDisplay display(0, false);
    display.apply(editorScreen(0x40));
    REQUIRE(display.typeText(3, 2, "Kept"));

    const std::vector<uint8_t> image = display.screenImage(true);
    REQUIRE(image.size() > 4);
    CHECK(image[0] == 0x04);
    CHECK(image[1] == 0x40);
    CHECK(image[2] == 0x04);
    CHECK(image[3] == 0xF3);
    host::ConsoleDisplay replay(0, false);
    replay.apply(image);
    CHECK(replay.textMode());
    CHECK(replay.renderText() == display.renderText());
    CHECK(replay.cursorRow() == 3);
    CHECK(replay.cursorCol() == 6);
    CHECK(replay.textInserting());
    for (int r = 0; r < host::ConsoleDisplay::kRows; r++) {
        CHECK(replay.textLines()[static_cast<std::size_t>(r)].defined ==
              display.textLines()[static_cast<std::size_t>(r)].defined);
        CHECK(replay.textLines()[static_cast<std::size_t>(r)].lineId ==
              display.textLines()[static_cast<std::size_t>(r)].lineId);
    }

    host::ConsoleDisplay restored(0, false);
    restored.restoreState(display.captureState());
    CHECK(restored.textMode());
    CHECK(restored.renderText() == display.renderText());
    CHECK(restored.buildInput(0xF1) == display.buildInput(0xF1));

    // Clear Unit takes the text lines with the cells.
    display.apply({0x04, 0x40});
    CHECK_FALSE(display.textLines()[2].defined);
}

// ---- editing ---------------------------------------------------------------------

namespace {

using Display = host::ConsoleDisplay;
using TextKey = Display::TextKey;

// DEFINE PENDING OPERATIONS.
std::vector<uint8_t> operations(uint8_t f1) { return {0x00, 0x07, 0xD9, 0x33, 0x00, f1, 0x00}; }

// A scale line with id 1: margins at 2 and `right`, tab stops at 7 and 12.
std::vector<uint8_t> scale(int right)
{
    return {0x00, 0x13, 0xD9, 0x35, 0x00, 0x00, 0x00, 0x04, 0x0B, 0x00, 0x01, 0x02, 0x01, 0x07, 0x03, 0x0C, 0x03,
            static_cast<uint8_t>(right), 0x02};
}

// A text line: an attribute, then the text; '|' is a line end, '$' a
// Required Carrier Return, '#' a page end.
std::vector<uint8_t> textLine(int row, const std::string& text, uint8_t f1 = 0x80)
{
    std::vector<uint8_t> image = {0x20};
    for (const char c : text) image.push_back(c == '|' ? 0x03 : c == '$' ? 0x1F : c == '#' ? 0x0C : ebcdic(std::string(1, c))[0]);
    std::vector<uint8_t> l = line(row, f1, image);
    l[11] = 0;   // no left margin offset
    return l;
}

Display editing(const std::vector<std::vector<uint8_t>>& lines, uint8_t operation = 0xA7, int right = 21)
{
    Display d(0, false);
    d.apply(stream({defineFormat(), writeText(0x00, 3, 2, lines), operations(operation), scale(right),
                    {0x00, 0x09, 0xD9, 0x37, 0x00, 0x00, 0x00, 0x01, 0x1F}, writeText(0x28, 0, 0, {})}));
    return d;
}

std::string content(const Display& d, int row)
{
    std::string s;
    for (int col = 2; col <= 40; col++) {
        const uint8_t b = d.copyScreenBytes()[static_cast<std::size_t>((row - 1) * 80 + col - 1)];
        s += b == 0x00 ? '.' : b == 0x03 ? '|' : b == 0x1F ? '$' : b == 0x0C ? '#' : b == 0x05 ? '>'
           : b < 0x40 ? '^' : storage::Ebcdic::toAscii(&b, 1)[0];
    }
    while (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

Display::TextAnswer type(Display& d, const std::string& text)
{
    Display::TextAnswer a;
    for (const char c : text) a = d.editText(TextKey::Character, ebcdic(std::string(1, c))[0]);
    return a;
}

bool at(const Display& d, int row, int col) { return d.cursorRow() == row && d.cursorCol() == col; }

}  // namespace

TEST_CASE("console text support: characters go in before the line's end, or over the text in replace mode")
{
    Display d = editing({textLine(3, "#")});
    CHECK(d.textInserting());
    CHECK(type(d, "ABD").aid == 0);
    CHECK(content(d, 3) == "ABD#");
    d.setCursor(3, 4);
    type(d, "C");
    CHECK(content(d, 3) == "ABCD#");
    CHECK(at(d, 3, 5));
    CHECK(d.textLines()[2].f1 == 0x98);

    d.editText(TextKey::Insert);
    CHECK_FALSE(d.textInserting());
    CHECK((d.buildInput(0xF1)[d.buildInput(0xF1).size() - 11] & 0x80) == 0);
    d.setCursor(3, 2);
    type(d, "XY");
    CHECK(content(d, 3) == "XYCD#");
    // The end is never typed over.
    d.editText(TextKey::End);
    type(d, "E");
    CHECK(content(d, 3) == "XYCDE#");
    // Behind the end the gap becomes blanks.
    d.setCursor(3, 10);
    type(d, "F");
    CHECK(content(d, 3) == "XYCDE   F#");
}

TEST_CASE("console text support: keys are refused off the text and outside the margins")
{
    Display d = editing({textLine(3, "AB#"), textLine(4, "KEPT|", 0xC0), textLine(5, "HELP", 0xA0)});
    for (const int row : {1, 4, 5}) {
        CAPTURE(row);
        d.setCursor(row, 2);
        CHECK(type(d, "X").error == 5);
        CHECK(d.editText(TextKey::Backspace).error == 5);
        CHECK(d.editText(TextKey::Return).error == 5);
    }
    d.setCursor(3, 30);
    CHECK(type(d, "X").error == 72);
    d.setCursor(3, 1);
    CHECK(type(d, "X").error == 72);
    CHECK(content(d, 3) == "AB#");
    CHECK_FALSE(d.textLines()[2].modified());
}

TEST_CASE("console text support: Backspace, across a line's beginning too")
{
    Display d = editing({textLine(3, "ONE$"), textLine(4, "TWO |"), textLine(5, "THREE#")});
    d.setCursor(3, 4);
    CHECK(d.editText(TextKey::Backspace).aid == 0);
    CHECK(content(d, 3) == "OE$");
    CHECK(at(d, 3, 3));
    // The first line on the screen has nothing before it.
    d.setCursor(3, 2);
    CHECK(d.editText(TextKey::Backspace).error == 72);
    // A soft line end goes with the character before it, on its own.
    d.setCursor(5, 2);
    CHECK(d.editText(TextKey::Backspace).aid == 0);
    CHECK(content(d, 4) == "TWO|");
    CHECK(at(d, 4, 5));
    // A Required Carrier Return joins the lines, which the program does.
    d.setCursor(4, 2);
    CHECK(d.editText(TextKey::Backspace).aid == 0xF1);
    CHECK(content(d, 3) == "OE");
    CHECK(at(d, 3, 4));
}

TEST_CASE("console text support: Field Exit and Delete are the program's, unless Delete is not")
{
    Display d = editing({textLine(3, "ABC#")});
    d.setCursor(3, 9);
    CHECK(d.editText(TextKey::Return).aid == 0xEF);
    CHECK(at(d, 3, 5));
    d.setCursor(3, 3);
    CHECK(d.editText(TextKey::Delete).aid == 0xE8);
    CHECK(content(d, 3) == "ABC#");

    Display own = editing({textLine(3, "ABC#")}, 0x87);
    own.setCursor(3, 3);
    CHECK(own.editText(TextKey::Delete).aid == 0);
    CHECK(content(own, 3) == "AC#");
    own.editText(TextKey::End);
    CHECK(own.editText(TextKey::Delete).error == 72);
}

TEST_CASE("console text support: a full line asks for a word wrap and the cursor stays with the text")
{
    // 20 cells, the last for the line's end.
    Display d = editing({textLine(3, "ONE TWO THREE FOUR#")});
    d.editText(TextKey::End);
    CHECK(type(d, "S").aid == 0xD7);
    CHECK(content(d, 3) == "ONE TWO THREE FOURS#");
    d.apply(stream({writeText(0x00, 4, 7, {textLine(3, "ONE TWO THREE |"), textLine(4, "FOURS#")}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(d, 4, 7));

    // In the word that goes.
    Display in = editing({textLine(3, "ONE TWO THREE FOUR#")});
    in.setCursor(3, 18);
    CHECK(type(in, "S").aid == 0xD7);
    in.apply(stream({writeText(0x00, 4, 7, {textLine(3, "ONE TWO THREE |"), textLine(4, "FOSUR#")}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(in, 4, 5));

    // Before it.
    Display before = editing({textLine(3, "ONE TWO THREE FOUR#")});
    before.setCursor(3, 5);
    CHECK(type(before, "S").aid == 0xD7);
    before.apply(stream({writeText(0x00, 4, 6, {textLine(3, "ONES TWO THREE |"), textLine(4, "FOUR#")}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(before, 3, 6));

    // The home position, or the line, in a later write of the answer.
    const auto noHome = [](const std::vector<std::vector<uint8_t>>& lines) {
        std::vector<uint8_t> f = writeText(0x00, 1, 1, lines);
        f[9] = f[11] = 0;
        return f;
    };
    Display second = editing({textLine(3, "ONE TWO THREE FOUR#")});
    second.setCursor(3, 18);
    type(second, "S");
    second.apply(stream({noHome({textLine(3, "ONE TWO THREE |")})}, false));
    CHECK(at(second, 3, 2));
    second.apply(stream({writeText(0x00, 4, 7, {textLine(4, "FOSUR#")}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(second, 4, 5));
    second.apply(stream({writeText(0x00, 5, 7, {textLine(5, "FOSUR#")}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(second, 5, 5));
    // The next key ends it.
    second.editText(TextKey::Left);
    second.apply(stream({writeText(0x28, 0, 0, {})}, false));
    CHECK(at(second, 5, 7));

    Display late = editing({textLine(3, "ONE TWO THREE FOUR#")});
    late.setCursor(3, 5);
    type(late, "S");
    std::vector<uint8_t> other = textLine(3, "ZERO|");
    other[10] = 0x77;   // another line's id
    late.apply(stream({writeText(0x00, 5, 6, {other, textLine(5, "FOUR#")})}, false));
    CHECK(at(late, 5, 6));
    std::vector<uint8_t> moved = textLine(4, "ONES TWO THREE |");
    moved[10] = 0x03;   // the wrapped line's
    late.apply(stream({noHome({moved}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(late, 4, 6));

    // One word as long as the line is split.
    Display one = editing({textLine(3, "ABCDEFGHIJKLMNOPQR#")});
    one.editText(TextKey::End);
    CHECK(type(one, "S").aid == 0xEE);
}

TEST_CASE("console text support: tabs fill to their stop")
{
    Display d = editing({textLine(3, "AB#")});
    d.setCursor(3, 3);
    CHECK(d.editText(TextKey::Tab).aid == 0);
    CHECK(content(d, 3) == "A>...B#");
    CHECK(at(d, 3, 7));
    // Text before the tab uses up the fill.
    d.setCursor(3, 3);
    type(d, "XY");
    CHECK(content(d, 3) == "AXY>.B#");
    d.setCursor(3, 9);
    d.editText(TextKey::Backtab);
    CHECK(at(d, 3, 7));
    d.setCursor(3, 7);
    d.editText(TextKey::Left);
    CHECK(at(d, 3, 5));
    d.editText(TextKey::Right);
    CHECK(at(d, 3, 7));
    d.setCursor(3, 12);
    CHECK(d.editText(TextKey::Tab).error == 72);
}

TEST_CASE("console text support: the cursor moves through the lines and scrolls at their edges")
{
    Display d = editing({textLine(3, "ONE$"), textLine(4, "MORE|"), textLine(6, "HELP", 0xA0)});
    d.setCursor(3, 9);
    d.editText(TextKey::Down);
    CHECK(at(d, 4, 9));
    CHECK(d.editText(TextKey::Down).aid == 0xDB);
    d.editText(TextKey::Up);
    CHECK(d.editText(TextKey::Up).aid == 0xDC);
    d.setCursor(4, 2);
    d.editText(TextKey::Left);
    CHECK(at(d, 3, 5));
    d.setCursor(3, 21);
    d.editText(TextKey::Right);
    CHECK(at(d, 4, 2));
    d.editText(TextKey::Home);
    CHECK(at(d, 3, 2));
    d.editText(TextKey::NewLine);
    CHECK(at(d, 4, 2));

    // Nothing is below the end of the page.
    Display last = editing({textLine(3, "A#")});
    CHECK(last.editText(TextKey::Down).aid == 0);
    CHECK(at(last, 3, 2));
}

TEST_CASE("console text support: a character looks for itself while the program waits for a place")
{
    Display d = editing({textLine(3, "ABCA|"), textLine(4, "D$"), textLine(5, "C E#")}, 0xE7);
    CHECK(type(d, "A").aid == 0);
    CHECK(at(d, 3, 5));
    CHECK(type(d, "C").aid == 0);
    CHECK(at(d, 5, 2));
    CHECK(type(d, " ").aid == 0);
    CHECK(at(d, 5, 3));
    d.setCursor(3, 3);
    CHECK(d.editText(TextKey::Return).aid == 0);
    CHECK(at(d, 4, 3));
    CHECK(d.editText(TextKey::Function, 'P').aid == 0);
    CHECK(at(d, 5, 5));
    CHECK(d.editText(TextKey::Function, 'C').error == 77);
    CHECK(content(d, 3) == "ABCA|");

    // What is not shown is the program's to find.
    d.setCursor(4, 2);
    CHECK(d.editText(TextKey::Tab).aid == 0xEB);
    CHECK(type(d, "C").aid == 0);
    CHECK(type(d, "C").aid == 0xEB);
    CHECK(at(d, 5, 2));
    const std::vector<uint8_t> input = d.buildInput(0xEB);
    CHECK(input[input.size() - 11] == 0xC0);
    CHECK(input[input.size() - 2] == 0xC3);
    d.clearPending();
    CHECK(d.buildInput(0xF1).at(d.buildInput(0xF1).size() - 2) == 0x00);
}

TEST_CASE("console text support: the program that does not look itself has the key refused")
{
    Display d = editing({textLine(3, "ABC#")}, 0xE3);
    CHECK(type(d, "X").error == 75);
    CHECK(at(d, 3, 2));
}

TEST_CASE("console text support: the functions of Cmd and a letter")
{
    const auto press = [](Display& d, char letter) { return d.editText(TextKey::Function, static_cast<uint8_t>(letter)); };
    const auto cell = [](const Display& d, int col) { return d.copyScreenBytes()[static_cast<std::size_t>(2 * 80 + col - 1)]; };

    // Those that put a character in the text.
    Display d = editing({textLine(3, "#")});
    for (const char c : std::string("BUJWYHS")) CHECK(press(d, c).aid == 0);
    int col = 2;
    for (const int b : {0x22, 0x24, 0x20, 0x1D, 0x09, 0x01, 0x1E, 0x0C}) CHECK(cell(d, col++) == b);
    CHECK(at(d, 3, 9));

    // On an attribute bold and underline are combined, in any order, and
    // the end of an attribute leaves it.
    d.setCursor(3, 2);
    press(d, 'U');
    CHECK(at(d, 3, 3));
    press(d, 'B');
    press(d, 'B');
    d.setCursor(3, 2);
    press(d, 'J');
    CHECK(at(d, 3, 3));
    CHECK(cell(d, 2) == 0x26);
    CHECK(cell(d, 3) == 0x26);
    CHECK(cell(d, 4) == 0x22);
    CHECK(cell(d, 5) == 0x1D);

    // Those that are the program's.
    CHECK(press(d, 'C').aid == 0xED);
    CHECK(press(d, 'P').aid == 0xE7);
    CHECK(press(d, 'N').aid == 0xE0);
    CHECK(press(d, 'A').error == 3);

    // Reverse image with both would be nondisplay.
    std::vector<uint8_t> reversed = textLine(3, "A#");
    reversed[14] = 0x21;
    reversed.insert(reversed.begin() + 15, 0x23);
    reversed[0] = static_cast<uint8_t>(reversed.size());
    Display r = editing({reversed});
    r.setCursor(3, 2);
    CHECK(press(r, 'U').error == 0);
    CHECK(cell(r, 2) == 0x28);
    r.setCursor(3, 2);
    press(r, 'B');
    CHECK(cell(r, 2) == 0x28);

    d.setCursor(1, 1);
    CHECK(press(d, 'B').error == 5);
}

TEST_CASE("console text support: Move, Copy and Delete send where their block starts")
{
    Display d = editing({textLine(3, "ABCDEF|"), textLine(4, "GH#")});
    const auto pending = [&](uint8_t aid) {
        const std::vector<uint8_t> input = d.buildInput(aid);
        return std::vector<uint8_t>(input.end() - 11, input.end());
    };
    // Nothing under way: insert mode only.
    CHECK(pending(0xF1) == std::vector<uint8_t>{0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    CHECK(pending(0x31)[0] == 0xC0);

    // The first press of Cmd2 stays here and marks up to the cursor.
    d.setCursor(3, 3);
    CHECK(d.editText(TextKey::Aid, 0x32).aid == 0);
    d.editText(TextKey::Right);
    const std::vector<uint8_t> shown = d.textScreenBytes();
    CHECK(shown[2 * 80 + 1] == 0x21);
    CHECK(shown[2 * 80 + 4] == 0x20);
    CHECK(content(d, 3) == "ABCDEF|");
    // A character takes the block to the next of its kind.
    CHECK(type(d, "E").aid == 0);
    CHECK(at(d, 3, 6));
    CHECK(d.textScreenBytes()[2 * 80 + 6] == 0x20);
    CHECK(content(d, 3) == "ABCDEF|");
    CHECK(type(d, "X").aid == 0xEB);
    d.clearPending();
    d.setCursor(3, 4);
    CHECK(d.editText(TextKey::Aid, 0xF1).aid == 0xF1);
    CHECK(pending(0xF1) == std::vector<uint8_t>{0x82, 0, 0xC1, 0xC2, 0xC3, 0, 3, 0, 3, 0, 0});

    // It goes on while the program says so, from where the program says.
    d.apply(stream({{0x00, 0x0E, 0xD9, 0x33, 0x00, 0xFF, 0x80, 0x40, 0xC1, 0xC2, 0x00, 0x03, 0x00, 0x02}}, false));
    CHECK(pending(0xF1) == std::vector<uint8_t>{0xC2, 0, 0x40, 0xC1, 0xC2, 0, 3, 0, 2, 0, 0});
    CHECK(d.textScreenBytes() == d.copyScreenBytes());
    d.apply(stream({operations(0xA7)}, false));
    CHECK(pending(0xF1)[0] == 0x80);

    CHECK(d.editText(TextKey::Aid, 0x33).aid == 0);
    CHECK(pending(0xF1)[0] == 0x84);
    CHECK(d.editText(TextKey::Aid, 0x38).aid == 0);
    CHECK(pending(0xF1)[0] == 0x80);

    CHECK(d.editText(TextKey::Aid, 0xE8).aid == 0xE8);
    CHECK(pending(0xE8) == std::vector<uint8_t>{0x88, 0, 0xC2, 0xC3, 0xC4, 0, 3, 0, 4, 0, 0});

    // No text to start on.
    Display off = editing({textLine(3, "A#")});
    off.setCursor(1, 1);
    CHECK(off.editText(TextKey::Aid, 0x32).error == 5);
}

TEST_CASE("console text support: a pending block outlives a save, a checkpoint and another screen")
{
    const auto pending = [](const Display& d) {
        const std::vector<uint8_t> input = d.buildInput(0xF1);
        return std::vector<uint8_t>(input.end() - 11, input.end());
    };
    // The program's answer to a key while a block is pending, without its start.
    const std::vector<uint8_t> goesOn = {0x00, 0x07, 0xD9, 0x33, 0x00, 0xFF, 0x80};
    const std::vector<uint8_t> help = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08};
    const std::vector<uint8_t> marked = {0xC2, 0, 0xC1, 0xC2, 0xC3, 0, 3, 0, 3, 0, 0};

    Display d = editing({textLine(3, "ABCDEF|"), textLine(4, "GH#")});
    d.setCursor(3, 3);
    d.editText(TextKey::Aid, 0x32);
    d.setCursor(3, 5);
    const Display::RetainedState marking = d.captureState();
    CHECK(d.editText(TextKey::Aid, 0xF1).aid == 0xF1);
    d.apply(stream({goesOn}, false));
    REQUIRE(pending(d) == marked);
    const Display::RetainedState saved = d.captureState();

    Display other(0, false);
    other.restoreState(saved);
    other.setCursor(4, 2);
    CHECK(pending(other) == marked);

    // An image for a new client has the start, which the program did not repeat.
    Display client(0, false);
    client.apply(d.screenImage(true));
    client.setCursor(4, 2);
    CHECK(pending(client) == std::vector<uint8_t>{0xC0, 0, 0xC1, 0xC2, 0xC3, 0, 3, 0, 3, 0, 0});

    // Help, then the format and the text again: DW/36 only says it goes on.
    d.apply(help);
    CHECK_FALSE(d.textMode());
    Display helped(0, false);
    helped.restoreState(d.captureState());
    for (Display* back : {&d, &helped}) {
        back->apply(stream({defineFormat(), writeText(0x00, 4, 2, {textLine(3, "ABCDEF|"), textLine(4, "GH#")}), goesOn}));
        CHECK(pending(*back) == marked);
    }
    // And when it does not go on, the block is over.
    d.apply(help);
    d.apply(stream({defineFormat(), operations(0xA7)}));
    CHECK(pending(d) == std::vector<uint8_t>{0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});

    // A mark the program has not seen is restored too, and does not stay
    // over a screen saved without one, or over another program's.
    d.restoreState(marking);
    CHECK(d.textScreenBytes() != d.copyScreenBytes());
    d.restoreState(editing({textLine(3, "ABCDEF#")}).captureState());
    CHECK(d.textScreenBytes() == d.copyScreenBytes());
    CHECK(pending(d)[0] == 0x80);
    d.restoreState(marking);
    d.apply(help);
    d.apply(stream({defineFormat(), writeText(0x00, 3, 2, {textLine(3, "A#")})}));
    CHECK(d.textScreenBytes() == d.copyScreenBytes());
    CHECK(d.editText(TextKey::Aid, 0x32).aid == 0);
}

TEST_CASE("console text support: the home position sent back is the program's, not the cursor's")
{
    Display d = editing({textLine(3, "ONE TWO THREE FOUR#")});
    d.setCursor(3, 5);
    CHECK(type(d, "S").aid == 0xD7);
    d.apply(stream({writeText(0x00, 4, 6, {textLine(3, "ONES TWO THREE |"), textLine(4, "FOUR#")}), writeText(0x28, 0, 0, {})}, false));
    CHECK(at(d, 3, 6));
    CHECK(d.textHomeRow() == 4);
    CHECK(d.textHomeCol() == 6);
}

TEST_CASE("console text support: a line sent stays on the screen that is saved, and is not sent again")
{
    // The program marks a line changed when it writes it back.
    Display screen = editing({textLine(3, "OLD|", 0x98), textLine(4, "#")});
    Display core = editing({textLine(3, "OLD|", 0x98), textLine(4, "#")});
    screen.setCursor(3, 2);
    type(screen, "MORE ");
    core.takeTextInput(screen.buildInput(0xF3));
    screen.clearPending();
    CHECK(content(core, 3) == "MORE OLD|");
    CHECK(content(core, 4) == "#");

    Display restored(0, false);
    restored.apply(core.screenImage(false));
    CHECK(content(restored, 3) == "MORE OLD|");
    for (const Display* d : {&screen, &core, &restored}) CHECK((d->textLines()[2].f1 & 0x18) == 0);
    CHECK(restored.buildInput(0xF1).size() == 3 + 12 + 16);

    // Not a text answer, one cut short, and a row without text.
    core.takeTextInput({3, 2, 0xF1});
    std::vector<uint8_t> cut = screen.buildInput(0xF1);
    cut.resize(9);
    core.takeTextInput(cut);
    type(screen, "X");
    std::vector<uint8_t> elsewhere = screen.buildInput(0xF1);
    elsewhere[3 + 12 + 4] = 9;
    core.takeTextInput(elsewhere);
    CHECK(content(core, 3) == "MORE OLD|");
    CHECK(content(core, 9).empty());
}
