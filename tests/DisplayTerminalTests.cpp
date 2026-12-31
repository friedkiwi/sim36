// The GUI's 5250 display (DisplayTerminal): what it draws and what it sends,
// alone and on a station backend.  The input records are those
// test/tn5250drive-replies.py expects of the test client.
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/VirtualWorkstation.h"
#include "Gui/DisplayTerminal.h"
#include "Host/StationBackend.h"
#include "Monitor/Tracer.h"
#include "Storage/Ebcdic.h"

using namespace sim36;
using gui::DisplayTerminal;
using Key = DisplayTerminal::Key;
using Color = DisplayTerminal::Color;
using Bytes = std::vector<uint8_t>;
using Opcode = host::WorkstationOpcode;
using Flags = host::WorkstationRecordFlags;

namespace {

Bytes text(const std::string& s) { return storage::Ebcdic::fromAscii(s); }

Bytes operator+(Bytes a, const Bytes& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Data begins at column 11 of the row.
Bytes field(uint8_t row, uint16_t ffw, uint8_t length)
{
    return {0x11, row, 10, 0x1D, static_cast<uint8_t>(ffw >> 8), static_cast<uint8_t>(ffw), 0x24, 0x00, length};
}

const Bytes kClearAndWrite = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08};
const Bytes kReadMdt = {0x04, 0x52, 0x00, 0x00};
const Bytes kReadFields = {0x04, 0x42, 0x00, 0x00};

struct Display {
    std::vector<host::WorkstationRecord> sent;
    int changes = 0;
    DisplayTerminal terminal{[this] { changes++; }};

    Display()
    {
        terminal.connect([this](const host::WorkstationRecord& r) { sent.push_back(r); });
    }
    void receive(Opcode opcode, const Bytes& data = {}) { terminal.receive({opcode, Flags::None, data}); }
    // Two input fields and a bypass field.
    void panel(const Bytes& read = kReadMdt)
    {
        receive(Opcode::PutGet, kClearAndWrite + field(5, 0x4000, 5) + field(6, 0x4000, 4) + field(7, 0x6000, 3) +
                                    text("BYP") + read);
    }
    void type(const std::string& s)
    {
        for (const char c : s) CHECK(terminal.type(static_cast<char32_t>(c)));
    }
    Bytes last() const { return sent.empty() ? Bytes{} : sent.back().data; }
    std::string row(int r, int from, int length) const
    {
        const DisplayTerminal::Picture p = terminal.picture();
        std::string s;
        for (int n = 0; n < length; n++)
            s += static_cast<char>(p.cells[static_cast<std::size_t>((r - 1) * p.cols + from - 1 + n)].character);
        return s;
    }
    int cursorRow() const { return terminal.picture().cursor / terminal.picture().cols + 1; }
    int cursorCol() const { return terminal.picture().cursor % terminal.picture().cols + 1; }
};

}  // namespace

TEST_CASE("display terminal: the records that answer each read command")
{
    Display d;
    CHECK(d.terminal.picture().inhibited);
    d.panel();
    CHECK_FALSE(d.terminal.picture().inhibited);
    d.type("AB");
    CHECK(d.row(5, 11, 5) == "AB   ");
    d.terminal.aid(0xF1);
    REQUIRE(d.sent.size() == 1);
    CHECK(d.sent[0].opcode == Opcode::PutGet);
    CHECK(d.sent[0].flags == Flags::None);
    CHECK(d.last() == Bytes{5, 13, 0xF1, 0x11, 5, 11} + text("AB"));
    CHECK(d.terminal.picture().inhibited);

    d.panel(kReadFields);
    d.type("AB");
    d.terminal.aid(0xF1);
    CHECK(d.last() == Bytes{5, 13, 0xF1} + text("AB       BYP"));
    // Without a modified field there is nothing after the AID.
    d.panel(kReadFields);
    d.terminal.aid(0xF1);
    CHECK(d.last() == Bytes{5, 11, 0xF1});
    // Nor for an AID that carries no data.
    d.panel();
    d.type("AB");
    d.terminal.aid(0xF6);
    CHECK(d.last() == Bytes{5, 13, 0xF6});

    d.panel();
    d.terminal.function(3);
    CHECK(d.last() == Bytes{5, 11, 0x33});
    d.panel();
    d.terminal.function(24);
    CHECK(d.last() == Bytes{5, 11, 0xBC});
}

