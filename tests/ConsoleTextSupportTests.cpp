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
    // F3 bit 1 was off: the cursor did not go home.
    CHECK(display.cursorRow() == 1);
    CHECK(display.cursorCol() == 1);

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

TEST_CASE("console text support: F3 homes the cursor, F1 nulls a row first, a long image is clipped")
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
    // Cursor, AID, then LL D9 32 00 C0 0000 and the home position.
    REQUIRE(input.size() == 3 + 12 + 14 + 80);
    CHECK(input[0] == 3);
    CHECK(input[1] == 7);
    CHECK(input[2] == 0xF1);
    CHECK(((input[3] << 8) | input[4]) == 12 + 14 + 80);
    CHECK(std::vector<uint8_t>(input.begin() + 5, input.begin() + 15) ==
          std::vector<uint8_t>{0xD9, 0x32, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02});
    // The line: length, F1 (written x'80' plus modified x'18'), F2, row,
    // F3, page, line id, margins, scale line id, then the row's cells.
    CHECK(std::vector<uint8_t>(input.begin() + 15, input.begin() + 29) ==
          std::vector<uint8_t>{94, 0x98, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x02, 0x00, 0x01});
    CHECK(storage::Ebcdic::toAscii(input.data() + 29 + 1, 5) == "Hello");

    // Sent: the line is no longer modified, so the next read has no lines.
    display.clearPending();
    CHECK_FALSE(display.textLines()[2].modified());
    const std::vector<uint8_t> again = display.buildInput(0x37);
    REQUIRE(again.size() == 15);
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
    REQUIRE(input.size() == 3 + 12 + 15 + 80);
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
    CHECK(replay.textHomeRow() == 3);
    CHECK(replay.textHomeCol() == 2);
    // The cursor was not at home when the image was made, so it stays put.
    CHECK(replay.cursorRow() == 1);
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
