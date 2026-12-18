// The console display's field model, characterised by two real 5250 replies:
// a zero-length SBA that names an unchanged bypass field, and the
// DisplayWrite/36 CREATE DOCUMENT DESCRIPTION record whose field expansion
// must keep the document name right after the 12-byte SYSTEM field.
#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "Host/ConsoleDisplay.h"
#include "Storage/Ebcdic.h"

using namespace sim36;

namespace {

std::string slice(const std::vector<uint8_t>& b, std::size_t off, std::size_t len)
{
    if (off + len > b.size()) return "<short>";
    return storage::Ebcdic::toAscii(b.data() + off, static_cast<int>(len));
}

std::string roundTrip(const std::string& ascii)
{
    std::vector<uint8_t> e = storage::Ebcdic::fromAscii(ascii);
    return storage::Ebcdic::toAscii(e.data(), static_cast<int>(e.size()));
}

}  // namespace

TEST_CASE("console display: a real tn5250 zero-length SBA preserves the following User ID")
{
    host::ConsoleDisplay display(0, false);
    const std::vector<uint8_t> format = {
        // Bypass field at 4,56, initially blank.
        0x11, 0x04, 0x37, 0x1D, 0x68, 0x00, 0x20, 0x00, 0x04, 0x40, 0x40, 0x40, 0x40,
        // User ID at 6,56, initially blank.
        0x11, 0x06, 0x37, 0x1D, 0x48, 0x00, 0x20, 0x00, 0x08, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40, 0x40,
    };
    display.apply(format.data(), 0, static_cast<int>(format.size()));

    // Real tn5250 names the unchanged bypass field with an SBA carrying no
    // data, then names the modified User ID field and supplies its bytes.
    const std::vector<uint8_t> reply = {0x06, 0x3D, 0xF1, 0x11, 0x04, 0x38, 0x11, 0x06, 0x38,
                                        0xE8, 0xE5, 0xC1, 0xD5, 0xD1, 0x40, 0x40, 0x40};
    const std::vector<uint8_t> want = {0x06, 0x3D, 0xF1, 0x40, 0x40, 0x40, 0x40,
                                       0xE8, 0xE5, 0xC1, 0xD5, 0xD1, 0x40, 0x40, 0x40};
    CHECK(display.expandModifiedInput(reply) == want);

    // SF leaves its current write address at the first data cell and creates
    // an ending attribute; the following C1 must initialise the field itself,
    // despite the intervening FCW.
    host::ConsoleDisplay shaped(0, false);
    const std::vector<uint8_t> dwField = {0x04, 0x11, 0x00, 0x00, 0x11, 0x17, 0x02, 0x1D,
                                          0x58, 0x20, 0x82, 0x80, 0x20, 0x00, 0x3C, 0xC1};
    shaped.apply(dwField.data(), 0, static_cast<int>(dwField.size()));
    std::vector<uint8_t> first = shaped.buildInput(0xF1);
    REQUIRE(first.size() == 63);
    CHECK(first[3] == 0xC1);

    // Write Error Code is visible, but is an overlay and cannot become
    // input-field content in a later command-42 result.
    std::vector<uint8_t> kbd = storage::Ebcdic::fromAscii("KBD-0099");
    std::vector<uint8_t> wec = {0x04, 0x21};
    wec.insert(wec.end(), kbd.begin(), kbd.end());
    shaped.apply(wec.data(), 0, static_cast<int>(wec.size()));
    CHECK(shaped.renderText().find("KBD-0099") != std::string::npos);
    std::vector<uint8_t> afterError = shaped.buildInput(0xF1);
    REQUIRE(afterError.size() > 3);
    CHECK(afterError[3] == 0xC1);
}

TEST_CASE("console display: truncated modified fields are blank padded")
{
    host::ConsoleDisplay display(0, false);
    const std::vector<uint8_t> format = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00,
        // HISTORY null-fills the panel before defining its input fields.
        0x11, 0x10, 0x01, 0x02, 0x18, 0x50, 0x00,
        // HISTORY's selected-user field is written as SYSTEM followed by
        // two terminal nulls.  The modified-data reply suppresses that tail.
        0x11, 0x10, 0x42, 0x1D, 0x48, 0x20, 0x30, 0x00, 0x08,
        0xE2, 0xE8, 0xE2, 0xE3, 0xC5, 0xD4, 0x00, 0x00,
    };
    display.apply(format.data(), 0, static_cast<int>(format.size()));

    const std::vector<uint8_t> reply = {
        0x10, 0x43, 0xF1, 0x11, 0x10, 0x43,
        0xE2, 0xE8, 0xE2, 0xE3, 0xC5, 0xD4,
    };
    const std::vector<uint8_t> expanded = display.expandModifiedInput(reply);
    REQUIRE(expanded.size() == 11);
    CHECK(slice(expanded, 3, 8) == roundTrip("SYSTEM  "));
}