TEST_CASE("display terminal: a key waits for its read, and a withdrawn read locks the keyboard")
{
    Display d;
    d.receive(Opcode::OutputOnly, kClearAndWrite + field(5, 0x4000, 5));
    d.type("X");
    d.terminal.aid(0xF1);
    CHECK(d.sent.empty());
    d.receive(Opcode::Invite);
    CHECK(d.last() == Bytes{5, 12, 0xF1, 0x11, 5, 11} + text("X"));

    d.panel();
    d.receive(Opcode::CancelInvite);
    CHECK(d.terminal.picture().inhibited);
    d.terminal.aid(0xF1);
    CHECK(d.sent.size() == 1);

    // The end of a session: the screen cleared, whatever was being read.
    d.panel();
    d.receive(Opcode::OutputOnly, {0x04, 0x40});
    CHECK(d.terminal.picture().inhibited);
}

TEST_CASE("display terminal: Attn and Sys Req go out whatever the keyboard's state")
{
    Display d;
    d.terminal.key(Key::Attention);
    d.terminal.key(Key::SystemRequest);
    REQUIRE(d.sent.size() == 2);
    CHECK(d.sent[0].opcode == Opcode::NoOperation);
    CHECK(d.sent[0].flags == Flags::Attention);
    CHECK(d.sent[1].flags == Flags::SystemRequest);
    CHECK(d.sent[1].data.empty());
}

TEST_CASE("display terminal: save, read and restore the screen")
{
    Display d;
    d.panel();
    d.type("AB");
    d.receive(Opcode::ReadScreen, {0x04, 0x62});
    REQUIRE(d.sent.size() == 1);
    REQUIRE(d.last().size() == 24 * 80);
    CHECK(d.last()[4 * 80 + 10] == text("A")[0]);

    d.receive(Opcode::SaveScreen, {0x04, 0x02});
    REQUIRE(d.sent.size() == 2);
    CHECK(d.sent[1].opcode == Opcode::SaveScreen);
    const Bytes image = d.last();
    CHECK(Bytes(image.begin(), image.begin() + 2) == Bytes{0x04, 0x12});

    d.receive(Opcode::PutGet, Bytes{0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x08} + kReadMdt);
    CHECK(d.terminal.picture().cols == 132);
    d.receive(Opcode::RestoreScreen, image);
    d.receive(Opcode::PutGet, kReadMdt);
    CHECK(d.terminal.picture().cols == 80);
    CHECK(d.row(5, 11, 2) == "AB");
    d.type("C");
    d.terminal.aid(0xF1);
    CHECK(d.last() == Bytes{5, 14, 0xF1, 0x11, 5, 11} + text("ABC"));

    // An image the core made for the console is a data stream.
    d.receive(Opcode::RestoreScreen, Bytes{0x04, 0x12} + kClearAndWrite + Bytes{0x11, 2, 2} + text("Host"));
    CHECK(d.row(2, 2, 4) == "Host");
}

