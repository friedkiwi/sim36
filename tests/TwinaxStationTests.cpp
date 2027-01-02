// The twinax display station (the console below the work station
// controller's twinax adapter) driven through its station interface with
// command sequences of our own, and shown through the console attachment.
//
// The last case replays a station frame log given by SIM36_TWINAX_REPLAY and
// compares the screen with SIM36_TWINAX_SCREEN.  Such logs are derived from
// IBM's controller code, so they live in private scratch, never here; without
// the variables the case says SKIP and passes.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define SIM36_DUP _dup
#define SIM36_DUP2 _dup2
#define SIM36_CLOSE _close
#define SIM36_FILENO _fileno
#else
#include <unistd.h>
#define SIM36_DUP dup
#define SIM36_DUP2 dup2
#define SIM36_CLOSE close
#define SIM36_FILENO fileno
#endif

#include "Configuration/EmulatorConfig.h"
#include "Host/StationBackend.h"
#include "Machine/Machine.h"
#include "Machine/TwinaxDisplayHost.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/Tracer.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/TwinaxAdapter.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Processors/Microcode/TwinaxStation.h"
#include "Storage/Ebcdic.h"
#include "TempPath.h"

using sim36::processors::microcode::TwinaxCabling;
using sim36::processors::microcode::TwinaxDisplayStation;
using sim36::processors::microcode::TwinaxFrame;
using Station = TwinaxDisplayStation;

namespace {

std::vector<uint8_t> ebcdic(const std::string& text) { return sim36::storage::Ebcdic::fromAscii(text); }

std::vector<uint8_t> msg(std::initializer_list<uint8_t> bytes) { return std::vector<uint8_t>(bytes); }

std::vector<uint8_t> loadAddress(int row, int col)
{
    const int p = row * Station::kCols + col;
    return msg({Station::kLoadAddressCounter, static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p & 0xFF)});
}

std::vector<uint8_t> load(uint8_t command, int row, int col)
{
    const int p = row * Station::kCols + col;
    return msg({command, static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p & 0xFF)});
}

// Write Data and Load Cursor: the count, then the characters.
// Write Data and Load Cursor for each byte, with a count of one, queued in
// one message.
std::vector<uint8_t> writeData(const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> m;
    for (uint8_t b : data) m.insert(m.end(), {Station::kWriteDataLoadCursor, 0x01, b});
    return m;
}

void ready(Station& s)
{
    s.receive(msg({Station::kSetMode, 0x00}));
    s.receive(msg({Station::kEndOfQueue}));
}

void writeText(Station& s, int row, int col, const std::string& text)
{
    s.receive(loadAddress(row, col));
    s.receive(writeData(ebcdic(text)));
    s.receive(msg({Station::kEndOfQueue}));
}

std::string rtrim(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    return s;
}

std::vector<std::string> trimmedLines(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) out.push_back(rtrim(line));
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

const char* env(const char* name)
{
    const char* v = std::getenv(name);
    return v != nullptr && *v != '\0' ? v : nullptr;
}

namespace fs = std::filesystem;

std::string output(const std::function<void()>& f)
{
    static int serial = 0;
    const fs::path path = fs::temp_directory_path() / ("sim36-twinax-out-" + sim36::test::processTag() + "-" + std::to_string(serial++) + ".txt");
    std::fflush(stdout);
    const int saved = SIM36_DUP(SIM36_FILENO(stdout));
    std::FILE* file = std::fopen(path.string().c_str(), "wb");
    REQUIRE(file != nullptr);
    SIM36_DUP2(SIM36_FILENO(file), SIM36_FILENO(stdout));
    std::fclose(file);
    f();
    std::fflush(stdout);
    SIM36_DUP2(saved, SIM36_FILENO(stdout));
    SIM36_CLOSE(saved);
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    fs::remove(path, ec);
    return text;
}

// A 5362 with the given CSP type and a console at 0.0; on the microcode CSP
// its ROS is a file of fill words (nothing of IBM's), and nothing runs.
struct ConsoleMachine {
    fs::path dir;
    sim36::configuration::EmulatorConfig cfg;
    std::unique_ptr<sim36::machine::Machine> machine;
    std::unique_ptr<sim36::monitor::MonitorCli> cli;

    // `displays`: more display stations, by port and address.
    explicit ConsoleMachine(const std::string& cspType, const std::vector<std::pair<int, int>>& displays = {},
                            int twx1Bus = -1)
    {
        dir = fs::temp_directory_path() / ("sim36-twinax-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir);
        const fs::path volume = dir / "volume.img";
        {
            std::ofstream out(volume, std::ios::binary);
            for (int i = 0; i < 64 * 256; i++) out.put('\0');
        }
        const fs::path ros = dir / "ros.bin";
        {
            std::ofstream out(ros, std::ios::binary);
            for (int i = 0; i < 4096; ++i) {
                out.put(static_cast<char>(sim36::processors::microcode::ControlStore::kFill >> 8));
                out.put(static_cast<char>(sim36::processors::microcode::ControlStore::kFill & 0xFF));
            }
        }
        cfg.volumePath = volume.string();
        cfg.volumeOverlay = true;
        cfg.volumeReadOnly = true;
        cfg.stationMultiplex = false;
        cfg.model = "5362";
        cfg.cspType = cspType;
        cfg.firmwarePaths["5362"] = ros.string();
        sim36::configuration::StationConfig console;
        console.role = "console";
        cfg.stations = {console};
        if (twx1Bus >= 0) cfg.twx1[static_cast<std::size_t>(twx1Bus)].port = 1;   // nothing listens here
        for (const auto& [port, address] : displays) {
            sim36::configuration::StationConfig display;
            display.role = "display";
            display.port = port;
            display.address = address;
            cfg.stations.push_back(display);
        }
        machine = std::make_unique<sim36::machine::Machine>(cfg);
        cli = std::make_unique<sim36::monitor::MonitorCli>(*machine);
    }
    ~ConsoleMachine()
    {
        cli.reset();
        machine.reset();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    ConsoleMachine(const ConsoleMachine&) = delete;
    ConsoleMachine& operator=(const ConsoleMachine&) = delete;

    std::string run(const std::vector<std::string>& a)
    {
        return output([&] { cli->executeTokens(a); });
    }
};

struct ConsoleFixture {
    sim36::monitor::Tracer trace;
    sim36::host::WorkstationBackend backend{"127.0.0.1", 0, "station 0.0", &trace, [] {}};
    Station station;
    ConsoleFixture() { backend.attachConsole(); }
};

}  // namespace

TEST_CASE("twinax station: a powered-on display answers a poll with power-on exception status")
{
    Station s(0);
    CHECK(s.present());
    const std::vector<TwinaxFrame> answer = s.receive(msg({Station::kPoll}));
    REQUIRE(answer.size() == 1);
    CHECK(answer[0].data == (Station::kExceptionPowerOn << 1));
    // The one frame carries the end-of-message address.
    CHECK(answer[0].address == 7);
    CHECK(s.polls() == 1);

    // Set Mode clears it, and the next poll reads all clear.  From Set Mode
    // on, a poll answer has a second frame: the key (00, none) with the
    // end-of-message address.
    s.receive(msg({Station::kSetMode, 0x00}));
    CHECK(s.exceptionStatus() == 0);
    CHECK(s.receive(msg({Station::kPoll})) == std::vector<TwinaxFrame>{{Station::kStatusAlternate, 0}, {0x00, 7}});

    // A station elsewhere on the cable answers with its own address in
    // the status frame once its mode is set.
    Station other(5);
    ready(other);
    CHECK(other.receive(msg({Station::kAcknowledge}))[0].address == 5);
}

TEST_CASE("twinax station: acknowledge with modifier bit 40 is answered as acknowledge")
{
    Station s(3);
    const std::vector<TwinaxFrame> answer = s.receive(msg({Station::kAcknowledgeModified}));
    REQUIRE(answer.size() == 1);
    CHECK(answer[0].data == ((Station::kExceptionPowerOn << 1) | Station::kStatusResponseLevel));
    CHECK(answer[0].address == 7);
    CHECK(s.polls() == 1);
    CHECK(s.unmodelledCounts().empty());
}

TEST_CASE("twinax station: every answer to an acknowledge changes the response level; a poll does not")
{
    Station s;
    ready(s);
    auto level = [&](uint8_t command) { return (s.receive(msg({command}))[0].data & Station::kStatusResponseLevel) != 0; };
    const bool first = level(Station::kAcknowledge);
    CHECK(level(Station::kAcknowledge) != first);
    CHECK(level(Station::kPoll) != first);
    CHECK(level(Station::kPoll) != first);
    CHECK(level(Station::kAcknowledge) == first);
}

TEST_CASE("twinax station: poll with modifier bit 40 is answered as a poll")
{
    Station s(2);
    // Before Set Mode: the status frame alone.
    CHECK(s.receive(msg({Station::kPollModified})).size() == 1);
    ready(s);
    // After it: two frames, as for 10; a key waiting shows as outstanding
    // and waits for an acknowledge.
    CHECK(s.receive(msg({Station::kPollModified})) == std::vector<TwinaxFrame>{{Station::kStatusAlternate, 2}, {0x00, 7}});
    s.pressKey(0x2D);
    CHECK(s.receive(msg({Station::kPollModified})) == std::vector<TwinaxFrame>{{Station::kStatusOutstanding, 2}, {0x00, 7}});
    CHECK(s.unmodelledCounts().empty());
    std::vector<TwinaxFrame> a = s.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK(a[1].data == 0x2D);
}

TEST_CASE("twinax station: a message log sees what was sent and the answer")
{
    Station s(0);
    std::vector<std::string> lines;
    bool on = false;
    s.setMessageLog([&] { return on; },
                    [&](const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer) {
                        lines.push_back(Station::messageText(sent, answer));
                    });
    s.receive(msg({Station::kPoll}));
    CHECK(lines.empty());
    on = true;
    s.receive(msg({Station::kSetMode, 0x00}));
    s.receive(msg({Station::kPoll}));
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "13 00 (set mode)");
    // The second poll answer: bit 20 has changed since the first.
    CHECK(lines[1] == "10 (poll) -> 20@0 00@7");
}

TEST_CASE("twinax station: write control data with the reset bit clears the exception status")
{
    Station s;
    s.receive(msg({Station::kWriteControlData, Station::kControlResetException | Station::kControlHideCursor}));
    CHECK(s.exceptionStatus() == 0);
    CHECK(s.cursorHidden());
    CHECK(s.controlByte() == (Station::kControlResetException | Station::kControlHideCursor));
}

TEST_CASE("twinax station: write data puts characters at the address counter and the cursor after them")
{
    Station s;
    ready(s);
    writeText(s, 2, 5, "HELLO");
    CHECK(rtrim(s.renderRow(2)) == "     HELLO");
    CHECK(s.cursorRow() == 2);
    CHECK(s.cursorCol() == 10);
    CHECK(s.addressCounter() == 2 * 80 + 10);

    // A second write goes on from where the first stopped.
    s.receive(writeData(ebcdic(" WORLD")));
    CHECK(rtrim(s.renderRow(2)) == "     HELLO WORLD");

    // Write Immediate Data: its two operand frames are the position; the
    // data follows a Write Activate.  The cursor stays.
    s.receive(load(Station::kWriteImmediateData, 3, 2));
    s.receive(msg({Station::kEndOfQueue}));
    std::vector<uint8_t> m = {Station::kWriteActivate};
    for (uint8_t b : ebcdic("AB")) m.push_back(b);
    s.receive(m);
    CHECK(rtrim(s.renderRow(3)) == "  AB");
    CHECK(s.cursorRow() == 2);
    CHECK(s.addressCounter() == 3 * 80 + 4);
}