TEST_CASE("console display: FSEDIT wraparound and empty MDT input fields")
{
    host::ConsoleDisplay display(0, false);
    const std::vector<uint8_t> format = {
        // The field attribute occupies row 1 column 80.  FSEDIT defines its
        // source-line fields this way so their first data cell is row 2
        // column 1.
        0x11, 0x01, 0x50,
        0x1D, 0x48, 0x20, 0x20, 0x00, 0x03,
        0xC1, 0xC2, 0xC3,
    };
    display.apply(format.data(), 0, static_cast<int>(format.size()));

    const std::vector<uint8_t> input = display.buildInput(0xF1);
    REQUIRE(input.size() == 6);
    CHECK(slice(input, 3, 3) == roundTrip("ABC"));

    // Unlike the zero-length bypass SBA above, an empty ordinary MDT field
    // means that the field itself is empty.  FSEDIT returns its option field
    // in precisely this form on Page Down.
    const std::vector<uint8_t> emptyReply = {0x02, 0x01, 0xF5, 0x11, 0x02, 0x01};
    const std::vector<uint8_t> expanded = display.expandModifiedInput(emptyReply);
    REQUIRE(expanded.size() == 6);
    CHECK(slice(expanded, 3, 3) == roundTrip("   "));
}

TEST_CASE("console display: omitted null-filled input fields are returned as blanks")
{
    host::ConsoleDisplay display(0, false);
    const std::vector<uint8_t> format = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00,
        // CATALOG clears the screen with nulls, then defines a defaulted
        // selection field and a wholly empty output-file field.
        0x11, 0x08, 0x38, 0x1D, 0x48, 0x20, 0x30, 0x00, 0x05,
        0xC1, 0xD3, 0xD3, 0x00, 0x00,
        0x11, 0x10, 0x42, 0x1D, 0x48, 0x20, 0x30, 0x00, 0x08,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    display.apply(format.data(), 0, static_cast<int>(format.size()));

    // A real Read-MDT reply contains only the field the operator changed;
    // the empty output-file field is omitted altogether.
    const std::vector<uint8_t> reply = {
        0x08, 0x3A, 0xF1, 0x11, 0x08, 0x39, 0xC1, 0xD3, 0xD3,
    };
    const std::vector<uint8_t> expanded = display.expandModifiedInput(reply);
    REQUIRE(expanded.size() == 16);
    CHECK(slice(expanded, 3, 5) == roundTrip("ALL  "));
    CHECK(slice(expanded, 8, 8) == roundTrip("        "));
}

TEST_CASE("console display: DisplayWrite/36 CREATE honors SOH and FCW resequencing")
{
    host::ConsoleDisplay display(0, false);
    //   SYSTEM  r2 c45 ffw=6820 attr=22 len=12  (bypass profile field)
    //   name    r5 c30 ffw=4820 attr=30 len=12
    //   subject r6 c30 ffw=4800 attr=30 len=35
    constexpr std::size_t formatLength = 167;
    std::vector<uint8_t> format;
    format.reserve(formatLength);
    // SOH clears the format table, so it leads the fields it heads.  SOH
    // starts the return at field 5.
    const std::vector<uint8_t> soh = {0x01, 0x03, 0x00, 0x00, 0x05};
    format.insert(format.end(), soh.begin(), soh.end());
    format.insert(format.end(), {0x11, 0x02, 0x2C, 0x1D, 0x68, 0x20, 0x22, 0x00, 0x0C});
    format.insert(format.end(), 12, 0x40);
    const std::vector<uint8_t> name = {0x11, 0x05, 0x1D, 0x1D, 0x48, 0x20, 0x30, 0x00, 0x0C};
    format.insert(format.end(), name.begin(), name.end());
    format.insert(format.end(), 12, 0x40);
    const std::vector<uint8_t> subject = {0x11, 0x06, 0x1D, 0x1D, 0x48, 0x00, 0x30, 0x00, 0x23};
    format.insert(format.end(), subject.begin(), subject.end());
    format.insert(format.end(), 35, 0x40);

    // Fields 4, 5 and 6.  SOH starts the return at field 5.  Field 6's
    // x'8001' FCW jumps back to field 1; fields 1-3 then proceed normally.
    // This is the chain used by CREATE DOCUMENT DESCRIPTION:
    //     5 -> 6 -> 1 -> 2 -> 3 -> 4 -> ...
    const std::vector<uint8_t> field4 = {0x11, 0x07, 0x1D, 0x1D, 0x48, 0x00, 0x80, 0x07, 0x30, 0x00, 0x19};
    format.insert(format.end(), field4.begin(), field4.end());
    format.insert(format.end(), 25, 0x40);
    const std::vector<uint8_t> field5 = {0x11, 0x08, 0x1D, 0x1D, 0x48, 0x20, 0x30, 0x00, 0x0C};
    format.insert(format.end(), field5.begin(), field5.end());
    format.insert(format.end(), 12, 0x40);
    const std::vector<uint8_t> field6 = {0x11, 0x09, 0x1D, 0x1D, 0x48, 0x20, 0x80, 0x01, 0x30, 0x00, 0x08};
    format.insert(format.end(), field6.begin(), field6.end());
    format.insert(format.end(), 8, 0x40);
    REQUIRE(format.size() == formatLength);
    display.apply(format.data(), 0, static_cast<int>(format.size()));

    // The operator reply as a real 5250 client sends it, trailing blanks
    // suppressed.
    const std::vector<uint8_t> reply = {
        0x06, 0x33, 0xF1,                                                  // cursor, AID Enter
        0x11, 0x02, 0x2D, 0xE2, 0xE8, 0xE2, 0xE3, 0xC5, 0xD4,              // r2c45 SYSTEM
        0x11, 0x05, 0x1E, 0xC8, 0xC5, 0xD3, 0xD3, 0xD6,                    // r5c30 HELLO
        0x11, 0x06, 0x1E,                                                  // r6c30 subject:
        0xC8, 0x85, 0x93, 0x93, 0x96, 0x6B, 0x40, 0xA6, 0x96, 0x99, 0x93, 0x84, 0x40,
        0x84, 0x96, 0x83, 0xA4, 0x94, 0x85, 0x95, 0xA3,                    // "Hello, world document"
    };
    std::vector<uint8_t> rec = display.expandModifiedInput(reply);

    REQUIRE(rec.size() > 3);
    CHECK(rec[0] == 0x06);
    CHECK(rec[1] == 0x33);
    CHECK(rec[2] == 0xF1);
    CHECK(slice(rec, 23, 12) == roundTrip("SYSTEM      "));
    CHECK(slice(rec, 35, 12) == roundTrip("HELLO       "));
    const std::string subj = roundTrip("Hello, world document");
    CHECK(slice(rec, 47, subj.size()) == subj);
}