TEST_CASE("display terminal: colours, and what is not to be seen")
{
    using Look = DisplayTerminal::Look;
    CHECK(DisplayTerminal::look(0x20) == Look());
    CHECK(DisplayTerminal::look(0x22).color == Color::White);
    CHECK(DisplayTerminal::look(0x25).underline);
    CHECK(DisplayTerminal::look(0x25).reverse);
    CHECK(DisplayTerminal::look(0x28).color == Color::Red);
    CHECK_FALSE(DisplayTerminal::look(0x28).blink);
    CHECK(DisplayTerminal::look(0x2A).blink);
    CHECK(DisplayTerminal::look(0x30).color == Color::Turquoise);
    CHECK(DisplayTerminal::look(0x32).color == Color::Yellow);
    CHECK(DisplayTerminal::look(0x32).separators);
    CHECK(DisplayTerminal::look(0x38).color == Color::Pink);
    CHECK(DisplayTerminal::look(0x3A).color == Color::Blue);
    for (const uint8_t hidden : Bytes{0x27, 0x2F, 0x37, 0x3F}) CHECK(DisplayTerminal::look(hidden).hidden);

    Display d;
    // A password field, then text on the next line.
    d.receive(Opcode::PutGet, kClearAndWrite + Bytes{0x11, 5, 10, 0x1D, 0x40, 0x00, 0x27, 0x00, 4} +
                                  Bytes{0x11, 6, 1, 0x22} + text("Next") + kReadMdt);
    d.type("PASS");
    CHECK(d.row(5, 11, 4) == "    ");
    CHECK(d.terminal.picture().cells[5 * 80 + 1].look.color == Color::White);
    CHECK(d.terminal.copy(4 * 80, 5 * 80 + 79) == u"\r\n Next");
    CHECK(d.terminal.copy(5 * 80 + 4, 5 * 80 + 1) == u"Next");
    d.terminal.aid(0xF1);
    CHECK(d.last() == Bytes{d.last()[0], d.last()[1], 0xF1, 0x11, 5, 11} + text("PASS"));
}

TEST_CASE("display terminal: an operator error covers the last line until Reset")
{
    Display d;
    d.receive(Opcode::PutGet,
              kClearAndWrite + Bytes{0x11, 24, 1, 0x3A} + text("Keys") + field(5, 0x4000, 5) + kReadMdt);
    d.terminal.pointTo(0);
    d.type("A");
    CHECK(d.terminal.picture().error);
    CHECK(d.terminal.picture().inhibited);
    CHECK(d.row(24, 2, 4) == "0005");
    CHECK(d.terminal.picture().cells[23 * 80 + 1].look.color == Color::White);
    d.terminal.key(Key::Reset);
    CHECK_FALSE(d.terminal.picture().inhibited);
    CHECK(d.row(24, 2, 4) == "Keys");
    CHECK(d.terminal.picture().cells[23 * 80 + 1].look.color == Color::Blue);
}

TEST_CASE("display terminal: Field Exit, the end of a field, the pointer and characters it has not")
{
    Display d;
    d.panel();
    d.type("ABC");
    d.terminal.pointTo(4 * 80 + 11);
    d.terminal.endOfField();
    CHECK(d.cursorCol() == 14);
    d.terminal.pointTo(4 * 80 + 11);
    d.terminal.key(Key::FieldExit);
    CHECK(d.row(5, 11, 5) == "A    ");
    CHECK(d.cursorRow() == 6);
    d.terminal.key(Key::Insert);
    CHECK(d.terminal.picture().inserting);
    d.terminal.pointTo(4 * 80 + 10);
    CHECK_FALSE(d.terminal.picture().inserting);
    CHECK(d.cursorRow() == 5);
    CHECK_FALSE(d.terminal.type(U'\u20AC'));
    CHECK_FALSE(d.terminal.type(U'\r'));
    CHECK(d.terminal.type(U'\u00E9'));
    CHECK(d.row(5, 11, 1) == "\xE9");
}

TEST_CASE("display terminal: paste goes into the fields and skips the rest")
{
    Display d;
    d.panel();
    d.terminal.paste(U"ABCDEFG\r\nHI");
    CHECK(d.row(5, 11, 7) == "ABCDE  ");
    CHECK(d.row(6, 11, 4) == "HI  ");
    CHECK_FALSE(d.terminal.picture().error);
    d.terminal.pointTo(4 * 80 + 10);
    d.terminal.paste(U"1\t2");
    CHECK(d.row(5, 11, 1) == "1");
    CHECK(d.row(6, 11, 2) == "2I");
}

TEST_CASE("display terminal: locked, no key does anything")
{
    Display d;
    d.panel();
    d.terminal.setLocked(true);
    CHECK(d.terminal.picture().locked);
    d.type("A");
    d.terminal.paste(U"B");
    d.terminal.aid(0xF1);
    d.terminal.key(Key::Attention);
    d.terminal.pointTo(0);
    CHECK(d.sent.empty());
    CHECK(d.row(5, 11, 1) == " ");
    CHECK(d.cursorRow() == 5);
    d.terminal.setLocked(false);
    d.type("A");
    CHECK(d.row(5, 11, 1) == "A");
}