TEST_CASE("twinax station: write data and load cursor takes one byte, or a count and that many")
{
    // As the controller's code echoes a typed key: load the address counter,
    // then one data frame.
    Station s;
    ready(s);
    s.receive(loadAddress(19, 9));
    s.receive(msg({Station::kWriteDataLoadCursor, ebcdic("1")[0]}));
    CHECK(s.cell(19, 9) == ebcdic("1")[0]);
    CHECK(s.cursorRow() == 19);
    CHECK(s.cursorCol() == 10);
    // A first data frame of 01-0E is a count.
    s.receive(loadAddress(2, 0));
    const std::vector<uint8_t> abc = ebcdic("ABC");
    s.receive(msg({Station::kWriteDataLoadCursor, 0x03, abc[0], abc[1], abc[2]}));
    CHECK(rtrim(s.renderRow(2)) == "ABC");
    CHECK(s.cursor() == 2 * 80 + 3);
    // Frames after the data are the next command in the queue.
    s.receive(msg({Station::kWriteDataLoadCursor, abc[0], Station::kLoadCursorRegister, 0x00, 0x05}));
    CHECK(s.cell(2, 3) == abc[0]);
    CHECK(s.cursor() == 5);
}

TEST_CASE("twinax station: after a Write Activate's data two polls answer busy")
{
    Station s;
    ready(s);
    s.receive(load(Station::kWriteImmediateData, 0, 0));
    s.receive(msg({Station::kWriteActivate, 0x40, 0x40}));
    // A key pressed meanwhile waits for the poll after.
    s.pressKey(0x2D);
    std::vector<TwinaxFrame> a;
    uint8_t alternate = 0;
    for (int i = 0; i < Station::kStoreBusyPolls; i++) {
        a = s.receive(msg({Station::kAcknowledge}));
        REQUIRE(a.size() == 2);
        CHECK((a[0].data & Station::kStatusBusy) != 0);
        CHECK(a[1].data == 0x00);
        alternate ^= a[0].data & Station::kStatusAlternate;
    }
    // One of the two has bit 20 off: Release 3's controller code passes over
    // an answer with it on.
    CHECK(alternate == Station::kStatusAlternate);
    a = s.receive(msg({Station::kAcknowledge}));
    CHECK((a[0].data & Station::kStatusBusy) == 0);
    CHECK(a[1].data == 0x2D);
    // A Write Activate with no data leaves it not busy.
    s.receive(msg({Station::kWriteActivate}));
    CHECK((s.receive(msg({Station::kPoll}))[0].data & Station::kStatusBusy) == 0);
}

TEST_CASE("twinax station: Write Activate after Write Data and Load Cursor moves the cursor")
{
    Station s;
    ready(s);
    s.receive(loadAddress(5, 10));
    s.receive(msg({Station::kWriteDataLoadCursor}));
    std::vector<uint8_t> m = {Station::kWriteActivate};
    for (uint8_t b : ebcdic("HI")) m.push_back(b);
    s.receive(m);
    CHECK(rtrim(s.renderRow(5)) == "          HI");
    CHECK(s.cursorRow() == 5);
    CHECK(s.cursorCol() == 12);
}

TEST_CASE("twinax station: one message can queue several commands")
{
    Station s;
    ready(s);
    // Load the address counter, write three characters, end the queue.
    s.receive(msg({Station::kLoadAddressCounter, 0x00, 0x50, Station::kWriteDataLoadCursor, 0x03, 0xC1, 0xC2, 0xC3,
                   Station::kEndOfQueue}));
    CHECK(rtrim(s.renderRow(1)) == "ABC");
    CHECK(s.cursor() == 0x53);
    // Load both counters and read between them: the read ends the queue.
    s.receive(msg({Station::kLoadAddressCounter, 0x00, 0x50, Station::kLoadReferenceCounter, 0x00, 0x52,
                   Station::kReadDataModified, Station::kEndOfQueue}));
    const std::vector<TwinaxFrame> back = s.receive(msg({Station::kReadActivate}));
    REQUIRE(back.size() == 3);
    CHECK(back[2] == TwinaxFrame{0xC3, 7});
    CHECK(s.commandCounts().at(Station::kLoadAddressCounter) == 2);
    CHECK(s.unmodelledCounts().empty());
}

TEST_CASE("twinax station: past the screen's last cell comes the message line, and there writing stops")
{
    Station s;
    ready(s);
    writeText(s, 23, 79, "WX");
    CHECK(s.cell(23, 79) == ebcdic("W")[0]);
    CHECK(s.messageLineCell(0) == ebcdic("X")[0]);
    CHECK(s.cell(0, 0) == 0x00);
    // Row 24 is the message line (positions 1920-1999).  A write that
    // runs past it stops with exception 0A and does not wrap to cell 0.
    writeText(s, 24, 78, "YZA");
    CHECK(s.messageLineCell(78) == ebcdic("Y")[0]);
    CHECK(s.messageLineCell(79) == ebcdic("Z")[0]);
    CHECK(s.cell(0, 0) == 0x00);
    CHECK(s.exceptionStatus() == Station::kExceptionOverrun);
    CHECK(s.addressCounter() == Station::kPresentationSpace);
    CHECK((s.pollStatus() & Station::kStatusExceptionMask) == 0x0A);
    s.receive(msg({Station::kWriteControlData, Station::kControlResetException, Station::kEndOfQueue}));
    CHECK(s.exceptionStatus() == 0);
    // The message line governs nothing on the screen.
    s.receive(loadAddress(24, 10));
    s.receive(writeData({0x21}));
    CHECK(!Station::isReverseImage(s.attributeAt(0)));
}

TEST_CASE("twinax station: a read runs to the end of the presentation space, not the screen")
{
    // A whole-screen read in 256-position pieces: the last piece is 0700
    // to 07CF, 208 positions.
    Station s;
    ready(s);
    s.receive(msg({Station::kLoadAddressCounter, 0x07, 0x00, Station::kLoadReferenceCounter, 0x07, 0xCF,
                   Station::kReadDataModified}));
    const std::vector<TwinaxFrame> back = s.receive(msg({Station::kReadActivate}));
    REQUIRE(back.size() == 208);
    CHECK(back.back().address == 7);
}

TEST_CASE("twinax station: load cursor register moves the cursor and nothing else")
{
    Station s;
    ready(s);
    const uint64_t before = s.screenGeneration();
    s.receive(load(Station::kLoadCursorRegister, 10, 40));
    CHECK(s.cursorRow() == 10);
    CHECK(s.cursorCol() == 40);
    CHECK(s.addressCounter() == 0);
    CHECK(s.screenGeneration() != before);
}

TEST_CASE("twinax station: attributes govern the cells after them as a display shows them")
{
    Station s;
    ready(s);
    // Reverse image, five blanks, normal: a solid block.
    s.receive(loadAddress(4, 0));
    std::vector<uint8_t> block = {0x21};
    for (int i = 0; i < 5; i++) block.push_back(0x40);
    block.push_back(0x20);
    s.receive(writeData(block));
    CHECK(rtrim(s.renderRow(4)) == "");
    CHECK(rtrim(s.renderRow(4, true)) == " #####");
    CHECK(Station::isReverseImage(s.attributeAt(4 * 80 + 3)));

    // Nondisplay hides the text after it, up to the next attribute.
    s.receive(loadAddress(5, 0));
    std::vector<uint8_t> hidden = {0x27};
    for (uint8_t b : ebcdic("SECRET")) hidden.push_back(b);
    hidden.push_back(0x20);
    for (uint8_t b : ebcdic("SHOWN")) hidden.push_back(b);
    s.receive(writeData(hidden));
    CHECK(rtrim(s.renderRow(5)) == "        SHOWN");

    // x'00' and the other codes below x'40' read as blanks.
    s.receive(loadAddress(6, 0));
    s.receive(writeData({0x00, 0x05, 0x11, ebcdic("A")[0]}));
    CHECK(rtrim(s.renderRow(6)) == "   A");
}

TEST_CASE("twinax station: clear empties the cells from the address counter to the reference counter")
{
    Station s;
    ready(s);
    writeText(s, 7, 0, "ABCDEFGHIJ");
    s.receive(loadAddress(7, 2));
    s.receive(load(Station::kLoadReferenceCounter, 7, 5));
    s.receive(msg({Station::kClear}));
    CHECK(rtrim(s.renderRow(7)) == "AB    GHIJ");
    CHECK(s.cell(7, 2) == 0x00);
    CHECK(s.cell(7, 5) == 0x00);
}

TEST_CASE("twinax station: move data copies a range towards the reference counter")
{
    Station s;
    ready(s);
    writeText(s, 0, 0, "LINE ONE");
    writeText(s, 1, 0, "LINE TWO");
    writeText(s, 2, 0, "LINE THREE");
    // Delete line 0: the rows below move up one row.
    s.receive(load(Station::kLoadReferenceCounter, 0, 0));
    s.receive(loadAddress(1, 0));
    s.receive(load(Station::kLoadCursorRegister, 23, 79));
    s.receive(msg({Station::kMoveData}));
    CHECK(rtrim(s.renderRow(0)) == "LINE TWO");
    CHECK(rtrim(s.renderRow(1)) == "LINE THREE");

    // Insert a line above row 0: the rows move down, the last first.
    s.receive(load(Station::kLoadReferenceCounter, 23, 79));
    s.receive(load(Station::kLoadCursorRegister, 0, 0));
    s.receive(loadAddress(22, 79));
    s.receive(msg({Station::kMoveData}));
    CHECK(rtrim(s.renderRow(1)) == "LINE TWO");
    CHECK(rtrim(s.renderRow(2)) == "LINE THREE");
}

TEST_CASE("twinax station: reads queue buffer bytes that read activate returns")
{
    Station s;
    ready(s);
    writeText(s, 3, 76, "WXYZ");
    s.receive(loadAddress(3, 76));
    s.receive(msg({Station::kReadToEndOfLine}));
    std::vector<TwinaxFrame> back = s.receive(msg({Station::kReadActivate}));
    REQUIRE(back.size() == 4);
    CHECK(back[0].data == ebcdic("W")[0]);
    CHECK(back[3].data == ebcdic("Z")[0]);
    // The last frame carries the end-of-message address.
    CHECK(back[0].address == 0);
    CHECK(back[3].address == 7);
    // Taken once: with nothing queued the answer is one 00 frame.
    CHECK(s.receive(msg({Station::kReadActivate})) == std::vector<TwinaxFrame>{{0x00, 7}});

    // Read Data: the one cell at the address counter.
    s.receive(loadAddress(3, 77));
    s.receive(load(Station::kLoadReferenceCounter, 3, 78));
    s.receive(msg({Station::kReadData}));
    back = s.receive(msg({Station::kReadActivate}));
    REQUIRE(back.size() == 1);
    CHECK(back[0] == TwinaxFrame{ebcdic("X")[0], 7});

    // 1A, the read with bit 10, takes the same range, as the controller's
    // code reads an input field after Enter.
    s.receive(loadAddress(3, 76));
    s.receive(load(Station::kLoadReferenceCounter, 3, 77));
    s.receive(msg({Station::kReadDataModified}));
    back = s.receive(msg({Station::kReadActivate}));
    REQUIRE(back.size() == 2);
    CHECK(back[0].data == ebcdic("W")[0]);
    CHECK(back[1] == TwinaxFrame{ebcdic("X")[0], 7});

    // Set Mode drops anything not yet read.
    s.receive(msg({Station::kReadToEndOfLine}));
    s.receive(msg({Station::kSetMode, 0x00}));
    CHECK(s.receive(msg({Station::kReadActivate})) == std::vector<TwinaxFrame>{{0x00, 7}});
}