namespace {

host::ConsoleDisplay decoded(const std::vector<uint8_t>& stream)
{
    host::ConsoleDisplay display(0, false);
    display.apply(stream);
    return display;
}

uint8_t cellAt(const host::ConsoleDisplay& display, int row, int col)
{
    return display.copyScreenBytes()[static_cast<std::size_t>((row - 1) * 80 + (col - 1))];
}

}  // namespace

TEST_CASE("console display: a null or a non-order control byte takes a cell")
{
    // C1 null C2 attribute C3 x'06' C4: seven cells, none dropped.
    host::ConsoleDisplay display = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01,
                                            0xC1, 0x00, 0xC2, 0x22, 0xC3, 0x06, 0xC4});
    const std::vector<uint8_t> want = {0xC1, 0x00, 0xC2, 0x22, 0xC3, 0x06, 0xC4};
    const std::vector<uint8_t> screen = display.copyScreenBytes();
    CHECK(std::vector<uint8_t>(screen.begin(), screen.begin() + 7) == want);

    // Write Error Code text too: the null keeps B in the third position.
    display.apply(std::vector<uint8_t>{0x04, 0x21, 0xC1, 0x00, 0xC2});
    std::string text = display.renderText();
    CHECK(text.substr(23 * 81, 3) == "A B");
}

TEST_CASE("console display: Clear Unit and Clear Unit Alternate leave nulls and home the cursor")
{
    host::ConsoleDisplay display = decoded({0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x02, 0xC1, 0x13, 0x05, 0x06});
    CHECK(display.cursorRow() == 5);
    CHECK(display.cursorCol() == 6);
    display.apply(std::vector<uint8_t>{0x04, 0x40});
    for (uint8_t b : display.copyScreenBytes()) REQUIRE(b == 0x00);
    CHECK(display.cursorRow() == 1);
    CHECK(display.cursorCol() == 1);

    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x02, 0xC1, 0x13, 0x05, 0x06});
    display.apply(std::vector<uint8_t>{0x04, 0x20, 0x00});
    for (uint8_t b : display.copyScreenBytes()) REQUIRE(b == 0x00);
    CHECK(display.cursorRow() == 1);

    // An input field over the cleared cells still reads back as blanks.
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x08, 0x11, 0x03, 0x01, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x03});
    CHECK(display.buildInput(0xF1) == std::vector<uint8_t>{0x03, 0x02, 0xF1, 0x40, 0x40, 0x40});
}