namespace {

Bytes sized(Bytes field)
{
    field[0] = static_cast<uint8_t>(field.size() >> 8);
    field[1] = static_cast<uint8_t>(field.size());
    return field;
}

// WRITE TEXT SCREEN of one line on row 3 that ends the page, the cursor at
// its column `col`.
Bytes writeLetter(const std::string& s, uint8_t col)
{
    Bytes line = Bytes{0x00, 0x80, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x01, 0x20} + text(s) + Bytes{0x0C};
    line[0] = static_cast<uint8_t>(line.size());
    return sized(Bytes{0x00, 0x00, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x00, 0x00, 0x03, 0x00, col} + line);
}

const Bytes kReadText = {0x04, 0xF3, 0x00, 0x08, 0xD9, 0x32, 0x00, 0x80, 0x00, 0x00};

Bytes letter(const std::string& s, uint8_t col)
{
    return Bytes{0x04, 0x40, 0x04, 0xF3, 0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x50, 0x00, 0x10} +
           writeLetter(s, col) + Bytes{0x00, 0x07, 0xD9, 0x33, 0x00, 0xA7, 0x00} + kReadText;
}

}  // namespace

TEST_CASE("display terminal: a text screen is typed on")
{
    Display d;
    d.receive(Opcode::PutGet, letter("Letter", 8));
    CHECK(d.row(3, 2, 6) == "Letter");
    CHECK(d.cursorRow() == 3);
    CHECK(d.cursorCol() == 8);
    CHECK(d.terminal.picture().inserting);
    d.type("s");
    CHECK(d.row(3, 2, 7) == "Letters");
    d.terminal.pointTo(2 * 80 + 1);
    d.terminal.key(Key::Right);
    d.terminal.key(Key::Backspace);
    CHECK(d.row(3, 2, 7) == "etters ");
    d.terminal.endOfField();
    CHECK(d.cursorCol() == 8);
    d.terminal.key(Key::Dup);
    CHECK(d.terminal.picture().error);
    d.terminal.key(Key::Reset);
    CHECK(d.sent.empty());

    d.terminal.function(7);
    const Bytes answer = d.last();
    REQUIRE(answer.size() == 3 + 12 + 14 + 80 + 16);
    CHECK(Bytes(answer.begin(), answer.begin() + 3) == Bytes{3, 8, 0x37});
    CHECK(answer[6] == 0x32);
}

TEST_CASE("display terminal: a text screen answers an ordinary read with its lines too")
{
    Display d;
    d.receive(Opcode::PutGet, letter("", 2));
    d.receive(Opcode::PutGet, Bytes{0x04, 0x52, 0x00, 0x00});
    d.type("ab");
    d.terminal.function(7);
    const Bytes answer = d.last();
    REQUIRE(answer.size() == 3 + 12 + 14 + 80 + 16);
    CHECK(Bytes(answer.begin(), answer.begin() + 3) == Bytes{3, 4, 0x37});
}

TEST_CASE("display terminal: what is typed while the program splits a line comes after it")
{
    Display d;
    d.receive(Opcode::PutGet, letter("", 2));
    d.terminal.paste(U"one\r\ntwo");
    REQUIRE(d.sent.size() == 1);
    CHECK(d.last()[2] == 0xEF);
    CHECK(d.row(3, 2, 6) == "one   ");
    d.receive(Opcode::PutGet, Bytes{0x04, 0xF3} + writeLetter("", 2) + kReadText);
    CHECK(d.row(3, 2, 3) == "two");
    CHECK(d.cursorCol() == 5);

    // After a key of the operator's the keyboard is locked as ever.
    d.terminal.aid(0xF1);
    d.type("x");
    d.receive(Opcode::PutGet, Bytes{0x04, 0xF3} + writeLetter("two", 5) + kReadText);
    CHECK(d.row(3, 2, 4) == "two ");
}