TEST_CASE("twinax station: Read Field Immediate queues the field at the position it gives")
{
    Station s;
    ready(s);
    writeText(s, 3, 10, "AB");
    s.receive(loadAddress(3, 13));
    s.receive(msg({Station::kWriteDataLoadCursor, 0x24}));
    s.receive(loadAddress(1, 0));
    // Up to the next attribute, a null cell included; the address counter
    // stays, and an End of Queue in the same message is carried out.
    s.receive(msg({Station::kReadFieldImmediate, 0x00, 0xFA, Station::kEndOfQueue}));
    const std::vector<uint8_t> ab = ebcdic("AB");
    CHECK(s.receive(msg({Station::kReadActivate})) ==
          std::vector<TwinaxFrame>{{ab[0], 0}, {ab[1], 0}, {0x00, 7}});
    CHECK(s.addressCounter() == 80);
    CHECK(s.exceptionStatus() == 0);
    CHECK(s.unmodelledCounts().empty());

    // No attribute after it: to the end of the presentation space.
    s.receive(msg({Station::kReadFieldImmediate, 0x07, 0xCE}));
    CHECK(s.receive(msg({Station::kReadActivate})).size() == 2);
    CHECK(s.exceptionStatus() == 0);

    // On an attribute, and outside the presentation space.
    s.receive(msg({Station::kReadFieldImmediate, 0x00, 0xFD}));
    CHECK(s.exceptionStatus() == Station::kExceptionSearchNotFound);
    s.receive(msg({Station::kWriteControlData, Station::kControlResetException}));
    s.receive(msg({Station::kReadFieldImmediate, 0x07, 0xD0}));
    CHECK(s.exceptionStatus() == Station::kExceptionSearchRange);
}

TEST_CASE("twinax station: a key goes back once with an acknowledge, the response level changing with each answer")
{
    Station s;
    // Keys wait while the station is in its power-on exception state.
    s.pressKey(0x2D);
    CHECK(s.receive(msg({Station::kPoll})).size() == 1);
    ready(s);
    CHECK((s.pollStatus() & Station::kStatusOutstanding) != 0);

    std::vector<TwinaxFrame> a = s.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK((a[0].data & Station::kStatusOutstanding) != 0);
    CHECK((a[0].data & Station::kStatusResponseLevel) != 0);
    CHECK(a[1].data == 0x2D);
    CHECK(a[1].address == 7);

    CHECK(s.receive(msg({Station::kAcknowledge})) == std::vector<TwinaxFrame>{{0x00, 0}, {0x00, 7}});

    REQUIRE(s.typeText("1A"));
    a = s.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK(a[1].data == 0x31);
    CHECK((a[0].data & Station::kStatusResponseLevel) != 0);
    a = s.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK(a[1].data == 0x11);
    CHECK(s.keysDelivered() == 3);
}

TEST_CASE("twinax station: keyboard tables")
{
    // The typewriter keyboard's codes: each row of the typing block starts
    // at its own code, the space bar is 0F, Enter the key right of it.
    std::vector<uint8_t> codes;
    REQUIRE(Station::scanCodesForChar('Q', codes));
    CHECK(codes == std::vector<uint8_t>{0x21});
    REQUIRE(Station::scanCodesForChar('a', codes));
    CHECK(codes == std::vector<uint8_t>{0x11});
    REQUIRE(Station::scanCodesForChar('z', codes));
    CHECK(codes == std::vector<uint8_t>{0x01});
    REQUIRE(Station::scanCodesForChar('8', codes));
    CHECK(codes == std::vector<uint8_t>{0x38});
    REQUIRE(Station::scanCodesForChar('0', codes));
    CHECK(codes == std::vector<uint8_t>{0x3A});
    REQUIRE(Station::scanCodesForChar(' ', codes));
    CHECK(codes == std::vector<uint8_t>{0x0F});
    // Upper shift: Shift pressed and released around the key.
    REQUIRE(Station::scanCodesForChar('?', codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x0A, 0xD7});
    REQUIRE(Station::scanCodesForChar('#', codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x33, 0xD7});
    REQUIRE(Station::scanCodesForChar('+', codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x3C, 0xD7});
    // As IBM's controller code shows them for keyboard 02.
    const std::pair<char, std::vector<uint8_t>> others[] = {
        {'<', {0x0E}}, {'>', {0x57, 0x0E, 0xD7}}, {'[', {0x2B}}, {']', {0x57, 0x2B, 0xD7}},
        {'\\', {0x2C}}, {'{', {0x1C}}, {'}', {0x57, 0x1C, 0xD7}},
    };
    for (const auto& key : others) {
        CAPTURE(key.first);
        REQUIRE(Station::scanCodesForChar(key.first, codes));
        CHECK(codes == key.second);
    }
    CHECK_FALSE(Station::scanCodesForChar('^', codes));
    CHECK_FALSE(Station::scanCodesForChar('\x01', codes));

    REQUIRE(Station::keyCodes("Enter", codes));
    CHECK(codes == std::vector<uint8_t>{0x68});
    REQUIRE(Station::keyCodes("1", codes));
    CHECK(codes == std::vector<uint8_t>{0x31});
    // The command keys: CMD, then a digit-row key; PF13-PF24 in upper
    // shift, with Shift pressed and released around them.
    REQUIRE(Station::keyCodes("PF1", codes));
    CHECK(codes == std::vector<uint8_t>{0x6F, 0x31});
    REQUIRE(Station::keyCodes("f3", codes));
    CHECK(codes == std::vector<uint8_t>{0x6F, 0x33});
    REQUIRE(Station::keyCodes("PF12", codes));
    CHECK(codes == std::vector<uint8_t>{0x6F, 0x3C});
    REQUIRE(Station::keyCodes("PF13", codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x6F, 0x31, 0xD7});
    REQUIRE(Station::keyCodes("PF24", codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x6F, 0x3C, 0xD7});
    CHECK_FALSE(Station::keyCodes("PF25", codes));
    // The editing and control keys.
    const std::pair<const char*, std::vector<uint8_t>> named[] = {
        {"Attn", {0x7C}},          {"SysReq", {0x57, 0x7C, 0xD7}}, {"Reset", {0x7E}},
        {"Help", {0x7D}},          {"Tab", {0x20}},                {"FieldAdvance", {0x20}},
        {"Backtab", {0x4B}},       {"Backspace", {0x3D}},          {"FieldExit", {0x2D}},
        {"FieldPlus", {0x4D}},     {"FieldMinus", {0x4E}},         {"Dup", {0x4C}},
        {"ErInp", {0x67}},         {"NewLine", {0x0C}},            {"Insert", {0x6C}},
        {"Delete", {0x57, 0x6C, 0xD7}}, {"RollUp", {0x57, 0x71, 0xD7}}, {"RollDown", {0x57, 0x70, 0xD7}},
        {"Print", {0x6E}},         {"Space", {0x0F}},
    };
    for (const auto& key : named) {
        const char* name = key.first;
        const std::vector<uint8_t>& want = key.second;
        CAPTURE(name);
        REQUIRE(Station::keyCodes(name, codes));
        CHECK(codes == want);
    }
    CHECK_FALSE(Station::keyCodes("NoSuchKey", codes));
    CHECK(Station::keyNames().find("attn") != std::string::npos);

    // A TN5250 client's AID keys.
    REQUIRE(Station::aidCodes(0xF1, codes));
    CHECK(codes == std::vector<uint8_t>{0x68});
    REQUIRE(Station::aidCodes(0x31, codes));
    CHECK(codes == std::vector<uint8_t>{0x6F, 0x31});
    REQUIRE(Station::aidCodes(0xB1, codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x6F, 0x31, 0xD7});
    REQUIRE(Station::aidCodes(0xF3, codes));
    CHECK(codes == std::vector<uint8_t>{0x7D});
    REQUIRE(Station::aidCodes(0xF4, codes));
    CHECK(codes == std::vector<uint8_t>{0x57, 0x70, 0xD7});
    CHECK_FALSE(Station::aidCodes(0x00, codes));

    Station s;
    CHECK_FALSE(s.typeText("A\x01"));
    CHECK(s.pendingKeys() == 0);
    // A key's codes queue in order.
    REQUIRE(Station::keyCodes("PF13", codes));
    s.pressKeys(codes);
    CHECK(s.pendingKeys() == 4);
}

TEST_CASE("twinax station: the identification reads queue what an InfoWindow display answers")
{
    Station s;
    ready(s);
    auto read = [&](uint8_t command) {
        s.receive(msg({command}));
        return s.receive(msg({Station::kReadActivate}));
    };
    // Device ID: a display; keyboard ID: the typewriter keyboard; model ID:
    // monochrome; each one frame with the end-of-message address.
    CHECK(read(Station::kReadDeviceId) == std::vector<TwinaxFrame>{{Station::kDeviceIdDisplay, 7}});
    CHECK(read(Station::kReadKeyboardId) == std::vector<TwinaxFrame>{{Station::kKeyboardIdTypewriter, 7}});
    CHECK(read(Station::kReadModelId) == std::vector<TwinaxFrame>{{Station::kModelIdMonochrome, 7}});
    CHECK(read(0x9C) == std::vector<TwinaxFrame>{{0x00, 7}});
    CHECK(read(0x4C) == std::vector<TwinaxFrame>{{0x80, 7}});
    // The extended ID: sixteen bytes.
    const std::vector<TwinaxFrame> ext = read(Station::kReadExtendedId);
    REQUIRE(ext.size() == 16);
    CHECK(ext[0] == TwinaxFrame{Station::kModelIdMonochrome, 0});
    CHECK(ext[1].data == 0xFF);
    CHECK(ext[2].data == 0xFF);
    CHECK(ext[15] == TwinaxFrame{0x00, 7});
    // A second read in the same message is not looked at.
    s.receive(msg({Station::kReadDeviceId, Station::kReadKeyboardId}));
    CHECK(s.receive(msg({Station::kReadActivate})) == std::vector<TwinaxFrame>{{Station::kDeviceIdDisplay, 7}});
    CHECK(s.unmodelledCounts().empty());
    CHECK(std::string(Station::commandName(Station::kReadKeyboardId)) == "read keyboard id");
}

TEST_CASE("twinax station: Read Registers queues the address counter, the cursor and the reference counter")
{
    Station s;
    ready(s);
    s.receive(load(Station::kLoadAddressCounter, 1, 0));
    s.receive(load(Station::kLoadReferenceCounter, 1, 4));
    s.receive(load(Station::kLoadCursorRegister, 3, 51));
    for (uint8_t command : std::vector<uint8_t>{Station::kReadRegisters, 0x7C}) {
        CAPTURE(command);
        s.receive(msg({command}));
        CHECK(s.receive(msg({Station::kReadActivate})) ==
              std::vector<TwinaxFrame>{{0x00, 0}, {0x50, 0}, {0x01, 0}, {0x23, 0}, {0x00, 0}, {0x54, 7}});
    }
}

TEST_CASE("twinax station: status bit 20 changes with every poll answer")
{
    Station s;
    auto bit = [&](uint8_t command) { return (s.receive(msg({command}))[0].data & Station::kStatusAlternate) != 0; };
    // Before Set Mode too, and for polls that repeat an answer as for new ones.
    CHECK_FALSE(bit(Station::kPoll));
    CHECK(bit(Station::kPoll));
    ready(s);
    CHECK_FALSE(bit(Station::kAcknowledge));
    CHECK(bit(Station::kPoll));
    CHECK_FALSE(bit(Station::kPollModified));
    CHECK(bit(Station::kAcknowledgeModified));
    // Other answers leave it alone.
    s.receive(msg({Station::kReadDeviceId}));
    s.receive(msg({Station::kReadActivate}));
    CHECK_FALSE(bit(Station::kAcknowledge));
    // A reset starts it over.
    s.receive(msg({Station::kReset}));
    CHECK(bit(Station::kPoll));
    uint64_t now = 0;
    s.lineTime(now);
    while (s.silent()) {
        now += Station::kLineCheckPeriod;
        s.lineTime(now);
    }
    CHECK_FALSE(bit(Station::kPoll));
}