TEST_CASE("console display: WTD CC1 resets MDTs and nulls non-bypass fields")
{
    // Bypass field at 2,2 (len 2) and a non-bypass field at 3,2 (len 2), both
    // holding data.
    const std::vector<uint8_t> format = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00,
        0x11, 0x02, 0x01, 0x1D, 0x60, 0x00, 0x24, 0x00, 0x02, 0xC1, 0xC1,
        0x11, 0x03, 0x01, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x02, 0xC2, 0xC2,
    };
    auto modified = [&]() {
        host::ConsoleDisplay display = decoded(format);
        for (host::ConsoleField& f : display.fields()) f.mdt = true;
        return display;
    };
    auto mdtAt = [](const host::ConsoleDisplay& display, int row) {
        for (const host::ConsoleField& f : display.fields())
            if (f.row == row) return f.mdt;
        return false;
    };

    host::ConsoleDisplay none = modified();
    none.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x00});
    CHECK(mdtAt(none, 2));
    CHECK(mdtAt(none, 3));
    CHECK(cellAt(none, 3, 2) == 0xC2);

    host::ConsoleDisplay x40 = modified();
    x40.apply(std::vector<uint8_t>{0x04, 0x11, 0x40, 0x00});
    CHECK(mdtAt(x40, 2));
    CHECK_FALSE(mdtAt(x40, 3));
    CHECK(cellAt(x40, 3, 2) == 0xC2);

    host::ConsoleDisplay x60 = modified();
    x60.apply(std::vector<uint8_t>{0x04, 0x11, 0x60, 0x00});
    CHECK_FALSE(mdtAt(x60, 2));
    CHECK_FALSE(mdtAt(x60, 3));

    host::ConsoleDisplay x80 = modified();
    x80.apply(std::vector<uint8_t>{0x04, 0x11, 0x80, 0x00});
    CHECK(cellAt(x80, 2, 2) == 0xC1);   // bypass keeps its data
    CHECK(cellAt(x80, 3, 2) == 0x00);
    CHECK(cellAt(x80, 3, 3) == 0x00);
    CHECK(mdtAt(x80, 3));

    host::ConsoleDisplay x80clean = decoded(format);   // MDT off: nothing nulled
    x80clean.apply(std::vector<uint8_t>{0x04, 0x11, 0x80, 0x00});
    CHECK(cellAt(x80clean, 3, 2) == 0xC2);

    host::ConsoleDisplay xA0 = decoded(format);   // nulls regardless of MDT
    xA0.apply(std::vector<uint8_t>{0x04, 0x11, 0xA0, 0x00});
    CHECK(cellAt(xA0, 3, 2) == 0x00);
    CHECK(cellAt(xA0, 2, 2) == 0xC1);

    host::ConsoleDisplay xC0 = modified();
    xC0.apply(std::vector<uint8_t>{0x04, 0x11, 0xC0, 0x00});
    CHECK(cellAt(xC0, 3, 2) == 0x00);
    CHECK_FALSE(mdtAt(xC0, 3));
    CHECK(mdtAt(xC0, 2));

    host::ConsoleDisplay xE0 = modified();
    xE0.apply(std::vector<uint8_t>{0x04, 0x11, 0xE0, 0x00});
    CHECK(cellAt(xE0, 3, 2) == 0x00);
    CHECK(cellAt(xE0, 2, 2) == 0xC1);
    CHECK_FALSE(mdtAt(xE0, 2));
    CHECK_FALSE(mdtAt(xE0, 3));

    // The nulled field is returned to the guest as blanks.
    CHECK(xE0.buildInput(0xF1) == std::vector<uint8_t>{0x03, 0x02, 0xF1, 0xC1, 0xC1, 0x40, 0x40});
}

TEST_CASE("console display: Start of Header clears the format table")
{
    host::ConsoleDisplay display = decoded({0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x01, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x02});
    REQUIRE(display.fields().size() == 1);
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00,
                                       0x11, 0x05, 0x01, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x03});
    REQUIRE(display.fields().size() == 1);
    CHECK(display.fields()[0].row == 5);
}

TEST_CASE("console display: Roll validates its area and terminates")
{
    host::ConsoleDisplay display = decoded({0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01, 0xC1, 0x11, 0x02, 0x01, 0xC2});
    const std::vector<uint8_t> before = display.copyScreenBytes();
    // SC30-3533 15.25's parameter errors change nothing: top > bottom, a
    // bottom off the screen, both, and a count above bottom minus top.
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x81, 0x05, 0x02});
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x1F, 0x00, 0xFF});
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x9F, 0xFF, 0xFF});
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x02, 0x01, 0x02});
    CHECK(display.copyScreenBytes() == before);

    // A valid roll of lines 1-2 up one line.
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x01, 0x01, 0x02});
    CHECK(cellAt(display, 1, 1) == 0xC2);
    // And down one line.
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x81, 0x01, 0x02});
    CHECK(cellAt(display, 2, 1) == 0xC2);
}