TEST_CASE("display terminal: the text screen's functions for Cmd and a letter")
{
    Display d;
    CHECK_FALSE(d.terminal.textFunction('U'));
    d.receive(Opcode::PutGet, letter("", 2));
    CHECK(d.terminal.textFunction('U'));
    d.type("A");
    CHECK(d.terminal.textFunction('J'));
    d.type("B");
    const DisplayTerminal::Picture p = d.terminal.picture();
    CHECK(p.cells[2 * 80 + 2].look.underline);
    CHECK_FALSE(p.cells[2 * 80 + 4].look.underline);
    CHECK_FALSE(d.terminal.textFunction('Q'));

    // Bold and underline together.
    d.terminal.pointTo(2 * 80 + 1);
    CHECK(d.terminal.textFunction('B'));
    const DisplayTerminal::Look both = d.terminal.picture().cells[2 * 80 + 2].look;
    CHECK(both.underline);
    CHECK(both.color == DisplayTerminal::Color::White);

    // A control character's code is shown at the cursor, or everywhere.
    CHECK(d.terminal.textFunction('Y'));
    CHECK(d.terminal.picture().cells[2 * 80 + 2].code == 0);
    d.terminal.key(Key::Left);
    CHECK(d.terminal.picture().cells[2 * 80 + 2].code == 0x09);
    d.terminal.key(Key::Right);
    CHECK(d.terminal.textFunction('T'));
    CHECK(d.terminal.picture().cells[2 * 80 + 2].code == 0x09);
    CHECK(d.terminal.textFunction('T'));
    CHECK(d.terminal.picture().cells[2 * 80 + 2].code == 0);
    CHECK(d.terminal.textFunction('P'));
    REQUIRE_FALSE(d.sent.empty());
    CHECK(d.last()[2] == 0xE7);
}

TEST_CASE("display terminal: Read Immediate takes nothing from the operator")
{
    Display d;
    d.panel();
    d.receive(Opcode::ReadImmediate, {0x04, 0x72});
    CHECK(d.last() == Bytes{5, 11, 0});
    d.type("AB");
    d.receive(Opcode::ReadImmediate, {0x04, 0x72});
    CHECK(d.last() == Bytes{5, 13, 0} + text("AB       BYP"));
    CHECK_FALSE(d.terminal.picture().inhibited);
    d.terminal.aid(0xF1);
    CHECK(d.last() == Bytes{5, 13, 0xF1, 0x11, 5, 11} + text("AB"));

    d.receive(Opcode::PutGet, letter("", 2));
    d.type("ab");
    d.receive(Opcode::ReadImmediate, {0x04, 0x72});
    const Bytes now = d.last();
    d.terminal.function(7);
    const Bytes key = d.last();
    REQUIRE(now.size() == 3 + 12 + 14 + 80 + 16);
    CHECK(now[2] == 0);
    CHECK(Bytes(now.begin() + 3, now.end() - 16) == Bytes(key.begin() + 3, key.end() - 16));
}