TEST_CASE("twinax station: switched off it answers nothing; switched on it starts over")
{
    Station s;
    ready(s);
    writeText(s, 0, 0, "BEFORE");
    s.setPower(false);
    CHECK_FALSE(s.present());
    CHECK(s.receive(msg({Station::kPoll})).empty());
    s.setPower(true);
    CHECK(s.exceptionStatus() == Station::kExceptionPowerOn);
    CHECK(rtrim(s.renderRow(0)) == "");

    // While it tests itself it answers nothing; then power-on status.
    uint64_t now = 0;
    s.lineTime(now);
    for (int i = 0; i < Station::kPowerOnSilentChecks; i++) {
        CHECK(s.silent());
        CHECK(s.receive(msg({Station::kPoll})).empty());
        now += Station::kLineCheckPeriod;
        s.lineTime(now);
    }
    CHECK_FALSE(s.silent());
    const std::vector<TwinaxFrame> a = s.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 1);
    CHECK((a[0].data & Station::kStatusExceptionMask) == (Station::kExceptionPowerOn << 1));
    CHECK(a[0].address == 7);
    // Switched on already, it does not start over; off and on, it does.
    s.setPower(true);
    CHECK_FALSE(s.silent());
    s.setPower(false);
    s.setPower(true);
    CHECK(s.silent());
}

namespace {
constexpr uint64_t kCheck = Station::kLineCheckPeriod;
// Tell the station the line's time, one check period at a time.
void checks(Station& s, uint64_t& now, int n)
{
    for (int i = 0; i < n; i++) {
        now += kCheck;
        s.lineTime(now);
    }
}
}  // namespace

TEST_CASE("twinax station: left unpolled, a display resets itself and is silent for a while")
{
    Station s;
    uint64_t now = 0;
    s.lineTime(now);
    ready(s);
    s.receive(msg({Station::kPoll}));
    writeText(s, 3, 5, "SHOWN");
    s.receive(msg({Station::kWriteControlDataIndicators, 0x02}));
    s.receive(msg({Station::kLoadCursorRegister, 0x00, 0x51}));
    s.pressKey(0x1D);

    // The check after the poll sets twelve quiet checks; other commands
    // keep nothing alive; the thirteenth check without a poll resets.
    checks(s, now, 1);
    s.receive(msg({Station::kWriteControlData, 0x00}));
    checks(s, now, Station::kQuietChecks);
    CHECK(s.quietResets() == 0);
    CHECK(s.exceptionStatus() == 0);
    checks(s, now, 1);
    CHECK(s.quietResets() == 1);
    CHECK(s.exceptionStatus() == Station::kExceptionPowerOn);
    CHECK(rtrim(s.renderRow(3)) == "");
    CHECK(s.indicators() == 0);
    CHECK(s.cursor() == 0);
    CHECK(s.controlByte() == 0);
    CHECK(s.pendingKeys() == 0);
    // Silent: no answer, and commands are not taken.
    CHECK(s.silent());
    CHECK(s.receive(msg({Station::kPoll})).empty());
    checks(s, now, Station::kSilentChecks - 1);
    CHECK(s.receive(msg({Station::kAcknowledge})).empty());
    checks(s, now, 1);
    CHECK_FALSE(s.silent());
    // Then it answers as before Set Mode: one status frame with the
    // exception and the end-of-message address.
    const std::vector<TwinaxFrame> a = s.receive(msg({Station::kPoll}));
    REQUIRE(a.size() == 1);
    CHECK((a[0].data & Station::kStatusExceptionMask) == (Station::kExceptionPowerOn << 1));
    CHECK(a[0].address == 7);
    // Showing power-on status already, it does not reset again.
    checks(s, now, 3 * Station::kQuietChecks);
    CHECK(s.quietResets() == 1);
}

TEST_CASE("twinax station: before its first poll a display keeps no watch on the line")
{
    Station t;
    uint64_t now = 0;
    t.lineTime(now);
    t.receive(msg({Station::kSetMode, 0x00}));
    checks(t, now, 100);
    CHECK(t.quietResets() == 0);
    t.receive(msg({Station::kPollModified}));
    checks(t, now, Station::kQuietChecks + 1);
    CHECK(t.quietResets() == 0);
    checks(t, now, 1);
    CHECK(t.quietResets() == 1);
}

TEST_CASE("twinax station: a poll in every check period keeps the display as it is")
{
    Station s;
    uint64_t now = 0;
    s.lineTime(now);
    ready(s);
    writeText(s, 0, 0, "KEPT");
    for (int i = 1; i <= 100; i++) {
        checks(s, now, Station::kQuietChecks);
        s.receive(msg({i % 2 ? Station::kAcknowledgeModified : Station::kPollModified}));
    }
    CHECK(s.quietResets() == 0);
    CHECK(rtrim(s.renderRow(0)) == "KEPT");
    CHECK(s.exceptionStatus() == 0);
}

TEST_CASE("twinax station: Reset answers the next poll busy, then resets as a quiet line does")
{
    Station s;
    ready(s);
    writeText(s, 2, 0, "GONE");
    s.receive(msg({Station::kReset}));
    const std::vector<TwinaxFrame> a = s.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK((a[0].data & Station::kStatusBusy) != 0);
    CHECK(s.quietResets() == 1);
    CHECK(s.silent());
    CHECK(rtrim(s.renderRow(2)) == "");
    CHECK(s.exceptionStatus() == Station::kExceptionPowerOn);
}

TEST_CASE("twinax station: the adapter's timer carries the line's time to the stations")
{
    using sim36::processors::microcode::TwinaxAdapter;
    TwinaxCabling cabling;
    Station s;
    cabling.plug(0, 0, &s);
    TwinaxAdapter adapter(TwinaxAdapter::Variant::DirectSerdes, &cabling);
    adapter.advanceTo(0);
    s.receive(msg({Station::kSetMode, 0x00}));
    s.receive(msg({Station::kPoll}));
    writeText(s, 1, 0, "HELLO");
    // Guest time moves on with no poll: the display resets on a timer tick,
    // not at the next message.
    const uint64_t until = (Station::kQuietChecks + 2) * kCheck + 2 * TwinaxAdapter::kTimerPeriod;
    for (uint64_t t = 0; t <= until; t += TwinaxAdapter::kTimerPeriod) adapter.advanceTo(t);
    CHECK(s.quietResets() == 1);
    CHECK(rtrim(s.renderRow(1)) == "");
    CHECK(s.exceptionStatus() == Station::kExceptionPowerOn);
}

TEST_CASE("twinax station: keys typed back to back all reach a controller that acknowledges")
{
    Station s;
    ready(s);
    s.pressKey(0x1D);
    s.pressKey(0x82);
    s.pressKey(0x01);
    auto poll = [&](uint8_t command) { return s.receive(msg({command})); };
    // An acknowledge's answer carries the first key, the level changed.
    std::vector<TwinaxFrame> a = poll(Station::kAcknowledge);
    REQUIRE(a.size() == 2);
    CHECK(a[1].data == 0x1D);
    CHECK((a[0].data & Station::kStatusOutstanding) != 0);
    const bool level = (a[0].data & Station::kStatusResponseLevel) != 0;
    // Polls without the acknowledge bit repeat it at the same level: the
    // controller has not taken that answer yet.
    for (int i = 0; i < 3; i++) {
        a = poll(Station::kPoll);
        CHECK(a[1].data == 0x1D);
        CHECK(((a[0].data & Station::kStatusResponseLevel) != 0) == level);
    }
    // Each acknowledge takes the last answer and gets the next key.
    a = poll(Station::kAcknowledge);
    CHECK(a[1].data == 0x82);
    CHECK(((a[0].data & Station::kStatusResponseLevel) != 0) != level);
    a = poll(Station::kAcknowledgeModified);
    CHECK(a[1].data == 0x01);
    a = poll(Station::kAcknowledge);
    CHECK(a[1].data == 0x00);
    CHECK((a[0].data & Station::kStatusOutstanding) == 0);
    CHECK(s.keysDelivered() == 3);
}

TEST_CASE("twinax station: a checkpoint keeps the line watch, the held key and a reset's silence")
{
    using sim36::processors::microcode::CspArchive;
    auto copy = [](Station& from, Station& to) {
        CspArchive out;
        from.checkpoint(out);
        CspArchive in(out.bytes());
        to.checkpoint(in);
    };
    // A held key at its level, and a quiet count part used up.
    Station s;
    uint64_t now = 0;
    s.lineTime(now);
    ready(s);
    s.pressKey(0x1D);
    s.receive(msg({Station::kAcknowledge}));
    checks(s, now, 5);
    Station t;
    copy(s, t);
    const std::vector<TwinaxFrame> a = s.receive(msg({Station::kPoll}));
    CHECK(t.receive(msg({Station::kPoll})) == a);
    checks(s, now, Station::kQuietChecks - 4);
    uint64_t tnow = now - (Station::kQuietChecks - 4) * kCheck;
    checks(t, tnow, Station::kQuietChecks - 4);
    CHECK(s.quietResets() == 0);
    CHECK(t.quietResets() == 0);
    // Silent after the reset: still silent once restored.
    checks(s, now, Station::kQuietChecks + 1);
    REQUIRE(s.silent());
    Station u;
    copy(s, u);
    CHECK(u.silent());
    CHECK(u.receive(msg({Station::kPoll})).empty());
    checks(u, now, Station::kSilentChecks);
    CHECK_FALSE(u.silent());
}

TEST_CASE("twinax station: commands it does not carry out are counted, not guessed")
{
    Station s;
    ready(s);
    writeText(s, 0, 0, "ABC");
    const std::array<uint8_t, Station::kCells> before = s.buffer();
    s.receive(msg({Station::kInsertCharacter, 0xC1}));
    s.receive(msg({0x3C}));
    s.receive(msg({0x7F}));
    CHECK(s.buffer() == before);
    CHECK(s.unmodelledCounts().at(Station::kInsertCharacter) == 1);
    CHECK(s.unmodelledCounts().at(0x3C) == 1);
    CHECK(s.unmodelledCounts().at(0x7F) == 1);
    CHECK(s.commandCounts().at(Station::kEndOfQueue) == 2);
    CHECK(s.statusText().find("3 unmodelled") != std::string::npos);
    CHECK(std::string(Station::commandName(Station::kSetMode)) == "set mode");
}

TEST_CASE("twinax cabling: stations by port and address")
{
    TwinaxCabling cable;
    Station console(0), other(3);
    cable.plug(0, 0, &console);
    cable.plug(2, 3, &other);
    CHECK(cable.at(0, 0) == &console);
    CHECK(cable.at(2, 3) == &other);
    CHECK(cable.at(0, 1) == nullptr);
    CHECK(cable.at(8, 0) == nullptr);
    CHECK(cable.at(0, 7) == nullptr);
    cable.plug(0, 0, nullptr);
    CHECK(cable.at(0, 0) == nullptr);
}

TEST_CASE("twinax console host: the console attachment shows the station's screen")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    writeText(f.station, 0, 0, "SELF TEST");
    writeText(f.station, 11, 30, "3 - 2 - 1");
    // The controller's next poll repaints.
    f.station.receive(msg({Station::kPoll}));
    CHECK(host.repaints() == 1);
    sim36::host::ConsoleDisplay& console = *f.backend.console();
    CHECK(trimmedLines(console.renderText()) == trimmedLines(f.station.renderText()));
    CHECK(console.cursorRow() == f.station.cursorRow() + 1);
    CHECK(console.cursorCol() == f.station.cursorCol() + 1);

    // Nothing changed: no repaint.
    f.station.receive(msg({Station::kPoll}));
    CHECK(host.repaints() == 1);

    // A change repaints only the rows it touched, and the console keeps
    // the rest.
    writeText(f.station, 12, 0, "PASS");
    host.refresh();
    CHECK(host.repaints() == 2);
    CHECK(trimmedLines(console.renderText()) == trimmedLines(f.station.renderText()));
}