TEST_CASE("console display: Roll's top and bottom operands are 1-based line numbers")
{
    // SC30-3533 section 15.25: bytes 2 and 3 are the line numbers of the top
    // and bottom lines of the area, a top line of zero is a parameter error
    // and the bottom line may be the last display line.
    host::ConsoleDisplay display = decoded({0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01, 0xC1, 0x11, 0x02, 0x01, 0xC2,
                                            0x11, 0x03, 0x01, 0xC3, 0x11, 0x17, 0x01, 0xD7, 0x11, 0x18, 0x01, 0xD8});
    const std::vector<uint8_t> before = display.copyScreenBytes();

    // Top line 0 is rejected, not read as the first row.
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x01, 0x00, 0x03});
    CHECK(display.copyScreenBytes() == before);

    // Lines 2..3 up one: line 3 moves to line 2, line 1 is outside the area,
    // and the vacated line 3 keeps its old contents (it is not cleared).
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x01, 0x02, 0x03});
    CHECK(cellAt(display, 1, 1) == 0xC1);
    CHECK(cellAt(display, 2, 1) == 0xC3);
    CHECK(cellAt(display, 3, 1) == 0xC3);

    // Bottom line 24 is the last display line and is inside the area.
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x81, 0x17, 0x18});
    CHECK(cellAt(display, 23, 1) == 0xD7);
    CHECK(cellAt(display, 24, 1) == 0xD7);
    // Bottom line 25 is past it: rejected.
    const std::vector<uint8_t> settled = display.copyScreenBytes();
    display.apply(std::vector<uint8_t>{0x04, 0x23, 0x81, 0x17, 0x19});
    CHECK(display.copyScreenBytes() == settled);
}

TEST_CASE("console display: Write Structured Field payloads are not painted")
{
    // The text-assist invite suffix after an ordinary write.
    host::ConsoleDisplay display = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01, 0xC1,
                                            0x04, 0xF3, 0x00, 0x08, 0xD9, 0x32, 0x00, 0x80, 0x00, 0x00});
    std::vector<uint8_t> screen = display.copyScreenBytes();
    CHECK(screen[0] == 0xC1);
    for (std::size_t i = 1; i < screen.size(); i++) REQUIRE(screen[i] == 0x00);

    // Several structured fields, each split by its own length, then a WTD.
    display.apply(std::vector<uint8_t>{0x04, 0xF3, 0x00, 0x05, 0xD9, 0x70, 0x00, 0x00, 0x04, 0xD9, 0x32,
                                       0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x02, 0xC2});
    screen = display.copyScreenBytes();
    CHECK(screen[0] == 0xC1);
    CHECK(screen[1] == 0xC2);
    for (std::size_t i = 2; i < screen.size(); i++) REQUIRE(screen[i] == 0x00);

    // A read command's control bytes are not cells either.
    display.apply(std::vector<uint8_t>{0x04, 0x52, 0x00, 0x00});
    CHECK(display.copyScreenBytes() == screen);
}

TEST_CASE("console display: a WTD without Insert Cursor homes the cursor")
{
    // Bypass field at 2,11 then a non-bypass field at 3,11: home is 3,11.
    host::ConsoleDisplay display = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x08,
                                            0x11, 0x02, 0x0A, 0x1D, 0x60, 0x00, 0x24, 0x00, 0x02,
                                            0x11, 0x03, 0x0A, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x02});
    CHECK(display.cursorRow() == 3);
    CHECK(display.cursorCol() == 11);

    // No non-bypass input field: row 1 column 1.
    host::ConsoleDisplay protectedOnly = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x0A, 0x1D, 0x20, 0x00, 0x02});
    CHECK(protectedOnly.cursorRow() == 1);
    CHECK(protectedOnly.cursorCol() == 1);

    // An IC address stands for later writes without IC until Clear Unit.
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x08, 0x13, 0x07, 0x08});
    display.setCursor(9, 9);
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x08, 0x11, 0x01, 0x01, 0xC1});
    CHECK(display.cursorRow() == 7);
    CHECK(display.cursorCol() == 8);

    // The command-42 record carries the response's own cursor regardless.
    const std::vector<uint8_t> expanded = display.expandModifiedInput({0x03, 0x0B, 0xF1});
    REQUIRE(expanded.size() == 7);
    CHECK(expanded[0] == 0x03);
    CHECK(expanded[1] == 0x0B);
}

TEST_CASE("console display: Start of Field writes the ending attribute, not on a redefinition")
{
    // An output field at 1,1 of length 5: the ending attribute is at 1,7.
    host::ConsoleDisplay display = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x01, 0x1D, 0x20, 0x00, 0x05});
    CHECK(cellAt(display, 1, 1) == 0x20);
    CHECK(cellAt(display, 1, 7) == 0x20);
    CHECK(cellAt(display, 1, 2) == 0x00);

    // Redefining the same field leaves what the guest wrote after it.
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x00, 0x11, 0x01, 0x07, 0xC1,
                                       0x11, 0x01, 0x01, 0x1D, 0x22, 0x00, 0x05});
    CHECK(cellAt(display, 1, 7) == 0xC1);
    CHECK(cellAt(display, 1, 1) == 0x22);
}

