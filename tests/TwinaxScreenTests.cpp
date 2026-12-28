// The controller's screen and keyboard (TwinaxScreen): the data stream, the
// field rules of IBM SC30-3533, and the operator errors of GA27-3960.
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "Devices/TwinaxScreen.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Storage/Ebcdic.h"

using sim36::devices::TwinaxScreen;
using Station = sim36::processors::microcode::TwinaxDisplayStation;
using Bytes = std::vector<uint8_t>;

namespace {

Bytes text(const std::string& s) { return sim36::storage::Ebcdic::fromAscii(s); }

Bytes operator+(Bytes a, const Bytes& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

struct Operator {
    TwinaxScreen screen;

    // Clear Unit, Write To Display, the orders, and a read.
    void panel(const Bytes& orders, uint8_t cc2 = 0x08)
    {
        write(Bytes{0x04, 0x40, 0x04, 0x11, 0x00, cc2} + orders);
        screen.beginRead();
    }
    void write(const Bytes& stream) { screen.apply(stream.data(), static_cast<int>(stream.size())); }
    void press(const std::string& key)
    {
        Bytes codes;
        REQUIRE(Station::keyCodes(key, codes));
        for (const uint8_t c : codes) screen.key(c);
    }
    void type(const std::string& s)
    {
        for (const char c : s) {
            Bytes codes;
            REQUIRE(Station::scanCodesForChar(c, codes));
            // The key table gives a capital as its bare key.
            const bool capital = c >= 'A' && c <= 'Z';
            if (capital) screen.key(Station::kShiftMake);
            for (const uint8_t code : codes) screen.key(code);
            if (capital) screen.key(Station::kShiftBreak);
        }
    }
    std::string row(int r) const
    {
        std::string s;
        for (int c = 0; c < screen.cols(); c++) {
            const uint8_t b = screen.shown(r * screen.cols() + c);
            s += b < 0x40 ? std::string(" ") : sim36::storage::Ebcdic::toAscii(&b, 1);
        }
        return s;
    }
    int cell(int r, int c) const { return screen.cells()[static_cast<std::size_t>((r - 1) * screen.cols() + c - 1)]; }
    // The error number on the error line, or "" when there is none.
    std::string error() const { return screen.inError() ? row(screen.rows() - 1).substr(1, 4) : ""; }
    Bytes read()
    {
        const auto in = screen.takeInput();
        return in ? in->modified : Bytes{};
    }
};

// SBA to row 5, column 10, then a field there of this FFW and length: its
// data begins at column 11.
Bytes field(uint16_t ffw, uint8_t length, uint8_t row = 5)
{
    return {0x11, row, 10, 0x1D, static_cast<uint8_t>(ffw >> 8), static_cast<uint8_t>(ffw), 0x24, 0x00, length};
}

}  // namespace

TEST_CASE("twinax screen: a panel is painted and its input field read back")
{
    Operator o;
    CHECK(o.screen.inhibited());
    o.panel(Bytes{0x11, 2, 5} + text("Name") + field(0x4000, 8));
    CHECK_FALSE(o.screen.inhibited());
    CHECK(o.row(1).substr(4, 4) == "Name");
    CHECK(o.cell(5, 10) == 0x24);
    CHECK(o.cell(5, 19) == 0x20);   // the attribute that ends the field
    CHECK(o.screen.cursor() == 4 * 80 + 10);

    o.type("Ab1");
    CHECK(o.screen.cursor() == 4 * 80 + 13);
    o.press("Enter");
    CHECK(o.screen.inhibited());
    CHECK_FALSE(o.screen.reading());
    CHECK(o.read() == Bytes{5, 14, 0xF1, 0x11, 5, 11} + text("Ab1"));
}

TEST_CASE("twinax screen: every field at its full length, and an unmodified screen")
{
    Operator o;
    o.panel(field(0x4000, 4) + field(0x4000, 3, 7));
    o.type("x");
    o.press("Enter");
    const auto in = o.screen.takeInput();
    REQUIRE(in);
    CHECK(in->all == Bytes{5, 12, 0xF1} + text("x      "));
    CHECK(in->hasFields());

    o.panel(field(0x4000, 4));
    o.press("Enter");
    CHECK(o.read() == Bytes{5, 11, 0xF1});
}

TEST_CASE("twinax screen: command keys the header masks return no data")
{
    Operator o;
    // Start of Header with PF3's switch on.
    const Bytes header = {0x01, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04};
    o.panel(header + field(0x4000, 4));
    o.type("a");
    o.press("PF3");
    CHECK(o.read() == Bytes{5, 12, 0x33});
    o.panel(header + field(0x4000, 4));
    o.type("a");
    o.press("PF15");
    CHECK(o.read() == Bytes{5, 12, 0xB3, 0x11, 5, 11} + text("a"));
}

TEST_CASE("twinax screen: keys while the keyboard is locked are lost, a request is not")
{
    Operator o;
    o.write(Bytes{0x04, 0x40, 0x04, 0x11, 0x00, 0x00} + field(0x4000, 4));
    o.type("a");
    CHECK(o.cell(5, 11) == 0x00);
    o.press("Attn");
    CHECK(o.screen.takeRequest() == TwinaxScreen::Request::Attention);
    CHECK(o.screen.takeRequest() == TwinaxScreen::Request::None);
}

TEST_CASE("twinax screen: an AID pressed before the read waits for it")
{
    Operator o;
    o.write(Bytes{0x04, 0x40, 0x04, 0x11, 0x00, 0x08} + field(0x4000, 4));
    o.type("a");
    o.press("Enter");
    CHECK_FALSE(o.screen.takeInput());
    o.screen.beginRead();
    CHECK(o.read() == Bytes{5, 12, 0xF1, 0x11, 5, 11} + text("a"));
}

TEST_CASE("twinax screen: operator errors show on the error line until Reset")
{
    Operator o;
    o.panel(Bytes{0x11, 24, 2} + text("bottom") + field(0x4300, 4));
    o.type("a");
    CHECK(o.error() == "0009");
    CHECK(o.screen.inhibited());
    o.type("1");
    CHECK(o.cell(5, 11) == 0x00);
    o.press("Reset");
    CHECK(o.error().empty());
    CHECK(o.row(23).substr(1, 6) == "bottom");
    o.type("1");
    CHECK(o.cell(5, 11) == 0xF1);
    o.press("Up");
    o.type("1");
    CHECK(o.error() == "0005");
}

TEST_CASE("twinax screen: Write Error Code shows the program's message")
{
    Operator o;
    o.panel(field(0x4000, 4));
    o.press("Enter");
    REQUIRE(o.screen.takeInput());
    o.write(Bytes{0x04, 0x21, 0x13, 5, 12, 0x22} + text("Wrong"));
    CHECK(o.row(23).substr(1, 5) == "Wrong");
    CHECK(o.screen.cursor() == 4 * 80 + 11);
    CHECK(o.screen.inhibited());
    o.press("Reset");
    CHECK_FALSE(o.screen.inhibited());
}

TEST_CASE("twinax screen: right-adjusted, signed and mandatory fields")
{
    Operator o;
    SUBCASE("Field Exit adjusts with zeros")
    {
        o.panel(field(0x4305, 5) + field(0x4000, 2, 6));
        o.type("42");
        o.press("Enter");
        CHECK(o.error() == "0020");
        o.press("Reset");
        o.press("FieldExit");
        CHECK(o.screen.cursor() == 5 * 80 + 10);
        o.press("Enter");
        CHECK(o.read() == Bytes{6, 11, 0xF1, 0x11, 5, 11} + text("00042"));
    }
    SUBCASE("a full field needs its exit key")
    {
        o.panel(field(0x4306, 2) + field(0x4000, 2, 6));
        o.type("42");
        o.type("1");
        CHECK(o.error() == "0018");
        o.press("Reset");
        o.press("FieldExit");
        CHECK(o.cell(5, 11) == 0xF4);
        CHECK(o.cell(5, 12) == 0xF2);
    }
    SUBCASE("Field- signs a signed field")
    {
        o.panel(field(0x4700, 5));
        o.type("a");
        CHECK(o.error() == "0010");
        o.press("Reset");
        o.type("12");
        o.screen.key(0x4E);
        o.press("Enter");
        CHECK(o.read() == Bytes{5, 11, 0xF1, 0x11, 5, 11, 0x40, 0x40, 0xF1, 0xD2});
    }
    SUBCASE("mandatory entry and mandatory fill")
    {
        o.panel(field(0x4008, 3) + field(0x4007, 3, 6));
        o.press("Enter");
        CHECK(o.error() == "0007");
        o.press("Reset");
        o.type("a");
        o.press("Tab");
        o.type("b");
        o.press("Enter");
        CHECK(o.error() == "0014");
    }
}

TEST_CASE("twinax screen: insert, delete, erase input, dup and tabs")
{
    Operator o;
    o.panel(field(0x5000, 5) + field(0x4000, 3, 6));
    o.type("ac");
    o.press("Left");
    o.press("Insert");
    CHECK(o.screen.inserting());
    o.type("b");
    CHECK(Bytes(o.screen.cells().begin() + 330, o.screen.cells().begin() + 333) == text("abc"));
    o.press("Tab");
    CHECK(o.error() == "0013");
    o.press("Reset");
    CHECK_FALSE(o.screen.inserting());
    o.screen.key(0x6D);
    o.press("Delete");
    CHECK(Bytes(o.screen.cells().begin() + 330, o.screen.cells().begin() + 332) == text("bc"));
    o.press("Tab");
    CHECK(o.screen.cursor() == 5 * 80 + 10);
    o.press("Backtab");
    CHECK(o.screen.cursor() == 4 * 80 + 10);
    o.press("Dup");
    CHECK(o.cell(5, 11) == 0x1C);
    CHECK(o.cell(5, 15) == 0x1C);
    o.press("EraseInput");
    CHECK(o.cell(5, 11) == 0x00);
}

TEST_CASE("twinax screen: automatic enter and monocase")
{
    Operator o;
    o.panel(field(0x40A0, 2));
    o.type("ab");
    CHECK(o.read() == Bytes{5, 11, 0x3F, 0x11, 5, 11} + text("AB"));
}

TEST_CASE("twinax screen: 27 x 132, roll and repeat")
{
    Operator o;
    o.write(Bytes{0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x00, 0x11, 3, 1} + text("third") + Bytes{0x11, 27, 1, 0x02, 27, 132, 0x60});
    CHECK(o.screen.wide());
    CHECK(o.row(26) == std::string(132, '-'));
    o.write({0x04, 0x23, 0x02, 1, 10});
    CHECK(o.row(0).substr(0, 5) == "third");
    o.write({0x04, 0x40});
    CHECK_FALSE(o.screen.wide());
}

TEST_CASE("twinax screen: a saved screen comes back whole, and nothing else does")
{
    Operator o;
    o.panel(Bytes{0x11, 2, 5} + text("Saved") + field(0x4000, 8));
    o.type("ab");
    const Bytes saved = o.screen.save();
    CHECK(saved[0] == 0x04);
    CHECK(saved[1] == 0x12);
    CHECK(saved.size() < 400);
    o.panel(Bytes{0x11, 2, 5} + text("Help"));

    REQUIRE(o.screen.restore(saved.data(), static_cast<int>(saved.size())));
    CHECK(o.row(1).substr(4, 5) == "Saved");
    CHECK(o.screen.cursor() == 4 * 80 + 12);
    o.screen.beginRead();
    o.type("c");
    o.press("Enter");
    CHECK(o.read() == Bytes{5, 14, 0xF1, 0x11, 5, 11} + text("abc"));

    for (std::size_t n = 0; n < saved.size(); n += 7)
        CHECK_FALSE(o.screen.restore(saved.data(), static_cast<int>(n)));
    CHECK_FALSE(o.screen.restore(Bytes{0x04, 0x12, 0x00, 0x04, 0x11, 0x00}.data(), 6));
}

TEST_CASE("twinax screen: the Enhanced keyboard's codes")
{
    Operator o;
    o.screen.setKeyboard(0x82);
    o.panel(field(0x4000, 8));
    for (const uint8_t code : {0x1C, 0x9C, 0x12, 0x32, 0xB2, 0x92, 0x1E}) o.screen.key(static_cast<uint8_t>(code));
    o.screen.key(0x58);
    CHECK(o.read() == Bytes{5, 14, 0xF1, 0x11, 5, 11} + text("aB2"));
}

TEST_CASE("twinax screen: one-cell fields, also in the screen's last cell")
{
    constexpr uint8_t kFieldMinus = 0x4E;
    struct Case {
        uint16_t ffw;
        uint8_t minus;   // the cell after "5" and Field-, 0: refused
    };
    for (const Case c : {Case{0x5740, 0xD5}, Case{0x5705, 0xD5}, Case{0x5340, 0xD5}, Case{0x5305, 0xD5}, Case{0x5540, 0xD5},
                         Case{0x5047, 0x00}, Case{0x5747, 0xD5}})
        for (const uint8_t col : {uint8_t{10}, uint8_t{79}}) {
            CAPTURE(c.ffw);
            CAPTURE(col);
            const uint8_t row = 24, at = static_cast<uint8_t>(col + 1);
            const Bytes one = {0x11, row, col, 0x1D, static_cast<uint8_t>(c.ffw >> 8), static_cast<uint8_t>(c.ffw), 0x24, 0, 1};
            const auto start = [&](Operator& o) {
                o.panel(one);
                REQUIRE(o.screen.cursor() == 23 * 80 + col);
            };
            const auto answer = [&](Operator& o) {
                o.press("Reset");
                o.press("Enter");
                if (o.screen.inError()) {   // typed and not exited
                    o.press("Reset");
                    o.press("FieldExit");
                    o.press("Enter");
                }
                return o.screen.takeInput();
            };
            Operator o;
            start(o);
            o.type("5");
            CHECK(o.cell(row, at) == 0xF5);
            o.press("Backspace");
            o.press("Right");
            o.screen.key(0x6D);
            o.type("5");
            o.screen.key(kFieldMinus);
            if (c.minus == 0) CHECK(o.error() == "0016");
            auto in = answer(o);
            REQUIRE(in);
            REQUIRE(in->all.size() == 4);
            CHECK(in->all[3] == (c.minus == 0 ? 0xF5 : c.minus));
            REQUIRE(in->modified.size() == 7);
            CHECK(in->modified[6] == in->all[3]);

            // Nothing typed: Field- has no digit to sign.
            start(o);
            o.screen.key(kFieldMinus);
            CHECK(o.error() == (c.minus == 0 ? "0016" : "0026"));
            o.press("Reset");
            o.press("FieldPlus");
            REQUIRE(answer(o));

            start(o);
            o.press("Dup");
            CHECK(o.cell(row, at) == 0x1C);
            o.press("Delete");
            CHECK(o.cell(row, at) == 0x00);
            o.press("Insert");
            o.type("5");
            CHECK(o.error() == "0012");
            REQUIRE(answer(o));

            // A minus the program put there itself.
            o.panel(one + Bytes{0x11, row, at, 0x60});
            o.press("Enter");
            in = o.screen.takeInput();
            REQUIRE(in);
            CHECK(in->all == Bytes{row, at, 0xF1, 0x60});
        }
}

TEST_CASE("twinax screen: a field of no length is none")
{
    Operator o;
    o.panel(Bytes{0x11, 24, 80, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x00});
    CHECK(o.screen.fields().empty());
    o.press("Backspace");
    CHECK(o.screen.cursor() == 24 * 80 - 1);
}