TEST_CASE("twinax console host: every buffer byte reaches the console, order codes and attributes too")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    f.station.receive(loadAddress(1, 0));
    std::vector<uint8_t> odd = {0x21, 0x40, 0x40, 0x20, 0x01, 0x02, 0x03, 0x04, 0x10, 0x11, 0x12,
                                0x13, 0x14, 0x15, 0x1D, 0x00, 0xFF, 0x3F, 0xC1};
    f.station.receive(writeData(odd));
    host.refresh();
    const std::vector<uint8_t> shown = f.backend.console()->copyScreenBytes();
    REQUIRE(shown.size() == static_cast<std::size_t>(Station::kCells));
    for (int i = 0; i < Station::kCells; i++) {
        CAPTURE(i);
        CHECK(shown[static_cast<std::size_t>(i)] == f.station.buffer()[static_cast<std::size_t>(i)]);
    }
}

TEST_CASE("twinax console host: an Enter from the console becomes the station's Enter key")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    // The first poll paints the screen with a read command, then the
    // operator presses Enter (as `send console Enter` does).
    f.station.receive(msg({Station::kPoll}));
    REQUIRE(f.backend.injectConsoleInput(0xF1));
    std::vector<TwinaxFrame> a = f.station.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK(a[1].data == 0x68);
    CHECK(host.inputRecords() == 1);

    // An AID with no key here is taken and counted, not left parked.
    REQUIRE(f.backend.injectConsoleInput(0xF8));
    a = f.station.receive(msg({Station::kAcknowledge}));
    REQUIRE(a.size() == 2);
    CHECK(a[1].data == 0x00);
    CHECK(host.ignoredRecords() == 1);
    CHECK(f.backend.pendingInput() == 0);
}

TEST_CASE("twinax console host: Attn and Sys Req from the console become the station's keys")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    f.station.receive(msg({Station::kPoll}));
    // One out-of-band key at a time, as a client sends them.
    REQUIRE(f.backend.injectConsoleControl(sim36::host::WorkstationRecordFlags::Attention));
    std::vector<uint8_t> got;
    got.push_back(f.station.receive(msg({Station::kAcknowledge}))[1].data);
    REQUIRE(f.backend.injectConsoleControl(sim36::host::WorkstationRecordFlags::SystemRequest));
    for (int i = 0; i < 3; i++) got.push_back(f.station.receive(msg({Station::kAcknowledge}))[1].data);
    CHECK(got == std::vector<uint8_t>{0x7C, 0x57, 0x7C, 0xD7});
    CHECK(host.inputRecords() == 2);
    CHECK(host.ignoredRecords() == 0);
}

TEST_CASE("twinax console host: without a format table a client gets the field the cursor is in")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    Station s;
    ready(s);
    // "OPTION:" then an attribute byte, the field's cells, and an attribute
    // byte that ends it; the cursor on the field's first cell.
    std::vector<uint8_t> row = ebcdic("OPTION:");
    row.push_back(0x24);
    row.insert(row.end(), 3, 0x00);
    row.push_back(0x20);
    s.receive(msg({Station::kWriteImmediateData, 0x05, 0xF1}));
    std::vector<uint8_t> act = {Station::kWriteActivate};
    act.insert(act.end(), row.begin(), row.end());
    s.receive(act);
    s.receive(load(Station::kLoadCursorRegister, 19, 9));
    Host::InputField field = Host::inputField(s);
    CHECK(field.start == 19 * 80 + 9);
    CHECK(field.length == 3);
    // The field's attribute byte goes out as a Start of Field.
    sim36::machine::TwinaxDisplayHost::Rows rows{};
    rows[19] = true;
    const std::vector<uint8_t> d = Host::dataStream(s, rows, true, {field});
    const std::vector<uint8_t> sf = {0x1D, 0x40, 0x00, 0x24, 0x00, 0x03};
    CHECK(std::search(d.begin(), d.end(), sf.begin(), sf.end()) != d.end());
    // What a client typed there becomes keys, then the AID key's.
    CHECK(Host::keysForInput(s, {field}, {{field.start, ebcdic("18")}}, 0xF1) == std::vector<uint8_t>{0x31, 0x38, 0x68});
    CHECK(Host::keysForInput(s, {field}, {{field.start, {0x40, 0x40, 0x40}}}, 0xF1) == std::vector<uint8_t>{0x68});
    // Hidden cursor, or a cursor with no attribute byte before it on its
    // row: no field.
    s.receive(load(Station::kLoadCursorRegister, 0, 5));
    CHECK(Host::inputField(s).length == 0);
    s.receive(load(Station::kLoadCursorRegister, 19, 9));
    s.receive(msg({Station::kWriteControlData, Station::kControlHideCursor}));
    CHECK(Host::inputField(s).length == 0);
}

namespace {

// A screen of three input fields and a protected one, and the format table
// a controller keeps for it.
struct FieldsFixture : ConsoleFixture {
    using Host = sim36::machine::TwinaxDisplayHost;
    std::vector<uint16_t> storage = std::vector<uint16_t>(0x10000, 0x10FE);
    static constexpr uint16_t kTable = 0x2345;
    static constexpr int kUser = 5 * 80 + 10, kDate = 7 * 80 + 10, kTime = 9 * 80 + 10;

    explicit FieldsFixture(uint16_t timeFormat = 0x4000)
    {
        ready(station);
        put(kUser, 8, {});
        put(6 * 80 + 10, 4, {});
        put(kDate, 6, ebcdic("031687"));
        put(kTime, 6, {});
        const uint16_t table[] = {kUser - 1, 8, 0x4820, 0x8101, 6 * 80 + 9, 4, 0x6820, kDate - 1, 6, 0x4000,
                                  kTime - 1, 6, timeFormat, 0xFFEF};
        std::copy(std::begin(table), std::end(table), storage.begin() + kTable);
        cursorAt(kUser);
    }
    void put(int start, int length, const std::vector<uint8_t>& text)
    {
        std::vector<uint8_t> d(static_cast<std::size_t>(length), 0x00);
        std::copy(text.begin(), text.end(), d.begin());
        d.insert(d.begin(), 0x24);
        d.push_back(0x20);
        station.receive(loadAddress((start - 1) / 80, (start - 1) % 80));
        station.receive(writeData(d));
    }
    void cursorAt(int p) { station.receive(load(Station::kLoadCursorRegister, p / 80, p % 80)); }
    std::function<uint16_t(uint16_t)> reader() { return [this](uint16_t a) { return storage[a]; }; }
    Host::Fields fields()
    {
        Host::Fields f = Host::formatTable(station, reader(), kTable);
        f.erase(std::remove_if(f.begin(), f.end(),
                               [](const Host::InputField& x) { return (x.format & Host::InputField::kBypass) != 0; }),
                f.end());
        return f;
    }
};

}  // namespace

TEST_CASE("twinax console host: the controller's format table gives a client every input field")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    FieldsFixture f;
    const Host::Fields all = Host::formatTable(f.station, f.reader(), FieldsFixture::kTable);
    REQUIRE(all.size() == 4);
    CHECK(all[0].start == FieldsFixture::kUser);
    CHECK(all[0].length == 8);
    CHECK(all[3].start == FieldsFixture::kTime);
    // Words that read as one field over other fields are no table.
    f.station.receive(loadAddress(0, 0));
    f.station.receive(writeData({0x20}));
    const uint16_t stray[] = {0, 1919, 0x4000, 0xFF00};
    std::copy(std::begin(stray), std::end(stray), f.storage.begin() + 0x100);
    CHECK(Host::formatTable(f.station, f.reader(), 0x100).empty());
    f.cursorAt(FieldsFixture::kUser);
    // The host finds the table by itself; the protected field stays out.
    Host host(f.station, f.backend);
    host.setControllerStorage(f.reader());
    host.refresh();
    int inputs = 0;
    for (const auto& shown : f.backend.console()->fields()) inputs += shown.isInput() && !shown.bypass() ? 1 : 0;
    CHECK(inputs == 3);

    // A table the screen has no attribute bytes for is another screen's.
    f.storage[FieldsFixture::kTable] = 3;
    CHECK(Host::formatTable(f.station, f.reader(), FieldsFixture::kTable).empty());
    // Storage without an end mark is no table.
    CHECK(Host::formatTable(f.station, [](uint16_t) { return uint16_t{0}; }, 0).empty());
}

TEST_CASE("twinax display host: a station gets its own format table, not one of the same shape")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    FieldsFixture f;
    // Another station shows the same shape with every field but the first
    // protected; its table and its block come first in storage.
    constexpr uint16_t kOther = 0x1000;
    std::copy_n(f.storage.begin() + FieldsFixture::kTable, 14, f.storage.begin() + kOther);
    f.storage[kOther + 9] = 0x6000;
    f.storage[kOther + 12] = 0x6000;
    const auto block = [&f](uint16_t at, uint8_t portAddress, uint16_t table) {
        f.storage[at] = static_cast<uint16_t>(portAddress << 8 | 0xC2);
        f.storage[at + 17] = f.storage[at + 18] = table;
        f.storage[at + 19] = static_cast<uint16_t>(table + 13);
    };
    block(0x3000, 0x12, kOther);
    block(0x3048, 0x13, FieldsFixture::kTable);
    CHECK((Host::stationTable(f.station, f.reader(), 0x12)[2].format & Host::InputField::kBypass) != 0);
    CHECK((Host::stationTable(f.station, f.reader(), 0x13)[2].format & Host::InputField::kBypass) == 0);
    CHECK(Host::stationTable(f.station, f.reader(), 0x14).empty());
    // A block whose end is not the table's names no table.
    f.storage[0x3048 + 19]++;
    CHECK(Host::stationTable(f.station, f.reader(), 0x13).empty());
    f.storage[0x3048 + 19]--;

    Host host(f.station, f.backend);
    host.setControllerStorage(f.reader());
    host.setCablePosition(0x13);
    host.refresh();
    int inputs = 0;
    for (const auto& shown : f.backend.console()->fields()) inputs += shown.isInput() && !shown.bypass() ? 1 : 0;
    CHECK(inputs == 3);
}

TEST_CASE("twinax console host: a client's fields become Tabs and typing, field by field")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    FieldsFixture f;
    const Host::Fields fields = f.fields();
    REQUIRE(fields.size() == 3);
    const int user = FieldsFixture::kUser, date = FieldsFixture::kDate, time = FieldsFixture::kTime;
    using Keys = std::vector<uint8_t>;
    // User, then Tab to the date; a full date goes on to the time by itself.
    CHECK(Host::keysForInput(f.station, fields, {{user, ebcdic("OP")}, {date, ebcdic("121687")}, {time, ebcdic("120000")}}, 0xF1) ==
          Keys{0x29, 0x2A, 0x20, 0x31, 0x32, 0x31, 0x36, 0x38, 0x37, 0x31, 0x32, 0x3A, 0x3A, 0x3A, 0x3A, 0x68});
    // A field sent back as the station shows it takes no keys.
    CHECK(Host::keysForInput(f.station, fields, {{date, ebcdic("031687")}}, 0xF1) == Keys{0x68});
    // A shorter value: Field Exit clears the rest.
    CHECK(Host::keysForInput(f.station, fields, {{date, ebcdic("1")}}, 0xF1) == Keys{0x20, 0x31, 0x2D, 0x68});
    // An emptied field.
    CHECK(Host::keysForInput(f.station, fields, {{date, {}}}, 0xF1) == Keys{0x20, 0x2D, 0x68});
    // The cursor inside the field: Backtab to its start.  Behind it: Tabs
    // around.
    f.cursorAt(date + 2);
    CHECK(Host::keysForInput(f.station, fields, {{date, ebcdic("111111")}}, 0xF1)[0] == 0x4B);
    CHECK(Host::keysForInput(f.station, fields, {{user, ebcdic("A")}}, 0xF1) == Keys{0x20, 0x20, 0x11, 0x68});
    // The cursor outside every field: Tab goes to the next one.
    f.cursorAt(8 * 80);
    CHECK(Host::keysForInput(f.station, fields, {{time, ebcdic("1")}}, 0xF1) == Keys{0x20, 0x31, 0x68});
}