TEST_CASE("console display: an SBA to row 4 is not a command")
{
    // 11 04 11 is row 4 column 17; 13 04 11 an IC to it.
    host::ConsoleDisplay display = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x04, 0x11, 0xC1, 0x13, 0x04, 0x11});
    CHECK(cellAt(display, 4, 17) == 0xC1);
    CHECK(display.cursorRow() == 4);
    CHECK(display.cursorCol() == 17);
    std::vector<uint8_t> screen = display.copyScreenBytes();
    CHECK(std::count(screen.begin(), screen.end(), 0x00) == static_cast<long>(screen.size()) - 1);

    // Repeat to Address to row 4 column x'40' is not a Clear Unit.
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x00, 0x11, 0x04, 0x3E, 0x02, 0x04, 0x40, 0xC2});
    CHECK(cellAt(display, 4, 17) == 0xC1);
    CHECK(cellAt(display, 4, 62) == 0xC2);
    CHECK(cellAt(display, 4, 64) == 0xC2);
    CHECK(cellAt(display, 4, 65) == 0x00);
}

TEST_CASE("console display: nulls in a redrawn field reach expandModifiedInput in place")
{
    host::ConsoleDisplay display = decoded({0x04, 0x40, 0x04, 0x11, 0x00, 0x08,
                                            0x11, 0x05, 0x09, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x04, 0xC1, 0x00, 0x00, 0xC2});
    // The guest redraws the field's first two cells, a null among them.  A
    // null that took no cell would land C2's neighbour one cell early.
    display.apply(std::vector<uint8_t>{0x04, 0x11, 0x00, 0x08, 0x11, 0x05, 0x0A, 0xC3, 0x00});
    CHECK(cellAt(display, 5, 10) == 0xC3);
    CHECK(cellAt(display, 5, 11) == 0x00);
    CHECK(cellAt(display, 5, 13) == 0xC2);
    const std::vector<uint8_t> expanded = display.expandModifiedInput({0x05, 0x0A, 0xF1});
    CHECK(expanded == std::vector<uint8_t>{0x05, 0x0A, 0xF1, 0xC3, 0x40, 0x40, 0xC2});
}

TEST_CASE("console display: screenImage reproduces the screen, fields and cursor")
{
    host::ConsoleDisplay display(0, false);
    display.apply(std::vector<uint8_t>{
        0x04, 0x40, 0x04, 0x11, 0x00, 0x08,
        0x01, 0x03, 0x00, 0x00, 0x02,                            // resequence: start at field 2
        0x11, 0x01, 0x01, 0xC8, 0xC9, 0x00, 0x22, 0xC1,          // text, null, attribute
        0x11, 0x02, 0x01, 0x02, 0x02, 0x05, 0x11,                // RA with an order byte as fill
        0x11, 0x03, 0x05, 0x1D, 0x60, 0x00, 0x24, 0x00, 0x03, 0xC1, 0x00, 0xC2,   // bypass
        0x11, 0x04, 0x05, 0x1D, 0x40, 0x00, 0x80, 0x01, 0x24, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
        0x11, 0x18, 0x4F, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x05,    // wraps onto row 1
        0x13, 0x04, 0x06,
    });
    display.typeInto(4, 6, "AB");

    const std::vector<uint8_t> image = display.screenImage(true);
    REQUIRE(image.size() > 6);
    CHECK(std::vector<uint8_t>(image.begin(), image.begin() + 6) ==
          std::vector<uint8_t>{0x04, 0x40, 0x04, 0x11, 0x00, 0x08});
    CHECK(display.screenImage(false)[5] == 0x00);

    host::ConsoleDisplay copy = decoded(image);
    CHECK(copy.copyScreenBytes() == display.copyScreenBytes());
    CHECK(copy.cursorRow() == display.cursorRow());
    CHECK(copy.cursorCol() == display.cursorCol());
    REQUIRE(copy.fields().size() == display.fields().size());
    const std::vector<host::ConsoleField> a = display.inputFields(), b = copy.inputFields();
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); i++) {
        CHECK(a[i].row == b[i].row);
        CHECK(a[i].col == b[i].col);
        CHECK(a[i].length == b[i].length);
        // The image carries a field's current MDT in its FFW.
        CHECK((a[i].ffw & ~0x0800) == (b[i].ffw & ~0x0800));
        CHECK(a[i].attribute == b[i].attribute);
        CHECK(a[i].resequenceNext == b[i].resequenceNext);
        CHECK(a[i].mdt == b[i].mdt);
    }
    CHECK(copy.buildInput(0xF1) == display.buildInput(0xF1));
}