TEST_CASE("display terminal: the console keeps what is typed, and the cursor, over Attn")
{
    monitor::Tracer trace;
    host::LocalTerminals stations(&trace);
    stations.sync({"0.0"});
    auto display = std::make_shared<DisplayTerminal>(nullptr);
    DisplayTerminal::attach(display, stations, "0.0");
    host::WorkstationBackend system("127.0.0.1", 0, "station 0.0", &trace, [] {});
    system.attachConsole();
    std::vector<host::MultiplexStationView> views(1);
    views[0].id = "0.0";
    views[0].backend = &system;
    stations.rebind(views);
    devices::VirtualWorkstation station(configuration::StationConfig{}, system, trace);

    // Attn, another screen and the saved one again.
    const auto attn = [&] {
        display->key(Key::Attention);
        REQUIRE(station.beginSaveScreen());
        Bytes image;
        REQUIRE(station.tryTakeSaveScreen(image));
        const Bytes menu = kClearAndWrite + field(22, 0x4000, 1) + kReadMdt;
        REQUIRE(station.outputDataWithInvite(menu.data(), 0, static_cast<int>(menu.size())));
        CHECK(display->picture().cells[2 * 80 + 1].character == u' ');
        CHECK(display->picture().cells[4 * 80 + 10].character == u' ');
        REQUIRE(station.restoreScreen(image.data(), 0, static_cast<int>(image.size())));
        for (const host::ConsoleDisplay* d : {system.console(), &station.deviceDisplay()})
            CHECK((d->cursorRow() - 1) * 80 + d->cursorCol() - 1 == display->picture().cursor);
    };

    const Bytes panel = kClearAndWrite + field(5, 0x4000, 5) + field(6, 0x4000, 4) + kReadMdt;
    REQUIRE(station.outputDataWithInvite(panel.data(), 0, static_cast<int>(panel.size())));
    CHECK(display->type(U'Q'));
    attn();
    CHECK(display->picture().cells[4 * 80 + 10].character == u'Q');
    CHECK(display->picture().cursor == 4 * 80 + 11);

    const Bytes page = letter("", 2);
    REQUIRE(station.outputDataWithInvite(page.data(), 0, static_cast<int>(page.size())));
    for (const char32_t c : {U'a', U'b'}) CHECK(display->type(c));
    attn();
    CHECK(display->picture().cells[2 * 80 + 1].character == u'a');
    CHECK(display->picture().cells[2 * 80 + 2].character == u'b');
    CHECK(display->picture().cursor == 2 * 80 + 3);
    // The program has not had the line: the next key brings it.
    REQUIRE(station.outputDataWithInvite(kReadText.data(), 0, static_cast<int>(kReadText.size())));
    display->function(7);
    Bytes answer;
    REQUIRE(station.tryTakeInput(answer));
    REQUIRE(answer.size() == 3 + 12 + 14 + 80 + 16);
    CHECK(Bytes(answer.begin() + 30, answer.begin() + 32) == text("ab"));
}

TEST_CASE("display terminal: on its station, across machines")
{
    monitor::Tracer trace;
    host::LocalTerminals stations(&trace);
    auto display = std::make_shared<DisplayTerminal>(nullptr);
    DisplayTerminal::attach(display, stations, "0.2");
    CHECK_FALSE(display->connected());
    stations.sync({"0.0", "0.2"});
    DisplayTerminal::attach(display, stations, "0.2");
    CHECK(display->connected());
    auto console = std::make_shared<DisplayTerminal>(nullptr);
    DisplayTerminal::attach(console, stations, "0.0");
    const Bytes panel = kClearAndWrite + field(5, 0x4000, 5);
    for (int machine = 0; machine < 2; machine++) {
        CAPTURE(machine);
        host::WorkstationBackend system("127.0.0.1", 0, "station 0.0", &trace, [] {});
        system.attachConsole();
        host::WorkstationBackend station("127.0.0.1", 0, "station 0.2", &trace, [] {});
        std::vector<host::MultiplexStationView> views(2);
        views[0].id = "0.0";
        views[0].backend = &system;
        views[1].id = "0.2";
        views[1].backend = &station;
        stations.rebind(views);
        const Bytes put = panel + kReadMdt;
        for (host::WorkstationBackend* to : {&system, &station}) {
            DisplayTerminal& on = to == &system ? *console : *display;
            REQUIRE(to->sendPut(put.data(), 0, static_cast<int>(put.size()), true));
            CHECK(on.type(U'Q'));
            on.aid(0xF1);
            Bytes answer;
            REQUIRE(to->tryTakeInput(answer));
            CHECK(answer == Bytes{5, 12, 0xF1, 0x11, 5, 11} + text("Q"));
        }
        REQUIRE(station.sendSaveScreen());
        Bytes image;
        REQUIRE(station.tryTakeSaveScreen(image));
        REQUIRE(station.sendRestoreScreen(image.data(), 0, static_cast<int>(image.size())));
        CHECK(display->picture().cells[4 * 80 + 10].character == u'Q');
        REQUIRE(station.sendReadScreen());
        REQUIRE(station.tryTakeReadScreen(image));
        CHECK(image.size() == 24 * 80);
        REQUIRE(station.setMessageWaiting(true));
        CHECK(display->picture().messageWaiting);
        stations.reclaim();
    }
    stations.sync({"0.0"});
    CHECK_FALSE(display->connected());
    CHECK(console->connected());
}