TEST_CASE("twinax console host: fields that need Field Exit, and fields that send Enter themselves")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    using Keys = std::vector<uint8_t>;
    const int time = FieldsFixture::kTime;
    {
        FieldsFixture f(0x4080);   // auto enter
        f.cursorAt(time);
        CHECK(Host::keysForInput(f.station, f.fields(), {{time, ebcdic("111111")}}, 0xF1) ==
              Keys{0x31, 0x31, 0x31, 0x31, 0x31, 0x31});
        CHECK(Host::keysForInput(f.station, f.fields(), {{time, ebcdic("1")}}, 0xF1) == Keys{0x31, 0x68});
    }
    {
        FieldsFixture f(0x4040);   // Field Exit required
        f.cursorAt(time);
        CHECK(Host::keysForInput(f.station, f.fields(), {{time, ebcdic("1")}}, 0xF1) == Keys{0x31, 0x2D, 0x68});
    }
    {
        FieldsFixture f(0x4700);   // signed numeric: -12
        f.cursorAt(time);
        CHECK(Host::keysForInput(f.station, f.fields(), {{time, {0x40, 0x40, 0x40, 0xF1, 0xD2}}}, 0xF1) ==
              Keys{0x0F, 0x0F, 0x0F, 0x31, 0x32, 0x4E, 0x68});
    }
}

TEST_CASE("twinax console host: an input record's fields by address")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    Station s;
    ready(s);
    const auto c = Host::contents(s, {1, 1, 0xF1, 0x11, 6, 11, 0xD6, 0xD7, 0x11, 8, 11, 0xF1}, {});
    REQUIRE(c.size() == 2);
    CHECK(c[0].start == 5 * 80 + 10);
    CHECK(c[0].bytes == std::vector<uint8_t>{0xD6, 0xD7});
    CHECK(c[1].start == 7 * 80 + 10);
    CHECK(Host::contents(s, {1, 1, 0xF1}, {}).empty());
}

TEST_CASE("twinax console host: a refused key shows its code, and the next input starts with Reset")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    FieldsFixture f;
    Host host(f.station, f.backend);
    host.setControllerStorage(f.reader());
    host.refresh();
    CHECK_FALSE(Host::operatorError(f.station));
    // The code on the message line, then the blinking cursor and the input
    // inhibited light.
    f.station.receive(loadAddress(24, 0));
    std::vector<uint8_t> code = ebcdic("0007");
    code.push_back(0x27);
    f.station.receive(writeData(code));
    f.station.receive(msg({Station::kWriteControlData, 0x26}));
    f.station.receive(msg({Station::kWriteControlDataIndicators, 0x02}));
    f.cursorAt(FieldsFixture::kUser);
    REQUIRE(Host::operatorError(f.station));
    const std::vector<uint8_t> d = Host::dataStream(f.station, Host::Rows{}, false, {});
    const std::vector<uint8_t> error = {0x04, 0x21, 0xF0, 0xF0, 0xF0, 0xF7, 0x04, 0x52};
    CHECK(std::search(d.begin(), d.end(), error.begin(), error.end()) != d.end());
    host.refresh();
    REQUIRE(f.backend.injectConsoleInput(0xF1));
    CHECK(f.station.receive(msg({Station::kAcknowledge}))[1].data == 0x7E);
    CHECK(f.station.receive(msg({Station::kAcknowledge}))[1].data == 0x68);
}

TEST_CASE("twinax console host: Enter with the field as the station shows it is Enter alone")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    f.station.receive(loadAddress(5, 0));
    std::vector<uint8_t> row = {Station::kWriteImmediateData, 0x01, 0x90, 0x24, 0xF1, 0x00, 0x20};
    f.station.receive(row);
    f.station.receive(load(Station::kLoadCursorRegister, 5, 2));
    // The first poll paints the screen and the field; the operator presses
    // Enter without typing; the field comes back as the station shows it.
    f.station.receive(msg({Station::kPoll}));
    REQUIRE(f.backend.injectConsoleInput(0xF1));
    std::vector<TwinaxFrame> a = f.station.receive(msg({Station::kAcknowledge}));
    CHECK(a[1].data == 0x68);
    CHECK(f.station.pendingKeys() == 0);
    // The Enter changed nothing on the screen, and locked the client's
    // keyboard: one repaint unlocks it.
    const long long repaints = host.repaints();
    f.station.receive(msg({Station::kPoll}));
    CHECK(host.repaints() == repaints + 1);
    f.station.receive(msg({Station::kPoll}));
    CHECK(host.repaints() == repaints + 1);
}

TEST_CASE("twinax console host: what the monitor types into the console's fields reaches the station")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    f.station.receive(loadAddress(5, 0));
    f.station.receive({Station::kWriteImmediateData, 0x01, 0x90, 0x24, 0x00, 0x00, 0x20});
    f.station.receive(load(Station::kLoadCursorRegister, 5, 1));
    f.station.receive(msg({Station::kPoll}));
    REQUIRE(f.backend.console()->typeInto(6, 2, "18") != nullptr);
    REQUIRE(f.backend.injectConsoleInput(0xF1));
    std::vector<uint8_t> keys;
    for (int i = 0; i < 4; i++) keys.push_back(f.station.receive(msg({Station::kAcknowledge})).at(1).data);
    CHECK(keys == std::vector<uint8_t>{0x31, 0x38, 0x68, 0x00});
}

TEST_CASE("twinax console host: the data stream for a row")
{
    Station s;
    ready(s);
    writeText(s, 0, 0, "A");
    sim36::machine::TwinaxDisplayHost::Rows rows{};
    rows[0] = true;
    const std::vector<uint8_t> d = sim36::machine::TwinaxDisplayHost::dataStream(s, rows, true, {});
    // Clear Unit, Write to Display, SBA 1,1, the row, IC, Read MDT Fields.
    REQUIRE(d.size() == 2 + 4 + 3 + 80 + 3 + 4);
    CHECK(d[0] == 0x04);
    CHECK(d[1] == 0x40);
    CHECK(d[2] == 0x04);
    CHECK(d[3] == 0x11);
    CHECK(d[5] == 0x08);   // unlocks the keyboard
    CHECK(d[6] == 0x11);
    CHECK(d[7] == 1);
    CHECK(d[8] == 1);
    CHECK(d[9] == ebcdic("A")[0]);
    CHECK(d[89] == 0x13);
    CHECK(d[90] == 1);
    CHECK(d[91] == 2);
    CHECK(d[93] == 0x52);
}

// Replay a station frame log into a station and compare its screen.
//
// SIM36_TWINAX_REPLAY names the log: one message a line, the word `twinax`,
// the port, the station address, then the message's bytes in hex (command
// first, the end-of-message frame left out).  Other lines and `#` comments
// are skipped, so a mixed attachment event log can be given as it is.
// SIM36_TWINAX_SCREEN names the expected screen: 24 lines of text; trailing
// blanks do not count.  Reverse-image blanks may be drawn either as blanks
// or as '#'.
TEST_CASE("twinax station: replay a frame log and compare the screen")
{
    const char* log = env("SIM36_TWINAX_REPLAY");
    const char* screen = env("SIM36_TWINAX_SCREEN");
    if (log == nullptr || screen == nullptr) {
        MESSAGE("SKIP: set SIM36_TWINAX_REPLAY and SIM36_TWINAX_SCREEN to replay a station frame log");
        return;
    }
    std::ifstream in(log);
    REQUIRE(in.good());
    Station console(0);
    long long messages = 0, answered = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream words(line);
        std::vector<std::string> w;
        for (std::string t; words >> t;) w.push_back(t);
        std::size_t k = 0;
        while (k < w.size() && w[k] != "twinax") k++;
        if (k + 3 >= w.size()) continue;
        if (std::stoi(w[k + 1]) != 0 || std::stoi(w[k + 2]) != 0) continue;
        std::vector<uint8_t> frames;
        for (std::size_t i = k + 3; i < w.size(); i++) {
            std::string h = w[i];
            for (std::size_t j = 0; j + 2 <= h.size(); j += 2)
                frames.push_back(static_cast<uint8_t>(std::stoul(h.substr(j, 2), nullptr, 16)));
        }
        if (frames.empty()) continue;
        messages++;
        if (!console.receive(frames).empty()) answered++;
    }
    MESSAGE(console.statusText());
    MESSAGE("replayed " << messages << " message(s), " << answered << " answered");
    for (const auto& [code, n] : console.unmodelledCounts())
        MESSAGE("unmodelled command " << std::hex << int(code) << std::dec << ": " << n);

    std::ifstream want(screen);
    REQUIRE(want.good());
    std::stringstream wanted;
    wanted << want.rdbuf();
    const std::vector<std::string> expected = trimmedLines(wanted.str());
    const std::vector<std::string> plain = trimmedLines(console.renderText(false));
    const std::vector<std::string> marked = trimmedLines(console.renderText(true));
    MESSAGE("station screen:\n" << console.renderText(true));
    CHECK((plain == expected || marked == expected));
}

TEST_CASE("twinax console: a microcode machine plugs its console into the twinax cabling")
{
    ConsoleMachine mm("microcode");
    Station* console = mm.machine->twinaxConsole();
    REQUIRE(console != nullptr);
    REQUIRE(mm.machine->twinaxConsoleHost() != nullptr);
    auto& csp = dynamic_cast<sim36::processors::microcode::MicrocodeControlProcessor&>(mm.machine->controlProcessor());
    CHECK(csp.twinaxCabling().at(0, 0) == console);

    // What the controller writes, `show console screen` shows.
    ready(*console);
    writeText(*console, 11, 30, "3 - 2 - 1");
    const std::string screen = mm.run({"show", "console", "screen"});
    CAPTURE(screen);
    CHECK(screen.find("12 |                              3 - 2 - 1") != std::string::npos);
    CHECK(screen.find("twinax display station 0: on") != std::string::npos);

    // Keys typed at the monitor go back with the next polls.
    CHECK(mm.run({"type", "console", "1"}).find("typed '1'") != std::string::npos);
    CHECK(mm.run({"send", "console", "Space"}).find("scan code") != std::string::npos);
    CHECK(mm.run({"send", "console", "zz"}).find("unknown key") != std::string::npos);
    // `console key` is gone: `send` takes the station's keys too.
    CHECK(mm.run({"show", "console", "key"}).find("show console [screen") != std::string::npos);
    CHECK(console->receive(msg({Station::kAcknowledge}))[1].data == 0x31);
    CHECK(console->receive(msg({Station::kAcknowledge}))[1].data == 0x0F);
    // Attn, which a 5250 keyboard has as a key of its own.
    CHECK(mm.run({"send", "console", "Attn"}).find("7C") != std::string::npos);
    CHECK(console->receive(msg({Station::kAcknowledge}))[1].data == 0x7C);

    // `send console Enter` goes the console attachment's way, and arrives
    // as the same key.
    mm.run({"send", "console", "Enter"});
    CHECK(console->receive(msg({Station::kAcknowledge}))[1].data == 0x68);

    // An IPL clears the attachment's screen; the next poll paints it again.
    mm.machine->reset();
    console->receive(msg({Station::kPoll}));
    CHECK(trimmedLines(mm.machine->stations()[0]->backend().console()->renderText()) ==
          trimmedLines(console->renderText()));
}