TEST_CASE("console display: screenImage addresses every field and writes no data straight after an SF")
{
    // The IPL SIGN ON shape: input fields on separate rows with label text
    // between them.  A 3477 (em34xx) does not advance the write address over
    // data that runs on from an SF the way this decoder does, so an image
    // that ran the screen straight through each SF packed every later field
    // against the one before it.  Each SF must sit behind its own SBA, and
    // what follows it must be another order, not data.
    host::ConsoleDisplay display = decoded({
        0x04, 0x40, 0x04, 0x11, 0x00, 0x08,
        0x11, 0x04, 0x37, 0x1D, 0x6E, 0x20, 0x27, 0x00, 0x09,
        0x11, 0x06, 0x37, 0x1D, 0x48, 0x20, 0x30, 0x00, 0x08,
        0x11, 0x08, 0x37, 0x1D, 0x68, 0x20, 0x27, 0x00, 0x04,
        0x11, 0x06, 0x0F, 0xE4, 0xA2, 0x85, 0x99, 0x40, 0xC9, 0xC4,   // "User ID"
        0x11, 0x06, 0x38, 0xC1, 0xC2,                                 // field content
        0x11, 0x16, 0x02, 0xC8, 0x85, 0x93, 0x97,                     // "Help"
        0x13, 0x06, 0x38,
    });
    const std::vector<uint8_t> image = display.screenImage(true);

    // Walk the orders after Clear Unit + WTD + CC.
    std::size_t i = 6;
    int sfs = 0;
    bool previousWasSba = false;
    int sbaRow = 0, sbaCol = 0;
    while (i < image.size()) {
        const uint8_t b = image[i];
        if (b == 0x01) {   // SOH
            i += 2 + image[i + 1];
            previousWasSba = false;
        } else if (b == 0x11) {   // SBA
            sbaRow = image[i + 1];
            sbaCol = image[i + 2];
            i += 3;
            previousWasSba = true;
        } else if (b == 0x1D) {   // SF
            CHECK(previousWasSba);
            const host::ConsoleField* f = nullptr;
            for (const host::ConsoleField& x : display.fields())
                if (x.row == sbaRow && x.col == sbaCol + 1) f = &x;
            CHECK(f != nullptr);
            std::size_t j = i + 1;
            if ((image[j] & 0xC0) == 0x40) j += 2;              // FFW
            while ((image[j] & 0xC0) == 0x80) j += 2;           // FCWs
            j += 3;                                             // attribute, length
            REQUIRE(j < image.size());
            CHECK((image[j] == 0x11 || image[j] == 0x13));      // SBA or IC, never data
            i = j;
            sfs++;
            previousWasSba = false;
        } else if (b == 0x02) {   // RA
            i += 4;
            previousWasSba = false;
        } else if (b == 0x13) {   // IC
            i += 3;
            previousWasSba = false;
        } else {
            i++;
            previousWasSba = false;
        }
    }
    CHECK(sfs == 3);

    host::ConsoleDisplay copy = decoded(image);
    CHECK(copy.copyScreenBytes() == display.copyScreenBytes());
    CHECK(copy.buildInput(0xF1) == display.buildInput(0xF1));
}

TEST_CASE("console display: text under a nondisplay attribute is not shown")
{
    // Every attribute byte with bits 5-7 on hides what follows it; none of
    // the others does.
    for (uint8_t a = 0x20; a <= 0x3F; a++)
        CHECK(host::ConsoleDisplay::isNonDisplayAttribute(a) == (a == 0x27 || a == 0x2F || a == 0x37 || a == 0x3F));
    CHECK_FALSE(host::ConsoleDisplay::isNonDisplayAttribute(0x00));
    CHECK_FALSE(host::ConsoleDisplay::isNonDisplayAttribute(0x47));

    for (uint8_t hidden : {uint8_t{0x27}, uint8_t{0x2F}, uint8_t{0x37}, uint8_t{0x3F}}) {
        host::ConsoleDisplay display(100, false);
        // Row 5: attribute, "SECRET", normal attribute, "SHOWN".  Row 6
        // carries no attribute of its own, so row 5's last one governs it.
        std::vector<uint8_t> s = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x05, 0x02, hidden};
        std::vector<uint8_t> secret = storage::Ebcdic::fromAscii("SECRET");
        s.insert(s.end(), secret.begin(), secret.end());
        s.push_back(0x20);
        std::vector<uint8_t> shown = storage::Ebcdic::fromAscii("SHOWN");
        s.insert(s.end(), shown.begin(), shown.end());
        s.insert(s.end(), {0x11, 0x06, 0x02});
        std::vector<uint8_t> after = storage::Ebcdic::fromAscii("STILL");
        s.insert(s.end(), after.begin(), after.end());
        // Row 7: hidden again, then a run on row 8 that inherits it.
        s.insert(s.end(), {0x11, 0x07, 0x02, hidden, 0x11, 0x08, 0x02});
        std::vector<uint8_t> pass = storage::Ebcdic::fromAscii("PASSWORD");
        s.insert(s.end(), pass.begin(), pass.end());
        display.apply(s);

        const std::vector<std::string>& log = display.log();
        auto logged = [&](const std::string& line) { return std::find(log.begin(), log.end(), line) != log.end(); };
        CHECK(logged("PUT 5,3 (nondisplay, 6 byte(s))"));
        CHECK(logged("PUT 5,10 'SHOWN'"));
        CHECK(logged("PUT 6,2 'STILL'"));
        CHECK(logged("PUT 8,2 (nondisplay, 8 byte(s))"));
        for (const std::string& line : log) {
            CHECK(line.find("SECRET") == std::string::npos);
            CHECK(line.find("PASSWORD") == std::string::npos);
        }
        CHECK(display.nonDisplayAt(5, 3));
        CHECK_FALSE(display.nonDisplayAt(5, 10));
        CHECK(display.nonDisplayAt(8, 2));
    }
}