TEST_CASE("twinax displays: a microcode machine plugs in every configured display, each a station of its own")
{
    ConsoleMachine mm("microcode", {{0, 2}, {0, 6}, {3, 2}});
    auto& csp = dynamic_cast<sim36::processors::microcode::MicrocodeControlProcessor&>(mm.machine->controlProcessor());
    TwinaxCabling& cabling = csp.twinaxCabling();
    int plugged = 0;
    for (int port = 0; port < TwinaxCabling::kPorts; port++)
        for (int address = 0; address < TwinaxCabling::kAddresses; address++)
            if (cabling.at(port, address) != nullptr) plugged++;
    CHECK(plugged == 4);
    for (const auto& ws : mm.machine->stations()) {
        CAPTURE(ws->id());
        const auto* d = mm.machine->twinaxDisplay(*ws);
        REQUIRE(d != nullptr);
        CHECK(cabling.at(ws->port(), ws->address()) == d->station.get());
        // Its host asks the controller for this station's format table.
        CHECK(d->host->cablePosition() == (ws->port() << 4 | ws->address()));
        // On from the start, with nobody at it, and at its own address.
        CHECK(d->station->present());
        ready(*d->station);
        CHECK(d->station->receive(msg({Station::kAcknowledge}))[0].address == ws->address());
    }
    CHECK(mm.machine->twinaxDisplay(*mm.machine->stations()[0])->station.get() == mm.machine->twinaxConsole());

    // What another display shows is not on the console, and the console's
    // keys do not reach it.
    Station& other = *mm.machine->twinaxDisplay(*mm.machine->findStation("0.2"))->station;
    Station& far = *mm.machine->twinaxDisplay(*mm.machine->findStation("3.2"))->station;
    writeText(other, 3, 0, "ELSEWHERE");
    other.receive(msg({Station::kPoll}));
    CHECK(mm.run({"show", "console", "screen"}).find("ELSEWHERE") == std::string::npos);
    CHECK(mm.run({"show", "console"}).find("ELSEWHERE") == std::string::npos);
    CHECK(trimmedLines(far.renderText()).empty());
    mm.run({"type", "console", "1"});
    CHECK(mm.machine->twinaxConsole()->pendingKeys() == 1);
    CHECK(other.pendingKeys() == 0);

    const std::string list = mm.run({"show", "stations"});
    CAPTURE(list);
    CHECK(list.find("twinax display station 6: on") != std::string::npos);
    CHECK(list.find("tub") == std::string::npos);
}

TEST_CASE("twinax displays: a station on a port the controller does not scan is named, not plugged in")
{
    std::unique_ptr<ConsoleMachine> mm;
    const std::string said =
        output([&] { mm = std::make_unique<ConsoleMachine>("microcode", std::vector<std::pair<int, int>>{{3, 6}, {4, 0}, {7, 6}}, 5); });
    CHECK(said.find("station 4.0: not plugged in; the work station controller serves ports 0 to 3\n") != std::string::npos);
    CHECK(said.find("station 7.6: not plugged in") != std::string::npos);
    CHECK(said.find("twx1 5: not plugged in; the work station controller serves ports 0 to 3\n") != std::string::npos);
    CHECK(said.find("station 3.6") == std::string::npos);
    auto& csp = dynamic_cast<sim36::processors::microcode::MicrocodeControlProcessor&>(mm->machine->controlProcessor());
    CHECK(csp.twinaxCabling().at(3, 6) != nullptr);
    CHECK(csp.twinaxCabling().at(4, 0) == nullptr);
    CHECK(csp.twinaxCabling().at(7, 6) == nullptr);
    CHECK(mm->machine->twinaxDisplay(*mm->machine->findStation("4.0")) == nullptr);
    const auto offered = [](ConsoleMachine& m) {
        m.machine->config.stationMultiplex = true;
        std::string ids;
        for (const auto& v : m.machine->multiplexStations()) ids += v.id + " ";
        return ids;
    };
    CHECK(offered(*mm) == "0.0 3.6 ");
    CHECK(mm->run({"show", "stations"}).find("(not plugged in)") != std::string::npos);

    // The Advanced/36 CSP serves every port.
    ConsoleMachine native("advanced36", {{3, 6}, {4, 0}});
    CHECK(offered(native) == "0.0 3.6 4.0 ");
}

TEST_CASE("twinax displays: a checkpoint carries every display; one without them leaves them as powered on")
{
    auto csp = [](ConsoleMachine& m) -> sim36::processors::microcode::MicrocodeControlProcessor& {
        return dynamic_cast<sim36::processors::microcode::MicrocodeControlProcessor&>(m.machine->controlProcessor());
    };
    auto display = [](ConsoleMachine& m) -> Station& {
        return *m.machine->twinaxDisplay(*m.machine->findStation("1.3"))->station;
    };
    ConsoleMachine saved("microcode", {{1, 3}});
    ready(display(saved));
    writeText(display(saved), 5, 7, "KEPT");
    csp(saved).restoreCheckpoint(csp(saved).saveCheckpoint());

    ConsoleMachine same("microcode", {{1, 3}});
    csp(same).restoreCheckpoint(csp(saved).saveCheckpoint());
    CHECK(display(same).buffer() == display(saved).buffer());
    CHECK(display(same).exceptionStatus() == 0);

    ConsoleMachine consoleOnly("microcode");
    ConsoleMachine more("microcode", {{1, 3}});
    csp(more).restoreCheckpoint(csp(consoleOnly).saveCheckpoint());
    CHECK(display(more).present());
    CHECK(display(more).exceptionStatus() == Station::kExceptionPowerOn);

    // Saved while the display tests itself, it is silent for the rest of it.
    constexpr int kGone = 10;
    uint64_t now = 0;
    display(saved).lineTime(now);
    display(saved).setPower(false);
    display(saved).setPower(true);
    for (int i = 0; i < kGone; i++) display(saved).lineTime(now += Station::kLineCheckPeriod);
    csp(same).restoreCheckpoint(csp(saved).saveCheckpoint());
    int left = 0;
    for (; display(same).silent(); left++) display(same).lineTime(now += Station::kLineCheckPeriod);
    CHECK(left == Station::kPowerOnSilentChecks - kGone);
}

TEST_CASE("twinax console: the native CSP has no twinax console, and console screen shows the attachment")
{
    ConsoleMachine mm("advanced36");
    CHECK(mm.machine->twinaxConsole() == nullptr);
    const std::string screen = mm.run({"show", "console", "screen"});
    CHECK(screen.find(" 1 |") != std::string::npos);
    CHECK(screen.find("console: cursor") != std::string::npos);
    // `type` types at the cursor, as `put` does at a position: with no
    // format table up there is no field under it.
    const std::string typed = mm.run({"type", "console", "x"});
    CAPTURE(typed);
    CHECK((typed.find("no input field covers") != std::string::npos || typed.find("typed") != std::string::npos));
}

TEST_CASE("twinax station: search next null finds the first null of a range or posts exception 02 for a full one")
{
    Station s;
    ready(s);
    writeText(s, 2, 10, "123456");
    // A full field: no null from its first cell to its last.
    s.receive(loadAddress(2, 10));
    s.receive(load(Station::kLoadReferenceCounter, 2, 15));
    s.receive(msg({Station::kSearchNextNull, Station::kEndOfQueue}));
    CHECK(s.exceptionStatus() == Station::kExceptionSearchNotFound);
    s.receive(msg({Station::kWriteControlData, Station::kControlResetException}));
    CHECK(s.exceptionStatus() == 0);
    // A field with room: the reference counter stops one before the null.
    writeText(s, 3, 10, "123");
    s.receive(loadAddress(3, 10));
    s.receive(load(Station::kLoadReferenceCounter, 3, 15));
    s.receive(msg({Station::kSearchNextNull}));
    CHECK(s.exceptionStatus() == 0);
    CHECK(s.referenceCounter() == 3 * Station::kCols + 12);
    // A reference counter before the address counter.
    s.receive(loadAddress(3, 10));
    s.receive(load(Station::kLoadReferenceCounter, 3, 5));
    s.receive(msg({Station::kSearchNextNull}));
    CHECK(s.exceptionStatus() == Station::kExceptionSearchRange);
    CHECK(s.unmodelledCounts().count(Station::kSearchNextNull) == 0);
    CHECK(std::string(Station::commandName(Station::kSearchNextNull)) == "search next null");
}

TEST_CASE("twinax station: search next attribute stops one before the next attribute byte")
{
    Station s;
    ready(s);
    s.receive(loadAddress(4, 20));
    s.receive(writeData({0x24}));
    s.receive(loadAddress(4, 0));
    s.receive(msg({Station::kSearchNextAttribute}));
    CHECK(s.exceptionStatus() == 0);
    CHECK(s.referenceCounter() == 4 * Station::kCols + 19);
    // Past the last attribute: none to the end of the screen.
    s.receive(loadAddress(4, 21));
    s.receive(msg({Station::kSearchNextAttribute}));
    CHECK(s.exceptionStatus() == Station::kExceptionSearchNotFound);
}

TEST_CASE("twinax station: write control data with bit 40 takes a second byte")
{
    Station s;
    ready(s);
    writeText(s, 0, 0, "AB");
    s.receive(loadAddress(0, 0));
    s.receive(msg({Station::kReadData}));
    // Both bytes are the command's; the queue goes on after them, and a
    // transmit-only message gets no answer and leaves the read alone.
    CHECK(s.receive(msg({Station::kWriteControlData, 0x46, 0x01, Station::kEndOfQueue})).empty());
    CHECK(s.controlByte() == 0x46);
    CHECK(s.controlByte2() == 0x01);
    CHECK(s.receive(msg({Station::kReadActivate})) == std::vector<TwinaxFrame>{{ebcdic("A")[0], 7}});
    // Without bit 40 there is one byte, and the second byte keeps its value.
    s.receive(msg({Station::kWriteControlData, 0x04, Station::kEndOfQueue}));
    CHECK(s.controlByte() == 0x04);
    CHECK(s.controlByte2() == 0x01);
}

TEST_CASE("twinax station: load shadow cursor takes its row and changes nothing shown")
{
    Station s;
    ready(s);
    writeText(s, 0, 0, "AB");
    const std::array<uint8_t, Station::kCells> before = s.buffer();
    CHECK(s.receive(msg({Station::kWriteControlData, 0x46, 0x00, Station::kLoadShadowCursor, 0x00,
                         Station::kEndOfQueue})).empty());
    CHECK(s.buffer() == before);
    CHECK(s.unmodelledCounts().count(Station::kLoadShadowCursor) == 0);
    CHECK(s.commandCounts().at(Station::kEndOfQueue) == 3);
}

TEST_CASE("twinax station: Write Control Data's byte 2 bit 08 widens the presentation space to 3696 positions")
{
    Station s;
    ready(s);
    s.receive(msg({Station::kWriteControlData, 0x46, Station::kControl2Wide, Station::kEndOfQueue}));
    CHECK(s.presentationSpace() == Station::kWidePresentationSpace);
    s.receive(msg({Station::kLoadAddressCounter, 0x0C, 0xE4, Station::kWriteActivate, 0xC1, 0xC2, 0xC3}));
    CHECK(s.addressCounter() == 0x0CE7);
    s.receive(msg({Station::kLoadAddressCounter, 0x0C, 0xE3, Station::kLoadReferenceCounter, 0x0C, 0xE7,
                   Station::kReadDataModified}));
    CHECK(s.receive(msg({Station::kReadActivate})) ==
          std::vector<TwinaxFrame>{{0x00, 0}, {0xC1, 0}, {0xC2, 0}, {0xC3, 0}, {0x00, 7}});
    // Nothing landed on the screen: 0CE4 is past the narrow space, not
    // wrapped onto it.
    for (int p = 0; p < Station::kCells; p++) CHECK(s.buffer()[static_cast<std::size_t>(p)] == 0x00);
    // Back to 24 x 80: addresses wrap at 2000 again.
    s.receive(msg({Station::kWriteControlData, 0x46, 0x00, Station::kEndOfQueue}));
    CHECK(s.presentationSpace() == Station::kPresentationSpace);
}