TEST_CASE("console display: an input field with a nondisplay attribute reports it")
{
    host::ConsoleDisplay display(0, false);
    // SF at 8,56: FFW 4000, attribute x'27', length 8.
    display.apply(std::vector<uint8_t>{0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x08, 0x37, 0x1D, 0x40, 0x00, 0x27,
                                       0x00, 0x08});
    host::ConsoleField* f = display.fieldAt(8, 56);
    REQUIRE(f != nullptr);
    CHECK(f->nonDisplay());
    CHECK(display.nonDisplayAt(8, 56));
}

// Work station command 22 reads the modified fields in the Read MDT Fields
// shape.  The monitor console sends every input field positionally; only
// the fields that differ from the screen image (or carry an MDT) come back,
// each behind an SBA naming its first data position.
TEST_CASE("console display: a positional record becomes SBA + data per modified field")
{
    host::ConsoleDisplay display(0, false);
    const std::vector<uint8_t> format = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00,
        0x11, 0x06, 0x34, 0x1D, 0x40, 0x00, 0x20, 0x00, 0x0A,   // 6,53 length 10
        0x11, 0x07, 0x34, 0x1D, 0x40, 0x00, 0x27, 0x00, 0x0A,   // 7,53 length 10, nondisplay
    };
    display.apply(format.data(), 0, static_cast<int>(format.size()));

    std::vector<uint8_t> user = storage::Ebcdic::fromAscii("QSECOFR   ");
    std::vector<uint8_t> blanks(10, 0x40);
    std::vector<uint8_t> record = {0x07, 0x35, 0xF1};
    record.insert(record.end(), user.begin(), user.end());
    record.insert(record.end(), blanks.begin(), blanks.end());

    std::vector<uint8_t> expected = {0x07, 0x35, 0xF1, 0x11, 0x06, 0x35};
    expected.insert(expected.end(), user.begin(), user.end());
    CHECK(display.modifiedFieldsResponse(record) == expected);

    // Both typed: both come back, in format-table order.
    std::vector<uint8_t> password = storage::Ebcdic::fromAscii("PASSWORD  ");
    record.resize(3 + 10);
    record.insert(record.end(), password.begin(), password.end());
    expected.push_back(0x11);
    expected.push_back(0x07);
    expected.push_back(0x35);
    expected.insert(expected.end(), password.begin(), password.end());
    CHECK(display.modifiedFieldsResponse(record) == expected);

    // Nothing typed: cursor and AID only.
    CHECK(display.modifiedFieldsResponse({0x07, 0x35, 0xF1}) == std::vector<uint8_t>{0x07, 0x35, 0xF1});
    std::vector<uint8_t> unchanged = {0x06, 0x35, 0xF1};
    unchanged.insert(unchanged.end(), 20, 0x40);
    CHECK(display.modifiedFieldsResponse(unchanged) == std::vector<uint8_t>{0x06, 0x35, 0xF1});
}

TEST_CASE("console display: a Read MDT reply is already the command 22 shape")
{
    host::ConsoleDisplay display(0, false);
    const std::vector<uint8_t> format = {
        0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x06, 0x34, 0x1D, 0x40, 0x00, 0x20, 0x00, 0x0A,
    };
    display.apply(format.data(), 0, static_cast<int>(format.size()));
    const std::vector<uint8_t> reply = {0x06, 0x37, 0xF1, 0x11, 0x06, 0x35, 0xC1, 0xC2};
    CHECK(display.modifiedFieldsResponse(reply) == reply);
}