TEST_CASE("twinax station: move data goes one byte at a time, so a null moved along a range clears it")
{
    Station s;
    ready(s);
    writeText(s, 0, 11, "ABCDEFGHI");
    // A null at 10, letters at 11-19; move 10..20 to 11.
    s.receive(msg({Station::kLoadAddressCounter, 0x00, 10, Station::kLoadReferenceCounter, 0x00, 11,
                   Station::kLoadCursorRegister, 0x00, 20, Station::kMoveData}));
    for (int c = 10; c <= 21; c++) CHECK(s.cell(0, c) == 0x00);
    CHECK(s.addressCounter() == 21);
    CHECK(s.referenceCounter() == 22);
}

namespace {

// Write `text` at a position of the wide space (rows of 132).
void writeWide(Station& s, int row, int col, const std::string& text)
{
    const int p = row * Station::kWideCols + col;
    std::vector<uint8_t> m = {Station::kLoadAddressCounter, static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p & 0xFF),
                              Station::kWriteActivate};
    const std::vector<uint8_t> e = ebcdic(text);
    m.insert(m.end(), e.begin(), e.end());
    s.receive(m);
}

void widen(Station& s, bool on)
{
    s.receive(msg({Station::kWriteControlData, 0x46, static_cast<uint8_t>(on ? Station::kControl2Wide : 0x00),
                   Station::kEndOfQueue}));
}

}  // namespace

TEST_CASE("twinax station: the 27 x 132 screen is what the station shows in the wide mode")
{
    Station s;
    ready(s);
    CHECK_FALSE(s.wide());
    CHECK(s.screenRows() == 24);
    CHECK(s.screenCells() == Station::kCells);
    widen(s, true);
    REQUIRE(s.wide());
    CHECK(s.screenRows() == Station::kWideRows);
    CHECK(s.rowLength() == Station::kWideCols);
    CHECK(s.screenCells() == Station::kWideCells);
    // A line past column 80 and one below row 24.
    writeWide(s, 1, 100, "WIDE");
    writeWide(s, 25, 0, "LOW");
    CHECK(s.cell(1, 100) == ebcdic("W")[0]);
    CHECK(s.cell(25, 2) == ebcdic("W")[0]);
    s.receive(msg({Station::kLoadCursorRegister, 0x0D, 0x02}));   // 25 x 132 + 30: row 26, column 31
    CHECK(s.cursorRow() == 25);
    CHECK(s.cursorCol() == 30);
    const std::string text = s.renderText();
    CHECK(std::count(text.begin(), text.end(), '\n') == Station::kWideRows);
    const std::vector<std::string> lines = trimmedLines(text);
    REQUIRE(lines.size() >= 26u);
    CHECK(lines[1] == std::string(100, ' ') + "WIDE");
    CHECK(lines[25] == "LOW");
    CHECK(s.renderRow(0).size() == static_cast<std::size_t>(Station::kWideCols));
    CHECK(s.statusText().find("cursor 26,31 screen 27x132") != std::string::npos);
    // An attribute byte on a wide row governs the cells after it.
    const int p = 2 * Station::kWideCols + 90;
    s.receive(msg({Station::kLoadAddressCounter, static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p & 0xFF),
                   Station::kWriteActivate, 0x27, 0xC1}));
    CHECK(s.attributeAt(p + 1) == 0x27);
    CHECK(trimmedLines(s.renderText())[2].empty());
    // Back to 24 x 80: the screen is the first 1920 positions again.
    widen(s, false);
    CHECK(s.screenRows() == 24);
    const std::string narrow = s.renderText();
    CHECK(std::count(narrow.begin(), narrow.end(), '\n') == 24);
    CHECK(s.statusText().find("screen 24x80") != std::string::npos);
}

TEST_CASE("twinax console host: a wide screen goes out with Clear Unit Alternate, 27 rows of 132")
{
    using Host = sim36::machine::TwinaxDisplayHost;
    Station s;
    ready(s);
    widen(s, true);
    writeWide(s, 26, 120, "Z");
    s.receive(msg({Station::kLoadCursorRegister, 0x0D, 0x02}));   // 25 x 132 + 30
    Host::Rows rows{};
    rows[26] = true;
    const std::vector<uint8_t> d = Host::dataStream(s, rows, true, {});
    // Clear Unit Alternate, Write to Display, SBA 27,1, 132 cells, IC 26,31,
    // Read Input Fields.
    REQUIRE(d.size() == 3 + 4 + 3 + 132 + 3 + 4);
    CHECK(d[0] == 0x04);
    CHECK(d[1] == 0x20);
    CHECK(d[2] == 0x00);   // its parameter
    CHECK(d[4] == 0x11);
    CHECK(d[6] == 0x08);
    CHECK(d[7] == 0x11);
    CHECK(d[8] == 27);
    CHECK(d[9] == 1);
    CHECK(d[10 + 120] == ebcdic("Z")[0]);
    CHECK(d[142] == 0x13);
    CHECK(d[143] == 26);
    CHECK(d[144] == 31);
    CHECK(sim36::host::WorkstationBackend::requestsWideScreen(d.data(), 0, static_cast<int>(d.size())));
}

TEST_CASE("twinax console host: a change of screen size repaints the whole screen")
{
    ConsoleFixture f;
    sim36::machine::TwinaxDisplayHost host(f.station, f.backend);
    ready(f.station);
    writeText(f.station, 0, 0, "NARROW");
    host.refresh();
    REQUIRE(host.repaints() == 1);
    auto last = [&] { return f.backend.captureDiagnosticHistory().back().data; };
    CHECK(last()[1] == 0x40);
    widen(f.station, true);
    writeWide(f.station, 24, 100, "WIDE");
    host.refresh();
    CHECK(host.repaints() == 2);
    std::vector<uint8_t> d = last();
    CHECK(d[0] == 0x04);
    CHECK(d[1] == 0x20);
    // Every one of the 27 rows is written.
    for (int r = 1; r <= Station::kWideRows; r++) {
        CAPTURE(r);
        const std::vector<uint8_t> sba = {0x11, static_cast<uint8_t>(r), 0x01};
        CHECK(std::search(d.begin(), d.end(), sba.begin(), sba.end()) != d.end());
    }
    // Back to 24 x 80: Clear Unit and the narrow screen again.
    widen(f.station, false);
    host.refresh();
    CHECK(host.repaints() == 3);
    d = last();
    CHECK(d[1] == 0x40);
    CHECK(trimmedLines(f.backend.console()->renderText()) == trimmedLines(f.station.renderText()));
}

namespace {

int widePosition(int row, int col) { return row * Station::kWideCols + col; }

uint8_t wideAt(const Station& s, int p) { return s.cell(p / Station::kWideCols, p % Station::kWideCols); }

std::vector<uint8_t> load16(uint8_t command, int p)
{
    return msg({command, static_cast<uint8_t>(p >> 8), static_cast<uint8_t>(p & 0xFF)});
}

void moveData(Station& s, int from, int last, int to)
{
    s.receive(load16(Station::kLoadReferenceCounter, to));
    s.receive(load16(Station::kLoadAddressCounter, from));
    s.receive(load16(Station::kLoadCursorRegister, last));
    s.receive(msg({Station::kMoveData, Station::kEndOfQueue}));
}

void resetException(Station& s)
{
    s.receive(msg({Station::kWriteControlData, 0x40 | Station::kControlResetException, Station::kControl2Wide,
                   Station::kEndOfQueue}));
}

}  // namespace

TEST_CASE("twinax station: a 132-position row move scrolls a wide row up and leaves both counters past it")
{
    Station s;
    ready(s);
    widen(s, true);
    writeWide(s, 25, 0, "ABC");
    writeWide(s, 25, 129, "XYZ");
    moveData(s, widePosition(25, 0), widePosition(25, 131), widePosition(24, 0));
    CHECK(wideAt(s, widePosition(24, 0)) == ebcdic("A")[0]);
    CHECK(wideAt(s, widePosition(24, 131)) == ebcdic("Z")[0]);
    // The source row keeps its text.
    CHECK(wideAt(s, widePosition(25, 0)) == ebcdic("A")[0]);
    CHECK(s.addressCounter() == widePosition(26, 0));
    CHECK(s.referenceCounter() == widePosition(25, 0));
    CHECK(s.cursor() == widePosition(25, 131));
    CHECK(s.exceptionStatus() == 0);
}

TEST_CASE("twinax station: a write that runs past position 3695 stops there with exception 0A")
{
    Station s;
    ready(s);
    widen(s, true);
    writeWide(s, 0, 0, "WXYZ");
    s.receive(load16(Station::kLoadAddressCounter, 3694));
    const std::vector<uint8_t> d = ebcdic("DEF");
    s.receive(msg({Station::kWriteDataLoadCursor, 0x03, d[0], d[1], d[2], Station::kEndOfQueue}));
    CHECK(wideAt(s, 3694) == d[0]);
    CHECK(wideAt(s, 3695) == d[1]);
    CHECK(s.exceptionStatus() == Station::kExceptionOverrun);
    CHECK(s.addressCounter() == Station::kWidePresentationSpace);
    CHECK(s.cursor() == Station::kWidePresentationSpace);
    // Nothing wrapped to the top.
    CHECK(wideAt(s, 0) == ebcdic("W")[0]);
    CHECK(wideAt(s, 1) == ebcdic("X")[0]);
}

TEST_CASE("twinax station: a Move Data whose target runs past either end is cut there, with exception 0A")
{
    Station s;
    ready(s);
    widen(s, true);
    writeWide(s, 0, 0, "WXYZ");
    writeWide(s, 25, 128, "QRSTUV");  // 3428-3433
    // Forward, to 3692: four bytes fit.
    moveData(s, 3428, 3433, 3692);
    CHECK(s.exceptionStatus() == Station::kExceptionOverrun);
    CHECK(s.addressCounter() == 3432);
    CHECK(s.cursor() == 3433);
    CHECK(s.referenceCounter() == Station::kWidePresentationSpace);
    CHECK(wideAt(s, 0) == ebcdic("W")[0]);
    // With the reference counter outside the space the next move is refused
    // (exception 0C) and nothing moves.
    resetException(s);
    s.receive(msg({Station::kMoveData, Station::kEndOfQueue}));
    CHECK(s.exceptionStatus() == Station::kExceptionSearchRange);
    CHECK(s.addressCounter() == 3432);
    resetException(s);

    // Backward, from 3433 down to 3428, to 2: three bytes fit (2, 1, 0).
    moveData(s, 3433, 3428, 2);
    CHECK(s.exceptionStatus() == Station::kExceptionOverrun);
    CHECK(wideAt(s, 0) == ebcdic("T")[0]);
    CHECK(wideAt(s, 1) == ebcdic("U")[0]);
    CHECK(wideAt(s, 2) == ebcdic("V")[0]);
    CHECK(wideAt(s, 3) == ebcdic("Z")[0]);
    CHECK(s.addressCounter() == 3430);
    CHECK(s.referenceCounter() == 0xFFFF);
}

TEST_CASE("twinax station: at 24 x 80 a Move Data is cut at position 2000")
{
    Station s;
    ready(s);
    s.receive(load16(Station::kLoadAddressCounter, 1998));
    const std::vector<uint8_t> d = ebcdic("AB");
    s.receive(msg({Station::kWriteDataLoadCursor, 0x02, d[0], d[1], Station::kEndOfQueue}));
    moveData(s, 1998, 1999, 1999);
    CHECK(s.exceptionStatus() == Station::kExceptionOverrun);
    CHECK(s.messageLineCell(78) == ebcdic("A")[0]);
    CHECK(s.messageLineCell(79) == ebcdic("A")[0]);
    CHECK(s.addressCounter() == 1999);
    CHECK(s.referenceCounter() == Station::kPresentationSpace);
}
