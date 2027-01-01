#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/VirtualPrinter.h"
#include "Devices/VirtualWorkstation.h"
#include "Host/StationBackend.h"
#include "Host/TerminalTypes.h"
#include "Machine/Machine.h"
#include "Machine/TwinaxDisplayHost.h"
#include "Machine/TwinaxPrinterHost.h"
#include "Monitor/MachineSnapshot.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"
#include "Host/LocalTerminalSession.h"
#include "Host/Telnet5250Session.h"
#include "Monitor/Tracer.h"

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif
#include "TempPath.h"

using namespace sim36;
using host::WorkstationBackend;
using host::WorkstationOpcode;
using host::WorkstationRecord;
using host::WorkstationRecordFlags;

namespace {

WorkstationRecord keystroke(uint8_t row, uint8_t col, uint8_t aid)
{
    return WorkstationRecord(WorkstationOpcode::PutGet, WorkstationRecordFlags::None, {row, col, aid});
}

}  // namespace

TEST_CASE("station backend: inbound records are classified by opcode and flags")
{
    using C = WorkstationBackend::InboundClass;
    // A tn5250 negative response: No-op, ERR, four bytes of sense.
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation,
                                                         WorkstationRecordFlags::DataStreamOutputError,
                                                         {0x10, 0x05, 0x01, 0x25})) == C::NegativeResponse);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::CancelInvite, WorkstationRecordFlags::None, {})) ==
          C::Acknowledgement);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::None, {})) ==
          C::Acknowledgement);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::TestRequest,
                                                         {})) == C::TestRequest);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation,
                                                         WorkstationRecordFlags::HelpInErrorState, {0x00, 0x05})) ==
          C::HelpInError);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::Attention,
                                                         {})) == C::Control);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation,
                                                         WorkstationRecordFlags::SystemRequest, {})) == C::Control);
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None,
                                                         {0x04, 0x12})) == C::SaveResponse);
    CHECK(WorkstationBackend::classify(keystroke(1, 2, 0xF1)) == C::Input);
    // Print / Record Backspace arrive as No-op with cursor + AID.
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::None,
                                                         {0x01, 0x01, 0xF6})) == C::Input);
    // Data on an opcode that is not an input opcode is not input either.
    CHECK(WorkstationBackend::classify(WorkstationRecord(WorkstationOpcode::CancelInvite, WorkstationRecordFlags::None,
                                                         {0x01, 0x01, 0xF1})) == C::Ignored);
}

TEST_CASE("station backend: non-input records never evict a pending keystroke")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.injectInput(keystroke(0x05, 0x07, 0xF3));
    REQUIRE(terminal.pendingInput() == 1);

    terminal.injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::DataStreamOutputError,
                                           {0x10, 0x05, 0x01, 0x25}));
    terminal.injectInput(WorkstationRecord(WorkstationOpcode::CancelInvite, WorkstationRecordFlags::None, {}));
    terminal.injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::TestRequest, {}));
    terminal.injectInput(
        WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::HelpInErrorState, {0x00, 0x05}));
    CHECK(terminal.pendingInput() == 1);
    CHECK(terminal.pendingSaveScreens() == 0);
    host::WorkstationRecordFlags flags;
    CHECK_FALSE(terminal.tryTakeUnsolicitedRequest(flags));

    uint16_t cursor = 0;
    uint8_t aid = 0;
    REQUIRE(terminal.tryTakeInputStatus(cursor, aid));
    CHECK(cursor == 0x0507);
    CHECK(aid == 0xF3);

    // Once its AID has been reported, the keystroke is still the one the
    // read will take.
    terminal.injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::TestRequest, {}));
    terminal.injectInput(WorkstationRecord(WorkstationOpcode::CancelInvite, WorkstationRecordFlags::None, {}));
    std::vector<uint8_t> stream;
    REQUIRE(terminal.tryTakeInput(stream));
    CHECK(stream == std::vector<uint8_t>{0x05, 0x07, 0xF3});
}

TEST_CASE("station backend: console Save Screen is answered without a client")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    // C1 C2 at 2,3; an input field at 4,6.
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x03, 0xC1, 0xC2,
                                        0x11, 0x04, 0x05, 0x1D, 0x48, 0x00, 0x20, 0x00, 0x01, 0xE7};
    REQUIRE(station.outputData(panel.data(), 0, static_cast<int>(panel.size())));
    REQUIRE_FALSE(terminal.consoleClientAttached());
    REQUIRE(station.beginSaveScreen());
    REQUIRE(terminal.pendingSaveScreens() == 1);
    std::vector<uint8_t> body;
    REQUIRE(station.tryTakeSaveScreen(body));
    REQUIRE(body.size() > 8);
    // ESC 12 (Restore Screen), then Clear Unit and Write To Display.
    CHECK(body[0] == 0x04);
    CHECK(body[1] == 0x12);
    CHECK(body[2] == 0x04);
    CHECK(body[3] == 0x40);
    CHECK(body[4] == 0x04);
    CHECK(body[5] == 0x11);

    // Restoring that image onto a cleared console reproduces the panel.
    const std::vector<uint8_t> blank = {0x04, 0x40};
    REQUIRE(terminal.sendDataStream(blank.data(), 0, 2));
    REQUIRE(terminal.console()->fields().empty());
    REQUIRE(terminal.sendRestoreScreen(body.data(), 0, static_cast<int>(body.size())));
    REQUIRE(terminal.console()->fields().size() == 1);
    CHECK(terminal.console()->fields()[0].row == 4);
    CHECK(terminal.console()->fields()[0].col == 6);
    // renderText ends each 80-column row with a newline.
    const std::string text = terminal.console()->renderText();
    CHECK(text.substr(81 + 2, 2) == "AB");
    CHECK(text.substr(3 * 81 + 5, 1) == "X");
}

TEST_CASE("station backend: the console answers Read Screen with its regen buffer")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    // C1 C2 at 2,3; an input field (attribute 20) at 4,6 holding E7.
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x03, 0xC1, 0xC2,
                                        0x11, 0x04, 0x05, 0x1D, 0x48, 0x00, 0x20, 0x00, 0x01, 0xE7};
    REQUIRE(station.outputData(panel.data(), 0, static_cast<int>(panel.size())));
    REQUIRE_FALSE(terminal.consoleClientAttached());
    REQUIRE(station.beginReadScreen());
    REQUIRE(terminal.pendingReadScreens() == 1);
    // Not input, and not a Save Screen answer.
    CHECK(terminal.pendingInput() == 0);
    CHECK(terminal.pendingSaveScreens() == 0);
    std::vector<uint8_t> image;
    REQUIRE(station.tryTakeReadScreen(image));
    CHECK(terminal.pendingReadScreens() == 0);
    // One byte per position, attribute bytes included: no cursor, no AID.
    REQUIRE(image.size() == 24u * 80u);
    CHECK(image == terminal.console()->copyScreenBytes());
    CHECK(image[80 + 2] == 0xC1);
    CHECK(image[80 + 3] == 0xC2);
    CHECK(image[3 * 80 + 4] == 0x20);
    CHECK(image[3 * 80 + 5] == 0xE7);
    CHECK_FALSE(station.tryTakeReadScreen(image));
}

TEST_CASE("station backend: Read Screen cannot be sent to a display with no client")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    CHECK_FALSE(terminal.sendReadScreen());
    CHECK(terminal.pendingReadScreens() == 0);
    // Nothing is outstanding, so a Print key is still input.
    terminal.injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::None, {0x01, 0x01, 0xF6}));
    CHECK(terminal.pendingInput() == 1);
    CHECK(terminal.pendingReadScreens() == 0);
}

TEST_CASE("station backend: the console's Save Screen response is ESC 12 and the image of its own buffer")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);

    // A message pop-up's background: text, a nondisplay run, an input field
    // with a resequencing header, and an operator error line.
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x01, 0x03, 0x00, 0x00, 0x01,
                                        0x11, 0x02, 0x03, 0xC1, 0xC2, 0x27, 0xC3, 0x20,
                                        0x11, 0x04, 0x05, 0x1D, 0x48, 0x00, 0x20, 0x00, 0x02, 0xE7, 0xE8,
                                        0x13, 0x04, 0x06};
    REQUIRE(station.outputData(panel.data(), 0, static_cast<int>(panel.size())));
    const std::vector<uint8_t> error = {0x04, 0x21, 0xC5, 0xD9, 0xD9};
    REQUIRE(station.outputData(error.data(), 0, static_cast<int>(error.size())));
    const host::ConsoleDisplay::RetainedState shown = terminal.console()->captureState();
    REQUIRE(shown.firstInputField == 1);
    REQUIRE(shown.fields.size() == 1);

    // SC30-3533 Save Screen: the display answers with a Restore Screen
    // (ESC 12) whose data, sent back, rebuilds what it shows.  The model:
    // the display's own image (Clear Unit, Write To Display with its format
    // table and Insert Cursor) and its error line as a Write Error Code.
    std::vector<uint8_t> want = {0x04, 0x12};
    const std::vector<uint8_t> image = terminal.console()->screenImage(false);
    want.insert(want.end(), image.begin(), image.end());
    want.insert(want.end(), {0x04, 0x21, 0xC5, 0xD9, 0xD9});

    REQUIRE(station.beginSaveScreen());
    std::vector<uint8_t> body;
    REQUIRE(station.tryTakeSaveScreen(body));
    CHECK(body == want);

    // Sent back after the pop-up, it rebuilds the same buffer: cells, format
    // table, cursor and error line.
    const std::vector<uint8_t> popup = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x0C, 0x0A, 0xD4, 0xE2, 0xC7};
    REQUIRE(station.outputData(popup.data(), 0, static_cast<int>(popup.size())));
    REQUIRE(terminal.sendRestoreScreen(body.data(), 0, static_cast<int>(body.size())));
    const host::ConsoleDisplay::RetainedState back = terminal.console()->captureState();
    CHECK(back.screen == shown.screen);
    CHECK(back.operatorError == shown.operatorError);
    CHECK(back.cursorRow == shown.cursorRow);
    CHECK(back.cursorCol == shown.cursorCol);
    CHECK(back.firstInputField == shown.firstInputField);
    REQUIRE(back.fields.size() == shown.fields.size());
    for (std::size_t i = 0; i < back.fields.size(); i++) {
        CHECK(back.fields[i].row == shown.fields[i].row);
        CHECK(back.fields[i].col == shown.fields[i].col);
        CHECK(back.fields[i].length == shown.fields[i].length);
        CHECK(back.fields[i].ffw == shown.fields[i].ffw);
        CHECK(back.fields[i].attribute == shown.fields[i].attribute);
    }
}

TEST_CASE("station backend: the console's message-waiting indicator is terminal state, logged once per change")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00, 0x11, 0x02, 0x03, 0xC1, 0xC2};
    REQUIRE(station.outputData(panel.data(), 0, static_cast<int>(panel.size())));
    const std::vector<uint8_t> screen = terminal.console()->copyScreenBytes();
    terminal.console()->clearLog();

    CHECK_FALSE(station.messageWaiting());
    CHECK(station.setMessageWaiting(true));
    CHECK(station.messageWaiting());
    CHECK(terminal.console()->messageWaiting());
    CHECK(station.setMessageWaiting(true));
    // Neither the screen nor the keyboard changes.
    CHECK(terminal.console()->copyScreenBytes() == screen);
    CHECK_FALSE(terminal.inputEnabled());
    REQUIRE(terminal.console()->logCount() == 1);
    CHECK(terminal.console()->log()[0] == "MESSAGE WAITING ON");
    const auto history = terminal.captureDiagnosticHistory();
    REQUIRE_FALSE(history.empty());
    CHECK(history.back().opcode == WorkstationOpcode::TurnOnMessageLight);
    CHECK(history.back().data.empty());

    CHECK(station.setMessageWaiting(false));
    CHECK_FALSE(terminal.console()->messageWaiting());
    REQUIRE(terminal.console()->logCount() == 2);
    CHECK(terminal.console()->log()[1] == "MESSAGE WAITING OFF");

    // A new machine starts with the indicator off.
    CHECK(station.setMessageWaiting(true));
    terminal.resetForMachine();
    CHECK_FALSE(terminal.messageWaiting());
    CHECK_FALSE(terminal.console()->messageWaiting());
}

TEST_CASE("station backend: the console's Sys Req and Attn keys arrive as the client's out-of-band requests")
{
    monitor::Tracer trace;
    WorkstationBackend console("127.0.0.1", 0, "console", &trace, [] {});
    console.attachConsole();
    {
        WorkstationRecordFlags flags = WorkstationRecordFlags::None;
        CHECK_FALSE(console.tryTakeUnsolicitedRequest(flags));
        CHECK(console.injectConsoleControl(WorkstationRecordFlags::SystemRequest));
        REQUIRE(console.tryTakeUnsolicitedRequest(flags));
        CHECK(flags == WorkstationRecordFlags::SystemRequest);
        CHECK(console.injectConsoleControl(WorkstationRecordFlags::Attention));
        REQUIRE(console.tryTakeUnsolicitedRequest(flags));
        CHECK(flags == WorkstationRecordFlags::Attention);
    }
    // Only those two keys, and only on the console.
    CHECK_FALSE(console.injectConsoleControl(WorkstationRecordFlags::TestRequest));
    WorkstationBackend display("127.0.0.1", 0, "display", &trace, [] {});
    CHECK_FALSE(display.injectConsoleControl(WorkstationRecordFlags::SystemRequest));
}

TEST_CASE("terminal types: RFC 1205 section 2's display types and the screen each one is")
{
    using host::TerminalTypes;
    // The three 27x132 displays.
    for (const char* wide : {"IBM-3477-FC", "IBM-3477-FG", "IBM-3180-2"}) {
        CAPTURE(wide);
        CHECK(TerminalTypes::displayScreen(wide).wide());
        CHECK(TerminalTypes::describe(TerminalTypes::displayScreen(wide)) == "27x132");
    }
    // The seven 24x80 ones.
    for (const char* narrow : {"IBM-3179-2", "IBM-3196-A1", "IBM-5292-2", "IBM-5291-1", "IBM-5251-11", "IBM-5555-B01",
                               "IBM-5555-C01"}) {
        CAPTURE(narrow);
        const host::DisplayScreen screen = TerminalTypes::displayScreen(narrow);
        CHECK(screen.known());
        CHECK_FALSE(screen.wide());
        CHECK(TerminalTypes::describe(screen) == "24x80");
    }
    // Telnet compares terminal types without regard to case (RFC 1091).
    CHECK(TerminalTypes::displayScreen("ibm-3477-fc").wide());
    // A printer, or a type RFC 1205 does not list, is no display it knows.
    CHECK_FALSE(TerminalTypes::isDisplay("IBM-3812-1"));
    CHECK_FALSE(TerminalTypes::isDisplay("IBM-3477-FC-X"));
    CHECK_FALSE(TerminalTypes::isDisplay(""));
    CHECK(TerminalTypes::describe(TerminalTypes::displayScreen("XTERM")) == "unknown size");
}

TEST_CASE("station backend: Clear Unit Alternate is found as a command, not as bytes")
{
    // ESC 20 00: Clear Unit Alternate, then a Write To Display.
    const std::vector<uint8_t> wide = {0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x08, 0x11, 0x1B, 0x84, 0xC1};
    CHECK(WorkstationBackend::requestsWideScreen(wide.data(), 0, static_cast<int>(wide.size())));
    // The same command after a Clear Format Table, at an offset.
    const std::vector<uint8_t> later = {0xEE, 0xEE, 0x04, 0x50, 0x04, 0x20, 0x00};
    CHECK(WorkstationBackend::requestsWideScreen(later.data(), 2, 5));
    CHECK_FALSE(WorkstationBackend::requestsWideScreen(later.data(), 0, 4));
    // x'04 20' as an SBA to row 4 column 32, and as field data: no command.
    const std::vector<uint8_t> sba = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x04, 0x20, 0xC1, 0x04, 0x20};
    CHECK_FALSE(WorkstationBackend::requestsWideScreen(sba.data(), 0, 10));
    CHECK_FALSE(WorkstationBackend::requestsWideScreen(nullptr, 0, 0));
}

#ifndef _WIN32

namespace {

constexpr uint8_t IAC = 255, SB = 250, SE = 240, WILL = 251, DO = 253, EOR_CMD = 239;
constexpr uint8_t OPT_BINARY = 0, OPT_TTYPE = 24, OPT_EOR = 25;

struct Pair {
    int server = -1, client = -1;
    Pair()
    {
        int fds[2];
        REQUIRE(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);
        server = fds[0];
        client = fds[1];
        timeval tv{0, 200 * 1000};
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    }
    ~Pair()
    {
        if (client >= 0) ::close(client);
    }
    void write(const std::vector<uint8_t>& b) const { REQUIRE(::send(client, b.data(), b.size(), 0) == static_cast<ssize_t>(b.size())); }
};

// Answer the server's opening exactly as a 5250 client does.
void negotiate(const Pair& p, const std::string& terminalType = "IBM-3179-2")
{
    std::vector<uint8_t> b = {IAC, WILL, OPT_TTYPE, IAC, SB, OPT_TTYPE, 0};
    for (char c : terminalType) b.push_back(static_cast<uint8_t>(c));
    b.insert(b.end(), {IAC, SE, IAC, WILL, OPT_EOR, IAC, DO, OPT_EOR, IAC, WILL, OPT_BINARY, IAC, DO, OPT_BINARY});
    p.write(b);
}

template <typename Pred>
bool waitFor(Pred pred, int ms = 3000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
}

// Every logical record the server wrote, header included, with Telnet
// commands removed and IAC IAC undoubled.
struct Records {
    std::vector<std::vector<uint8_t>> records;
    std::vector<uint8_t> current;
    int state = 0;   // 0 data, 1 IAC, 2 verb, 3 SB, 4 SB IAC

    void feed(const Pair& p, int ms = 500)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        uint8_t buf[4096];
        while (std::chrono::steady_clock::now() < end) {
            ssize_t n = ::recv(p.client, buf, sizeof buf, 0);
            if (n <= 0) continue;
            for (ssize_t i = 0; i < n; i++) step(buf[i]);
        }
    }
    void step(uint8_t c)
    {
        switch (state) {
            case 0: if (c == IAC) state = 1; else current.push_back(c); break;
            case 1:
                if (c == IAC) { current.push_back(c); state = 0; }
                else if (c == EOR_CMD) { records.push_back(current); current.clear(); state = 0; }
                else if (c == SB) state = 3;
                else if (c >= WILL) state = 2;
                else state = 0;
                break;
            case 2: state = 0; break;
            case 3: if (c == IAC) state = 4; break;
            case 4: state = c == SE ? 0 : 3; break;
        }
    }
};

std::shared_ptr<host::Telnet5250Session> readySession(const Pair& p, monitor::Tracer& trace,
                                                     const std::string& terminalType = "IBM-3179-2")
{
    auto session = std::make_shared<host::Telnet5250Session>(
        p.server, "test peer", "test session", host::StationKind::Display, &trace, [](const WorkstationRecord&) {},
        [] {}, [](const std::string&, host::StationKind) {});
    session->start();
    negotiate(p, terminalType);
    REQUIRE(waitFor([&] { return session->ready(); }));
    return session;
}

std::vector<uint8_t> clientRecord(WorkstationOpcode opcode, const std::vector<uint8_t>& data)
{
    const int length = 10 + static_cast<int>(data.size());
    std::vector<uint8_t> b = {static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), 0x12, 0xA0, 0, 0, 4, 0, 0,
                              static_cast<uint8_t>(opcode)};
    b.insert(b.end(), data.begin(), data.end());
    b.push_back(IAC);
    b.push_back(EOR_CMD);
    return b;
}

}  // namespace

TEST_CASE("station backend: a client attaching to the console receives one image of the current screen")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    // A panel written with a Read Input Fields outstanding.
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x03, 0xC1, 0xC2, 0x11, 0x04, 0x05,
                                        0x1D, 0x48, 0x00, 0x20, 0x00, 0x01, 0x04, 0x42, 0x00, 0x00};
    REQUIRE(terminal.sendPut(panel.data(), 0, static_cast<int>(panel.size()), true));
    // Many earlier records; none of them is replayed.
    for (int i = 0; i < 10; i++) REQUIRE(terminal.sendDataStream(panel.data(), 0, 6));
    REQUIRE(terminal.sendPut(panel.data(), 0, static_cast<int>(panel.size()), true));

    Pair p;
    auto session = readySession(p, trace);
    Records r;
    r.feed(p, 100);
    r.records.clear();
    REQUIRE(terminal.adoptSession(session));
    r.feed(p);
    REQUIRE(r.records.size() == 1);
    const std::vector<uint8_t>& rec = r.records[0];
    REQUIRE(rec.size() > 16);
    CHECK(rec[9] == static_cast<uint8_t>(WorkstationOpcode::PutGet));
    // Clear Unit, WTD with the keyboard unlocked, ... and the read command.
    CHECK(rec[10] == 0x04);
    CHECK(rec[11] == 0x40);
    CHECK(rec[12] == 0x04);
    CHECK(rec[13] == 0x11);
    CHECK(rec[15] == 0x08);
    CHECK(std::vector<uint8_t>(rec.end() - 4, rec.end()) == std::vector<uint8_t>{0x04, 0x42, 0x00, 0x00});

    // Live output after the image is mirrored as it happens.
    const std::vector<uint8_t> more = {0x11, 0x05, 0x01, 0xC3};
    REQUIRE(terminal.sendDataStream(more.data(), 0, static_cast<int>(more.size())));
    r.feed(p);
    REQUIRE(r.records.size() == 2);
    session->dispose();
    session->waitForReader();
}

TEST_CASE("station backend: the console's Save Screen has the text its client sent")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    configuration::StationConfig config;
    devices::VirtualWorkstation station(config, terminal, trace);
    // A text screen with "A" on row 3, written as changed.
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0xF3, 0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00,
                                        0x50, 0x00, 0x10, 0x00, 0x1D, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x00, 0x00, 0x03, 0x00,
                                        0x02, 0x11, 0x98, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00,
                                        0x01, 0x20, 0xC1, 0x0C, 0x04, 0x52, 0x00, 0x00};
    REQUIRE(station.outputDataWithInvite(panel.data(), 0, static_cast<int>(panel.size())));
    Pair p;
    auto session = readySession(p, trace);
    Records r;
    r.feed(p, 100);
    REQUIRE(terminal.adoptSession(session));
    r.feed(p);

    // Help, with the line changed to "BA".
    std::vector<uint8_t> help = {3, 3, 0xF3, 0x00, 0x6A, 0xD9, 0x32, 0x00, 0xD0, 0x00, 0x00, 0x00, 0x03, 0x00, 0x02,
                                 0x5E, 0x98, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x01,
                                 0x20, 0xC2, 0xC1, 0x0C};
    help.resize(3 + 0x6A, 0x00);
    p.write(clientRecord(WorkstationOpcode::PutGet, help));
    REQUIRE(waitFor([&] { return terminal.pendingInput() == 1; }));
    std::vector<uint8_t> taken;
    REQUIRE(station.tryTakeInput(taken));
    CHECK(taken == help);

    REQUIRE(station.beginSaveScreen());
    std::vector<uint8_t> body;
    REQUIRE(station.tryTakeSaveScreen(body));
    const std::vector<uint8_t> blank = {0x04, 0x40};
    REQUIRE(station.outputData(blank.data(), 0, 2));
    REQUIRE(station.restoreScreen(body.data(), 0, static_cast<int>(body.size())));
    for (const host::ConsoleDisplay* d : {terminal.console(), &station.deviceDisplay()}) {
        CHECK(d->renderText().substr(2 * 81 + 1, 2) == "BA");
        CHECK((d->textLines()[2].f1 & 0x18) == 0);
    }
    session->dispose();
    session->waitForReader();
}

namespace {

// "DOCA" in an eight-character field at 4,6, and one at 6,6 not to be typed in.
const std::vector<uint8_t> kNamePanel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x04, 0x05, 0x1D, 0x40, 0x00, 0x20,
                                         0x00, 0x08, 0xC4, 0xD6, 0xC3, 0xC1, 0x11, 0x06, 0x05, 0x1D, 0x60, 0x00, 0x20,
                                         0x00, 0x02, 0xC1, 0xC2};

struct SavedConsole {
    monitor::Tracer trace;
    WorkstationBackend terminal{"127.0.0.1", 0, "test station", &trace, [] {}};
    configuration::StationConfig config;
    std::unique_ptr<devices::VirtualWorkstation> station;

    SavedConsole()
    {
        terminal.attachConsole();
        station = std::make_unique<devices::VirtualWorkstation>(config, terminal, trace);
        REQUIRE(station->outputDataWithInvite(kNamePanel.data(), 0, static_cast<int>(kNamePanel.size())));
    }
    std::vector<uint8_t> screenWith(const char* name)
    {
        std::vector<uint8_t> cells = terminal.console()->copyScreenBytes();
        const std::vector<uint8_t> typed = storage::Ebcdic::fromAscii(name);
        std::copy(typed.begin(), typed.end(), cells.begin() + 3 * 80 + 5);
        cells[5 * 80 + 5] = 0xE7;
        return cells;
    }
    // The next panel, and the saved one again.
    void overwriteAndRestore()
    {
        std::vector<uint8_t> body;
        REQUIRE(station->tryTakeSaveScreen(body));
        REQUIRE(body.size() > 4);
        CHECK(std::vector<uint8_t>(body.begin(), body.begin() + 4) == std::vector<uint8_t>{0x04, 0x12, 0x04, 0x40});
        const std::vector<uint8_t> blank = {0x04, 0x40};
        REQUIRE(station->outputData(blank.data(), 0, 2));
        REQUIRE(station->restoreScreen(body.data(), 0, static_cast<int>(body.size())));
    }
    void check(const std::string& name, bool modified, int row, int col)
    {
        for (const host::ConsoleDisplay* d : {terminal.console(), &station->deviceDisplay()}) {
            CHECK(d->renderText().substr(3 * 81 + 5, name.size()) == name);
            CHECK(d->renderText().substr(5 * 81 + 5, 2) == "AB");
            REQUIRE(d->fields().size() == 2);
            CHECK(d->fields()[0].mdt == modified);
            CHECK_FALSE(d->fields()[1].mdt);
            CHECK(d->cursorRow() == row);
            CHECK(d->cursorCol() == col);
        }
    }
};

}  // namespace

TEST_CASE("station backend: the console's Save Screen has what is typed on a terminal in this program")
{
    SavedConsole c;
    auto session = std::make_shared<host::LocalTerminalSession>("test", &c.trace);
    REQUIRE(c.terminal.adoptSession(session));
    std::vector<uint8_t> cells = c.screenWith("NEWNAME");
    int reads = 0;
    session->attachTerminal({[&](const WorkstationRecord& r) {
                                 if (r.opcode != WorkstationOpcode::ReadScreen) return;
                                 reads++;
                                 if (!cells.empty())
                                     session->submit(WorkstationRecord(WorkstationOpcode::ReadScreen,
                                                                       WorkstationRecordFlags::None, cells));
                             },
                             nullptr});
    // Help: the cursor and the key alone.
    REQUIRE(session->submit(keystroke(4, 13, 0xF3)));
    REQUIRE(c.station->beginSaveScreen());
    CHECK(reads == 1);
    CHECK(c.terminal.millisecondsUntilSaveAnswer() == -1);
    REQUIRE(c.terminal.pendingSaveScreens() == 1);
    c.overwriteAndRestore();
    c.check("NEWNAME", true, 4, 13);

    // One that does not answer, and none: at once, the console's own.
    cells.clear();
    REQUIRE(c.station->beginSaveScreen());
    CHECK(reads == 2);
    CHECK(c.terminal.pendingSaveScreens() == 1);
    c.overwriteAndRestore();
    c.check("NEWNAME", true, 4, 13);
    session->detachTerminal();
    REQUIRE(c.station->beginSaveScreen());
    CHECK(reads == 2);
    CHECK(c.terminal.pendingSaveScreens() == 1);
    session->dispose();
}

TEST_CASE("station backend: keys and Save Screens at the same time do not lock up")
{
    SavedConsole c;
    auto session = std::make_shared<host::LocalTerminalSession>("test", &c.trace);
    REQUIRE(c.terminal.adoptSession(session));
    const std::vector<uint8_t> cells = c.screenWith("NEWNAME");
    session->attachTerminal({[&](const WorkstationRecord& r) {
                                 if (r.opcode == WorkstationOpcode::ReadScreen)
                                     session->submit(WorkstationRecord(WorkstationOpcode::ReadScreen,
                                                                       WorkstationRecordFlags::None, cells));
                             },
                             nullptr});
    constexpr int kRounds = 3000;
    std::atomic<int> left{2};
    std::atomic<int> saved{0};
    std::thread keys([&] {
        for (int n = 0; n < kRounds; n++) session->submit(keystroke(4, 13, 0xF3));
        left--;
    });
    std::thread guest([&] {
        std::vector<uint8_t> body;
        for (int n = 0; n < kRounds; n++) {
            if (c.station->beginSaveScreen() && c.station->tryTakeSaveScreen(body)) saved++;
            c.terminal.tryTakeInput(body);
        }
        left--;
    });
    // Threads that wait for each other cannot be joined.
    if (!waitFor([&] { return left == 0; }, 60000)) {
        std::fprintf(stderr, "keys and Save Screens wait for each other\n");
        std::abort();
    }
    keys.join();
    guest.join();
    CHECK(saved == kRounds);
    session->dispose();
    session->waitForReader();
}

TEST_CASE("station backend: the console asks a TN5250 client that answers, and does not wait long")
{
    SavedConsole c;
    Pair p;
    auto session = readySession(p, c.trace);
    REQUIRE(c.terminal.adoptSession(session));
    Records r;
    r.feed(p, 200);
    const auto asked = [&] {
        r.records.clear();
        r.feed(p, 200);
        // It would lock the client's keyboard.
        for (const std::vector<uint8_t>& b : r.records)
            CHECK(b[9] != static_cast<uint8_t>(WorkstationOpcode::ReadImmediate));
        return std::count_if(r.records.begin(), r.records.end(), [](const std::vector<uint8_t>& b) {
            return b[9] == static_cast<uint8_t>(WorkstationOpcode::ReadScreen);
        });
    };
    // Not known to answer: not waited for.
    REQUIRE(c.station->beginSaveScreen());
    CHECK(c.terminal.pendingSaveScreens() == 1);
    std::vector<uint8_t> body;
    REQUIRE(c.station->tryTakeSaveScreen(body));
    CHECK(asked() == 0);

    // The first key: it is asked once.  A key can still come before the answer.
    p.write(clientRecord(WorkstationOpcode::PutGet, {4, 6, 0xF1}));
    REQUIRE(waitFor([&] { return c.terminal.pendingInput() == 1; }));
    CHECK(asked() == 1);
    p.write(clientRecord(WorkstationOpcode::NoOperation, {4, 13, 0xF6}));
    REQUIRE(waitFor([&] { return c.terminal.recordsReceived() == 2; }));
    CHECK(asked() == 0);
    p.write(clientRecord(WorkstationOpcode::NoOperation, c.screenWith("EARLY")));
    REQUIRE(waitFor([&] { return c.terminal.recordsReceived() == 3; }));
    std::vector<uint8_t> input;
    REQUIRE(c.terminal.tryTakeInput(input));
    CHECK(input.size() == 3);

    // From now on a Save Screen waits for it.
    REQUIRE(c.station->beginSaveScreen());
    CHECK(c.terminal.pendingSaveScreens() == 0);
    CHECK(c.terminal.millisecondsUntilSaveAnswer() > 0);
    CHECK_FALSE(c.station->tryTakeSaveScreen(body));
    CHECK(asked() == 1);
    p.write(clientRecord(WorkstationOpcode::NoOperation, c.screenWith("NEWNAME")));
    REQUIRE(waitFor([&] { return c.terminal.pendingSaveScreens() == 1; }));
    c.overwriteAndRestore();
    c.check("NEWNAME", true, 4, 13);

    // It stops answering: the console's own after a while, then no wait.
    REQUIRE(c.station->beginSaveScreen());
    CHECK(c.terminal.pendingSaveScreens() == 0);
    REQUIRE(waitFor([&] { return c.terminal.pendingSaveScreens() == 1; }));
    c.overwriteAndRestore();
    REQUIRE(c.station->beginSaveScreen());
    CHECK(c.terminal.pendingSaveScreens() == 1);
    REQUIRE(c.station->tryTakeSaveScreen(body));

    // The late answer is neither a key nor a screen; after it, it is asked again.
    const long long before = c.terminal.recordsReceived();
    p.write(clientRecord(WorkstationOpcode::NoOperation, c.screenWith("LATE")));
    REQUIRE(waitFor([&] { return c.terminal.recordsReceived() == before + 1; }));
    while (c.terminal.tryTakeInput(input)) CHECK(input.size() == 3);
    CHECK(c.terminal.pendingSaveScreens() == 0);
    REQUIRE(c.station->beginSaveScreen());
    CHECK(c.terminal.pendingSaveScreens() == 0);

    // Output ends the wait, and so does a client that leaves or a reset.
    const std::vector<uint8_t> more = {0x04, 0x11, 0x00, 0x00};
    REQUIRE(c.terminal.sendDataStream(more.data(), 0, static_cast<int>(more.size())));
    CHECK(c.terminal.pendingSaveScreens() == 1);
    REQUIRE(c.station->tryTakeSaveScreen(body));
    p.write(clientRecord(WorkstationOpcode::NoOperation, c.screenWith("LATE")));
    REQUIRE(waitFor([&] { return c.terminal.recordsReceived() == before + 2; }));
    REQUIRE(c.station->beginSaveScreen());
    CHECK(c.terminal.pendingSaveScreens() == 0);
    CHECK(c.terminal.millisecondsUntilSaveAnswer() > 300);
    ::close(p.client);
    p.client = -1;
    CHECK(waitFor([&] { return c.terminal.pendingSaveScreens() == 1; }, 250));
    session->dispose();
    session->waitForReader();
    c.station->powerOn();
    CHECK(c.terminal.pendingSaveScreens() == 0);
    CHECK(c.terminal.millisecondsUntilSaveAnswer() == -1);
}

TEST_CASE("station backend: a TN5250 client's Read Screen answer is claimed by the outstanding request")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    Pair p;
    auto session = readySession(p, trace);
    REQUIRE(terminal.adoptSession(session));
    Records r;
    r.feed(p, 200);
    r.records.clear();

    // Print: lib5250 sends cursor and AID as a No-op record.  It is input.
    p.write(clientRecord(WorkstationOpcode::NoOperation, {0x16, 0x03, 0xF6}));
    REQUIRE(waitFor([&] { return terminal.pendingInput() == 1; }));
    std::vector<uint8_t> stream;
    REQUIRE(terminal.tryTakeInput(stream));

    // ESC 62 as RFC 1205 opcode 08.
    REQUIRE(terminal.sendReadScreen());
    r.feed(p);
    REQUIRE(r.records.size() == 1);
    CHECK(r.records[0][9] == static_cast<uint8_t>(WorkstationOpcode::ReadScreen));
    CHECK(std::vector<uint8_t>(r.records[0].begin() + 10, r.records[0].end()) == std::vector<uint8_t>{0x04, 0x62});

    // lib5250 answers with the regen buffer in a No-op record.  However
    // short, while the read is outstanding it is the answer, not a keystroke.
    std::vector<uint8_t> regen(24 * 80, 0x40);
    regen[0] = 0x20;
    regen[1] = 0xC1;
    regen[2] = 0xF6;   // looks like an AID; it is a screen character here
    p.write(clientRecord(WorkstationOpcode::NoOperation, regen));
    REQUIRE(waitFor([&] { return terminal.pendingReadScreens() == 1; }));
    CHECK(terminal.pendingInput() == 0);
    std::vector<uint8_t> image;
    REQUIRE(terminal.tryTakeReadScreen(image));
    CHECK(image == regen);

    // Answered: the next No-op with cursor and AID is input again.
    p.write(clientRecord(WorkstationOpcode::NoOperation, {0x01, 0x01, 0xF6}));
    REQUIRE(waitFor([&] { return terminal.pendingInput() == 1; }));
    CHECK(terminal.pendingReadScreens() == 0);
    session->dispose();
    session->waitForReader();
}

TEST_CASE("station backend: an ended session clears the display and discards stale keystrokes")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    terminal.attachConsole();
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x03, 0xC1};
    REQUIRE(terminal.sendPut(panel.data(), 0, static_cast<int>(panel.size()), true));

    Pair p;
    auto session = readySession(p, trace);
    REQUIRE(terminal.adoptSession(session));
    Records r;
    r.feed(p, 200);
    r.records.clear();

    terminal.injectInput(keystroke(1, 1, 0xF1));
    terminal.endSession("test");
    CHECK(terminal.pendingInput() == 0);
    CHECK_FALSE(terminal.inputEnabled());
    r.feed(p);
    REQUIRE(r.records.size() == 1);
    CHECK(std::vector<uint8_t>(r.records[0].begin() + 10, r.records[0].end()) == std::vector<uint8_t>{0x04, 0x40});

    // A key typed on the stale screen is not input for the next session.
    p.write(clientRecord(WorkstationOpcode::PutGet, {0x01, 0x01, 0xF1}));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(terminal.pendingInput() == 0);

    // Once the next session writes, the client's keys are input again.
    REQUIRE(terminal.sendPut(panel.data(), 0, static_cast<int>(panel.size()), true));
    p.write(clientRecord(WorkstationOpcode::PutGet, {0x01, 0x01, 0xF1}));
    CHECK(waitFor([&] { return terminal.pendingInput() == 1; }));
    session->dispose();
    session->waitForReader();
}

TEST_CASE("telnet session: a client that never negotiates is dropped")
{
    monitor::Tracer trace;
    const int saved = host::Telnet5250Session::negotiationTimeoutMilliseconds();
    host::Telnet5250Session::setNegotiationTimeoutMilliseconds(300);
    Pair p;
    auto session = std::make_shared<host::Telnet5250Session>(
        p.server, "test peer", "test session", host::StationKind::Display, &trace, [](const WorkstationRecord&) {},
        [] {}, [](const std::string&, host::StationKind) {});
    session->start();
    host::Telnet5250Session::setNegotiationTimeoutMilliseconds(saved);
    CHECK(waitFor([&] { return !session->connected(); }, 3000));
    session->waitForReader();
}

TEST_CASE("telnet session: an unterminated oversized record closes the session")
{
    monitor::Tracer trace;
    Pair p;
    auto session = readySession(p, trace);
    std::vector<uint8_t> flood(static_cast<std::size_t>(host::Telnet5250Session::kMaxRecordBytes) + 100, 0x40);
    // The reader closes mid-flood, so a short write is expected.
    (void)::send(p.client, flood.data(), flood.size(), MSG_NOSIGNAL);
    CHECK(waitFor([&] { return !session->connected(); }));
    session->waitForReader();
}

TEST_CASE("telnet session: a client that stops reading cannot block a writer forever")
{
    monitor::Tracer trace;
    Pair p;
    auto session = readySession(p, trace);
    std::vector<uint8_t> screen(4000, 0x40);
    const auto start = std::chrono::steady_clock::now();
    bool failed = false;
    // The client never reads: the socket buffers fill and a write must give
    // up within the send timeout rather than block.
    for (int i = 0; i < 10000 && !failed; i++)
        failed = !session->send(WorkstationOpcode::OutputOnly, WorkstationRecordFlags::None, screen.data(), 0,
                                static_cast<int>(screen.size()));
    CHECK(failed);
    CHECK_FALSE(session->connected());
    CHECK(std::chrono::steady_clock::now() - start <
          std::chrono::milliseconds(3 * host::Telnet5250Session::kSendTimeoutMilliseconds));
    session->waitForReader();
}


TEST_CASE("machine: the system powering off clears every display, keeps its connection and spares printers")
{
    namespace fs = std::filesystem;
    monitor::Tracer trace;
    // A blank volume: nothing here reads it, the machine only opens it.
    const fs::path volume = fs::temp_directory_path() /
                            ("sim36-poweroff-volume-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&trace)));
    {
        std::vector<char> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(volume, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = volume.string();
    cfg.volumeReadOnly = true;
    configuration::StationConfig console, display, printerStation;
    console.role = "console";
    display.address = 1;
    printerStation.address = 2;
    printerStation.role = "printer";
    printerStation.deviceCode = "PB";
    cfg.stations = {console, display, printerStation};

    machine::Machine::SessionBackends backends;
    auto consoleBackend = std::make_unique<WorkstationBackend>("127.0.0.1", 0, "station 0.0", &trace, [] {});
    consoleBackend->attachConsole();
    backends["0.0"] = std::move(consoleBackend);
    backends["0.1"] = std::make_unique<WorkstationBackend>("127.0.0.1", 0, "station 0.1", &trace, [] {});
    backends["0.2"] = std::make_unique<host::PrinterBackend>("127.0.0.1", 0, "printer 0.2", &trace, [] {});
    auto* terminal = static_cast<WorkstationBackend*>(backends["0.1"].get());
    auto* printer = static_cast<host::PrinterBackend*>(backends["0.2"].get());

    {
        machine::Machine m(cfg, &backends);

        Pair p;
        auto session = readySession(p, trace);
        REQUIRE(terminal->adoptSession(session));
        // SSP's last panel, keyboard unlocked by its read.
        const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x03, 0xC1,
                                            0x04, 0x42, 0x00, 0x00};
        REQUIRE(terminal->sendPut(panel.data(), 0, static_cast<int>(panel.size()), true));
        auto* systemConsole = static_cast<WorkstationBackend*>(backends["0.0"].get());
        REQUIRE(systemConsole->sendPut(panel.data(), 0, static_cast<int>(panel.size()), true));
        REQUIRE(systemConsole->console()->copyScreenBytes()[1 * 80 + 2] == 0xC1);
        Records r;
        r.feed(p, 200);
        r.records.clear();
        REQUIRE(terminal->inputEnabled());

        m.endDisplaySessions("system powered off");

        // One record: Clear Unit alone, Output Only, so the keyboard stays
        // locked on a blank screen instead of on SSP's last panel.
        r.feed(p);
        REQUIRE(r.records.size() == 1);
        CHECK(r.records[0][9] == static_cast<uint8_t>(WorkstationOpcode::OutputOnly));
        CHECK(std::vector<uint8_t>(r.records[0].begin() + 10, r.records[0].end()) == std::vector<uint8_t>{0x04, 0x40});
        CHECK_FALSE(terminal->inputEnabled());
        // The client is not hung up on: the next IPL presents it again.
        CHECK(session->connected());
        CHECK(terminal->attached());
        // The console's own screen is blank too.
        const std::vector<uint8_t> screen = systemConsole->console()->copyScreenBytes();
        CHECK(std::all_of(screen.begin(), screen.end(), [](uint8_t b) { return b == 0x00; }));
        // A printer is not a display.
        CHECK(printer->recordsSent() == 0);

        session->dispose();
        session->waitForReader();
    }
    backends.clear();
    fs::remove(volume);
}

TEST_CASE("snapshot: a restored console presents its screen and outstanding read to a client that connects")
{
    namespace fs = std::filesystem;
    monitor::Tracer trace;
    const fs::path dir = fs::temp_directory_path() /
                         ("sim36-console-restore-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&trace)));
    fs::create_directories(dir);
    {
        std::vector<char> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(dir / "volume.img", std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = (dir / "volume.img").string();
    cfg.volumeReadOnly = true;
    cfg.volumeOverlay = true;
    cfg.stationMultiplex = false;
    configuration::StationConfig console;
    console.role = "console";
    cfg.stations = {console};

    // What a client attaching to a console gets: one record.
    auto attach = [&](WorkstationBackend& backend) {
        Pair p;
        auto session = readySession(p, trace);
        Records r;
        r.feed(p, 100);
        r.records.clear();
        REQUIRE(backend.adoptSession(session));
        r.feed(p);
        session->dispose();
        session->waitForReader();
        REQUIRE(r.records.size() == 1);
        return r.records[0];
    };

    // A panel with an input field, written with an invite: W1 waits for
    // the operator.
    const std::vector<uint8_t> panel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x03, 0xC1, 0xC2,
                                        0x11, 0x04, 0x05, 0x1D, 0x48, 0x00, 0x20, 0x00, 0x01, 0xE7};
    std::vector<uint8_t> before;
    std::vector<uint8_t> screen;
    {
        machine::Machine first(cfg);
        devices::VirtualWorkstation* w1 = first.findStation("0.0");
        REQUIRE(w1 != nullptr);
        REQUIRE(w1->outputDataWithInvite(panel.data(), 0, static_cast<int>(panel.size())));
        REQUIRE(w1->inviteOutstanding());
        REQUIRE(w1->backend().inputEnabled());
        CHECK(w1->backend().awaitingInput());
        screen = w1->backend().console()->copyScreenBytes();
        // The guest's side of that wait: the controller holds the
        // PUT-with-invite IOB until the operator answers.  It is saved.
        devices::DeviceSet::PendingCheckpoint pending = first.devices().capturePendingCheckpoint();
        pending.pendingPutWithInviteTriples = {0x1234, 0x00, 0xFE70};
        std::string failure;
        REQUIRE_MESSAGE(first.devices().restorePendingCheckpoint(pending, failure), failure);
        REQUIRE(first.devices().pendingPutWithInviteCount() == 1);
        REQUIRE_NOTHROW(monitor::MachineSnapshot::save((dir / "w1.s36").string(), cfg, &first, 0));
        before = attach(w1->backend());
    }
    // Unlocked, and ending with the read command.
    REQUIRE(before.size() > 16);
    CHECK(before[9] == static_cast<uint8_t>(WorkstationOpcode::PutGet));
    CHECK(before[15] == 0x08);
    CHECK(std::vector<uint8_t>(before.end() - 4, before.end()) == std::vector<uint8_t>{0x04, 0x52, 0x00, 0x00});

    monitor::MachineSnapshot::Loaded loaded = monitor::MachineSnapshot::load((dir / "w1.s36").string());
    REQUIRE(loaded.runtime != nullptr);
    {
        machine::Machine second(loaded.config);
        std::string failure;
        REQUIRE_MESSAGE(second.restoreCheckpoint(*loaded.runtime, failure), failure);
        CHECK(second.devices().pendingPutWithInviteCount() == 1);
        CHECK(second.devices().countPendingPutWithInvitesForUnit(0x00) == 1);
        devices::VirtualWorkstation* w1 = second.findStation("0.0");
        REQUIRE(w1 != nullptr);
        CHECK(w1->inviteOutstanding());
        CHECK(w1->backend().inputEnabled());
        CHECK(w1->backend().console()->copyScreenBytes() == screen);
        CHECK(w1->deviceDisplay().copyScreenBytes() == screen);
        // The same record a client attaching before the save got.
        CHECK(attach(w1->backend()) == before);
        // And the operator's answer is built from the restored format table.
        w1->backend().console()->typeInto(4, 6, "Y");
        REQUIRE(w1->backend().injectConsoleInput(0xF1));
        // Answered: the keyboard locks with the AID, though the guest has
        // not written since.  A key now would be type-ahead.
        CHECK(w1->backend().inputEnabled());
        CHECK_FALSE(w1->backend().awaitingInput());
        uint16_t cursor = 0;
        uint8_t aid = 0;
        REQUIRE(w1->tryTakeInputStatus(cursor, aid));
        CHECK(aid == 0xF1);
        std::vector<uint8_t> input;
        REQUIRE(w1->tryTakeInputFields(0x42, input));
        REQUIRE(input.size() == 4);
        CHECK(input[2] == 0xF1);
        CHECK(input[3] == 0xE8);
        // The guest's next panel with an invite waits for the operator again.
        REQUIRE(w1->outputDataWithInvite(panel.data(), 0, static_cast<int>(panel.size())));
        CHECK(w1->backend().awaitingInput());
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("station backend: the message-waiting indicator is RFC 1205 opcode 0B/0C, and a later client is told")
{
    monitor::Tracer trace;
    WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
    Pair p;
    auto session = readySession(p, trace);
    REQUIRE(terminal.adoptSession(session));
    Records r;
    r.feed(p, 200);
    r.records.clear();

    // The A/36 host's 5250 driver's message-waiting record: a bare
    // ten-byte header, opcode 0B on and 0C off.
    REQUIRE(terminal.setMessageWaiting(true));
    REQUIRE(terminal.setMessageWaiting(false));
    r.feed(p);
    REQUIRE(r.records.size() == 2);
    CHECK(r.records[0] == std::vector<uint8_t>{0x00, 0x0A, 0x12, 0xA0, 0x00, 0x00, 0x04, 0x00, 0x00, 0x0B});
    CHECK(r.records[1] == std::vector<uint8_t>{0x00, 0x0A, 0x12, 0xA0, 0x00, 0x00, 0x04, 0x00, 0x00, 0x0C});
    session->dispose();
    session->waitForReader();

    // On the console a client attaching while it is lit gets the image, then
    // the indicator.
    WorkstationBackend console("127.0.0.1", 0, "console", &trace, [] {});
    console.attachConsole();
    REQUIRE(console.setMessageWaiting(true));
    Pair q;
    auto second = readySession(q, trace);
    Records c;
    c.feed(q, 100);
    c.records.clear();
    REQUIRE(console.adoptSession(second));
    c.feed(q);
    REQUIRE(c.records.size() == 2);
    CHECK(c.records[1] == std::vector<uint8_t>{0x00, 0x0A, 0x12, 0xA0, 0x00, 0x00, 0x04, 0x00, 0x00, 0x0B});
    second->dispose();
    second->waitForReader();
}

TEST_CASE("snapshot: a display in text (WP) mode keeps its text lines across a save and load")
{
    namespace fs = std::filesystem;
    monitor::Tracer trace;
    const fs::path dir = fs::temp_directory_path() /
                         ("sim36-text-restore-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&trace)));
    fs::create_directories(dir);
    {
        std::vector<char> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(dir / "volume.img", std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    configuration::EmulatorConfig cfg;
    cfg.volumePath = (dir / "volume.img").string();
    cfg.volumeReadOnly = true;
    cfg.volumeOverlay = true;
    cfg.stationMultiplex = false;
    configuration::StationConfig console;
    console.role = "console";
    cfg.stations = {console};

    // DEFINE TEXT SCREEN FORMAT, then WRITE TEXT SCREEN with home 3,2 and
    // one text line at row 3 holding "AB" (SC30-3533 tables 98, 100, 101).
    const std::vector<uint8_t> screen = {0x04, 0x40, 0x04, 0xF3,
                                         0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x50, 0x00, 0x10,
                                         0x00, 0x1E, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x40, 0x00, 0x03, 0x00, 0x02,
                                         0x12, 0x80, 0x00, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00, 0x07, 0x00, 0x00, 0x01,
                                         0x00, 0x00, 0xC1, 0xC2,
                                         // a block pending that starts at 3,2
                                         0x00, 0x0E, 0xD9, 0x33, 0x00, 0xE7, 0x80, 0x40, 0xC1, 0xC2, 0x00, 0x03, 0x00, 0x02};
    std::string text;
    {
        machine::Machine first(cfg);
        devices::VirtualWorkstation* w1 = first.findStation("0.0");
        REQUIRE(w1 != nullptr);
        REQUIRE(w1->outputData(screen.data(), 0, static_cast<int>(screen.size())));
        REQUIRE(w1->deviceDisplay().textMode());
        text = w1->deviceDisplay().renderText();
        REQUIRE_NOTHROW(monitor::MachineSnapshot::save((dir / "text.s36").string(), cfg, &first, 0));
    }
    monitor::MachineSnapshot::Loaded loaded = monitor::MachineSnapshot::load((dir / "text.s36").string());
    REQUIRE(loaded.runtime != nullptr);
    {
        machine::Machine second(loaded.config);
        std::string failure;
        REQUIRE_MESSAGE(second.restoreCheckpoint(*loaded.runtime, failure), failure);
        devices::VirtualWorkstation* w1 = second.findStation("0.0");
        REQUIRE(w1 != nullptr);
        const host::ConsoleDisplay& d = w1->deviceDisplay();
        CHECK(d.textMode());
        CHECK(d.renderText() == text);
        const std::vector<uint8_t> input = d.buildInput(0xF1);
        CHECK(std::vector<uint8_t>(input.end() - 9, input.end() - 2) == std::vector<uint8_t>{0x40, 0xC1, 0xC2, 0x00, 0x03, 0x00, 0x02});
        CHECK(d.textHomeRow() == 3);
        CHECK(d.textHomeCol() == 2);
        REQUIRE(d.textLines().size() == static_cast<std::size_t>(host::ConsoleDisplay::kRows));
        CHECK(d.textLines()[2].defined);
        CHECK(d.textLines()[2].lineId == 7);
        CHECK(d.textLines()[2].page == 1);
        CHECK(d.textLines()[2].scaleLineId == 1);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("station backend: 27x132 goes to every client unchanged, and a 24x80 terminal type is reported")
{
    monitor::Tracer trace;
    const std::vector<uint8_t> wide = {0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x08, 0x11, 0x1B, 0x84, 0xC1};
    const std::vector<uint8_t> narrow = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x18, 0x50, 0xC1};

    for (const char* type : {"IBM-3179-2", "IBM-3477-FC", "IBM-3180-2", "NOT-A-5250-TYPE"}) {
        CAPTURE(type);
        const bool mismatch = std::string(type) == "IBM-3179-2";
        WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
        Pair p;
        auto session = readySession(p, trace, type);
        REQUIRE(terminal.adoptSession(session));
        Records r;
        r.feed(p, 200);
        r.records.clear();

        REQUIRE(terminal.sendPut(wide.data(), 0, static_cast<int>(wide.size()), false));
        REQUIRE(terminal.sendPut(narrow.data(), 0, static_cast<int>(narrow.size()), false));
        REQUIRE(terminal.sendPut(wide.data(), 0, static_cast<int>(wide.size()), true));
        r.feed(p);
        // What SSP wrote is what the client gets, whatever it negotiated.
        REQUIRE(r.records.size() == 3);
        CHECK(std::vector<uint8_t>(r.records[0].begin() + 10, r.records[0].end()) == wide);
        CHECK(std::vector<uint8_t>(r.records[1].begin() + 10, r.records[1].end()) == narrow);
        CHECK(std::vector<uint8_t>(r.records[2].begin() + 10, r.records[2].end()) == wide);
        // Only a client that said it is a 24x80 display counts the requests.
        CHECK(terminal.wideRequestsToNarrowClient() == (mismatch ? 2 : 0));
        CHECK(terminal.terminalDescription() ==
              std::string(type) + " (" + host::TerminalTypes::describe(host::TerminalTypes::displayScreen(type)) + ")");
        session->dispose();
        session->waitForReader();
    }
}

TEST_CASE("station backend: the console attachment passes 27x132 to its client as any display does")
{
    monitor::Tracer trace;
    const std::vector<uint8_t> wide = {0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x08, 0x11, 0x1B, 0x84, 0xC1};
    for (const char* type : {"IBM-3179-2", "IBM-3477-FC"}) {
        CAPTURE(type);
        const bool mismatch = std::string(type) == "IBM-3179-2";
        WorkstationBackend terminal("127.0.0.1", 0, "test station", &trace, [] {});
        terminal.attachConsole();
        CHECK(terminal.consoleImagesPresented() == 0);
        Pair p;
        auto session = readySession(p, trace, type);
        REQUIRE(terminal.adoptSession(session));
        // The attaching client got the console's image.
        CHECK(terminal.consoleImagesPresented() == 1);
        Records r;
        r.feed(p, 200);
        r.records.clear();
        REQUIRE(terminal.sendPut(wide.data(), 0, static_cast<int>(wide.size()), true));
        r.feed(p);
        REQUIRE(r.records.size() == 1);
        CHECK(std::vector<uint8_t>(r.records[0].begin() + 10, r.records[0].end()) == wide);
        CHECK(terminal.wideRequestsToNarrowClient() == (mismatch ? 1 : 0));
        session->dispose();
        session->waitForReader();
    }
}

TEST_CASE("telnet session: a 27x132 display type on a printer endpoint is a contradiction, not an unknown")
{
    monitor::Tracer trace;
    Pair p;
    std::string mismatchType;
    host::StationKind announced = host::StationKind::Printer;
    auto session = std::make_shared<host::Telnet5250Session>(
        p.server, "test peer", "test session", host::StationKind::Printer, &trace, [](const WorkstationRecord&) {},
        [] {}, [&](const std::string& type, host::StationKind kind) {
            mismatchType = type;
            announced = kind;
        });
    session->start();
    negotiate(p, "IBM-3477-FC");
    REQUIRE(waitFor([&] { return !mismatchType.empty(); }));
    CHECK(mismatchType == "IBM-3477-FC");
    CHECK(announced == host::StationKind::Display);
    session->dispose();
    session->waitForReader();
}

TEST_CASE("twinax display host: a client that attaches gets the whole screen, and one that leaves changes nothing")
{
    using Station = processors::microcode::TwinaxDisplayStation;
    constexpr uint64_t kTick = 10000000;   // 1 ms
    monitor::Tracer trace;
    WorkstationBackend backend("127.0.0.1", 0, "test station", &trace, [] {});
    Station station(2);
    machine::TwinaxDisplayHost host(station, backend);
    // On with nobody there, and nothing is sent to nobody.
    CHECK(station.present());
    station.receive({Station::kSetMode, 0x00});
    station.receive({Station::kLoadAddressCounter, 0x00, 0x50});
    station.receive({Station::kWriteDataLoadCursor, 0x03, 0xC1, 0xC2, 0xC3});
    station.receive({Station::kPoll});
    station.lineTime(kTick);
    CHECK(host.repaints() == 0);
    CHECK(backend.recordsDropped() == 0);

    const std::vector<uint8_t> text = {0xC1, 0xC2, 0xC3};
    const auto shows = [&text](const std::vector<uint8_t>& r) {
        return r.size() > 12 && r[10] == 0x04 && r[11] == 0x40 && std::search(r.begin(), r.end(), text.begin(), text.end()) != r.end();
    };
    for (int client = 1; client <= 2; client++) {
        CAPTURE(client);
        Pair p;
        auto session = readySession(p, trace);
        Records r;
        r.feed(p, 100);
        r.records.clear();
        REQUIRE(backend.adoptSession(session));
        // The line's time is enough: the station need not be polled.
        station.lineTime((static_cast<uint64_t>(client) * 10 + 1) * kTick);
        r.feed(p, 300);
        REQUIRE(r.records.size() == 1);
        CHECK(shows(r.records[0]));
        CHECK(host.repaints() == client);
        CHECK_FALSE(backend.attentionPending());

        // Its Enter is the station's.
        p.write(clientRecord(WorkstationOpcode::PutGet, {0x02, 0x04, 0xF1}));
        REQUIRE(waitFor([&] { return backend.pendingInput() == 1; }));
        CHECK(station.receive({Station::kAcknowledge})[1].data == 0x68);

        // An Enter no poll fetched goes with the client.
        p.write(clientRecord(WorkstationOpcode::PutGet, {0x02, 0x04, 0xF1}));
        REQUIRE(waitFor([&] { return backend.pendingInput() == 1; }));
        session->dispose();
        session->waitForReader();
        REQUIRE(waitFor([&] { return !backend.attached() && backend.powerOffPending(); }));
        station.lineTime((static_cast<uint64_t>(client) * 10 + 2) * kTick);
        CHECK(backend.pendingInput() == 0);
        CHECK(station.present());
        CHECK(station.exceptionStatus() == 0);
        CHECK(station.screenCell(80) == 0xC1);
        CHECK_FALSE(backend.powerOffPending());
    }
}

TEST_CASE("twinax display host: reset station switches the display off and on, its client stays")
{
    using Station = processors::microcode::TwinaxDisplayStation;
    constexpr uint64_t kTick = 10000000;   // 1 ms
    monitor::Tracer trace;
    WorkstationBackend backend("127.0.0.1", 0, "test station", &trace, [] {});
    Station station(2);
    machine::TwinaxDisplayHost host(station, backend);
    CHECK_FALSE(backend.powerCycle());   // nobody there
    const auto text = [&] { return station.screenCell(0x50); };
    Pair p;
    auto session = readySession(p, trace);
    REQUIRE(backend.adoptSession(session));
    station.receive({Station::kSetMode, 0x00});
    station.receive({Station::kLoadAddressCounter, 0x00, 0x50});
    station.receive({Station::kWriteDataLoadCursor, 0x03, 0xC1, 0xC2, 0xC3});
    station.receive({Station::kPoll});
    station.lineTime(kTick);
    REQUIRE(text() == 0xC1);
    const long long before = host.repaints();

    CHECK(backend.powerCycle());
    // Not before the guest's thread gets to it.
    CHECK(text() == 0xC1);
    station.lineTime(2 * kTick);
    CHECK(text() == 0x00);
    CHECK(station.present());
    CHECK(backend.attached());
    CHECK_FALSE(backend.powerCyclePending());
    CHECK_FALSE(backend.powerOffPending());
    // Off, and then testing itself: the client is blank and locked, and what
    // it sends goes nowhere.
    CHECK(station.silent());
    CHECK_FALSE(backend.inputEnabled());
    CHECK(host.repaints() == before);
    const std::vector<uint8_t> enter = {0x01, 0x01, 0xF1};
    p.write(clientRecord(WorkstationOpcode::PutGet, enter));

    // Reset again meanwhile, it starts over.
    uint64_t now = 2 * kTick;
    const auto check = [&] { station.lineTime(now += Station::kLineCheckPeriod); };
    for (int i = 0; i < 20; i++) check();
    CHECK(backend.powerCycle());
    for (int i = 0; i < Station::kPowerOnSilentChecks - 1; i++) check();
    CHECK(station.silent());

    // A client that comes in the off time gets the blank screen; what it
    // types before the display answers goes nowhere too.
    session->dispose();
    session->waitForReader();
    REQUIRE(waitFor([&] { return !backend.attached() && backend.powerOffPending(); }));
    Pair q;
    auto next = readySession(q, trace);
    REQUIRE(backend.adoptSession(next));
    station.lineTime(now += kTick);
    CHECK(host.repaints() == before + 1);
    q.write(clientRecord(WorkstationOpcode::PutGet, enter));
    REQUIRE(waitFor([&] { return backend.pendingInput() == 1; }));
    while (station.silent()) check();

    // The first poll it answers shows its screen, unlocked, with no key.
    REQUIRE(station.receive({Station::kAcknowledge}).size() == 1);
    CHECK(host.repaints() == before + 2);
    CHECK(backend.inputEnabled());
    CHECK(backend.pendingInput() == 0);
    CHECK(station.pendingKeys() == 0);
    next->dispose();
    next->waitForReader();
}

TEST_CASE("twinax display host: a client that follows another keeps its own input only")
{
    using Station = processors::microcode::TwinaxDisplayStation;
    constexpr uint64_t kTick = 10000000;   // 1 ms
    // The end of a session as the reader thread reports it, at a time the
    // test chooses.
    struct Backend : WorkstationBackend {
        using WorkstationBackend::WorkstationBackend;
        void gone(const std::shared_ptr<host::TerminalSession>& s) { onSessionGone(s); }
    };
    monitor::Tracer trace;
    Backend backend("127.0.0.1", 0, "test station", &trace, [] {});
    Station station(2);
    machine::TwinaxDisplayHost host(station, backend);
    station.receive({Station::kSetMode, 0x00});
    station.receive({Station::kPoll});

    Pair a;
    auto first = readySession(a, trace);
    REQUIRE(backend.adoptSession(first));
    station.lineTime(kTick);
    a.write(clientRecord(WorkstationOpcode::PutGet, {0x02, 0x04, 0xF1}));
    REQUIRE(waitFor([&] { return backend.pendingInput() == 1; }));
    first->dispose();
    first->waitForReader();
    REQUIRE(waitFor([&] { return !backend.attached() && backend.powerOffPending(); }));
    // The latch is late: the second client is there before it is seen.
    REQUIRE(backend.takePowerOffPending());

    Pair b;
    auto second = readySession(b, trace);
    REQUIRE(backend.adoptSession(second));
    station.lineTime(2 * kTick);
    CHECK(backend.pendingInput() == 0);
    CHECK(backend.inputEnabled());
    b.write(clientRecord(WorkstationOpcode::PutGet, {0x02, 0x04, 0xF1}));
    REQUIRE(waitFor([&] { return backend.pendingInput() == 1; }));
    backend.gone(first);
    REQUIRE(backend.powerOffPending());
    station.lineTime(3 * kTick);
    CHECK_FALSE(backend.powerOffPending());
    CHECK(backend.pendingInput() == 1);
    CHECK(backend.inputEnabled());
    second->dispose();
    second->waitForReader();
}

TEST_CASE("snapshot: a microcode display's client may stay attached, its waiting input may not")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("sim36-display-snapshot-" + test::processTag());
    fs::create_directories(dir);
    const auto fill = [&dir](const char* name, int words, uint16_t word) {
        std::ofstream out(dir / name, std::ios::binary);
        for (int i = 0; i < words; i++) out.put(static_cast<char>(word >> 8)).put(static_cast<char>(word & 0xFF));
        return (dir / name).string();
    };
    configuration::EmulatorConfig cfg;
    cfg.volumePath = fill("volume.img", 64 * 128, 0);
    cfg.volumeOverlay = true;
    cfg.volumeReadOnly = true;
    cfg.stationMultiplex = false;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.firmwarePaths["5362"] = fill("ros.bin", 4096, 0x10FE);
    configuration::StationConfig console, display;
    console.role = "console";
    display.role = "display";
    display.address = 2;
    cfg.stations = {console, display};
    {
        machine::Machine m(cfg);
        WorkstationBackend& backend = m.findStation("0.2")->backend();
        const std::string file = (dir / "point.s36").string();
        const auto save = [&]() -> std::string {
            std::error_code ec;
            fs::remove(file, ec);
            try {
                monitor::MachineSnapshot::save(file, cfg, &m, 0);
            } catch (const std::runtime_error& e) {
                CHECK_FALSE(fs::exists(file));
                return e.what();
            }
            CHECK(fs::exists(file));
            return "";
        };
        const std::string refused =
            "save snapshot must wait: station 0.2 has input waiting; run the machine until it is taken";
        Pair p;
        auto session = readySession(p, m.trace);
        REQUIRE(backend.adoptSession(session));
        CHECK(save() == "");

        // The client answers only once something was written to it.
        const std::vector<uint8_t> clear = {0x04, 0x40};
        REQUIRE(backend.sendDataStream(clear.data(), 0, 2));
        p.write(clientRecord(WorkstationOpcode::PutGet, {0x02, 0x04, 0xF1}));
        REQUIRE(waitFor([&] { return backend.pendingInput() == 1; }));
        CHECK(save() == refused);
        WorkstationRecord taken;
        REQUIRE(backend.tryReceive(taken));
        CHECK(save() == "");

        backend.injectInput(WorkstationRecord(WorkstationOpcode::NoOperation, WorkstationRecordFlags::Attention, {}));
        REQUIRE(backend.unsolicitedRequestPending());
        CHECK(save() == refused);
        WorkstationRecordFlags flags;
        REQUIRE(backend.tryTakeUnsolicitedRequest(flags));
        CHECK(save() == "");
        session->dispose();
        session->waitForReader();
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("twinax printer: a TN5250 client gets its startup response before the print data that waited")
{
    using Station = processors::microcode::TwinaxPrinterStation;
    monitor::Tracer trace;
    // The reader thread rings the machine between the end of the negotiation
    // and the startup response: the printer is offered its block just there.
    std::function<void()> bell;
    host::PrinterBackend backend("127.0.0.1", 0, "printer 0.1", &trace, [&bell] { if (bell) bell(); });
    configuration::StationConfig cfg;
    cfg.address = 1;
    cfg.role = "printer";
    cfg.deviceCode = "PB";
    devices::VirtualPrinter printer(cfg, backend, trace);
    machine::TwinaxPrinterHost host(printer, 0x20);
    Station& station = host.station();
    station.receive({0x13, 0x00});
    station.receive({Station::kWriteData});
    station.receive({0x01, 0xC1, 0x15});
    const std::vector<uint8_t> direct = {0xC2, 0x15};

    Pair p;
    auto session = std::make_shared<host::Telnet5250Session>(
        p.server, "test peer", "test session", host::StationKind::Printer, &trace, [](const WorkstationRecord&) {},
        [] {}, [](const std::string&, host::StationKind) {});
    REQUIRE(backend.adoptSession(session));   // installed first, as the listener does
    std::atomic<int> gap{0};
    uint64_t now = 0;
    bell = [&] {
        if (!session->ready()) return;
        gap++;
        CHECK_FALSE(host.ready());
        CHECK_FALSE(backend.sendDataStream(direct.data(), 0, 2));
        station.lineTime(now += Station::kRetryPeriod);
    };
    session->start();
    negotiate(p, "IBM-3812-1");
    REQUIRE(waitFor([&] { return backend.startupResponsesSent() == 1 && host.ready(); }));
    CHECK(gap == 1);
    station.lineTime(now += Station::kRetryPeriod);
    CHECK(station.bytesPrinted() == 2);
    Records r;
    r.feed(p);
    REQUIRE(r.records.size() == 2);
    const std::vector<uint8_t> started = {0xC9, 0xF9, 0xF0, 0xF2};   // I902
    CHECK(std::search(r.records[0].begin(), r.records[0].end(), started.begin(), started.end()) != r.records[0].end());
    CHECK(std::vector<uint8_t>(r.records[1].end() - 2, r.records[1].end()) == std::vector<uint8_t>{0xC1, 0x15});
    session->dispose();
    session->waitForReader();
}

TEST_CASE("snapshot: a microcode printer's TN5250 client may stay attached, its job in progress may not")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("sim36-printer-snapshot-" + test::processTag());
    fs::create_directories(dir);
    const auto fill = [&dir](const char* name, int words, uint16_t word) {
        std::ofstream out(dir / name, std::ios::binary);
        for (int i = 0; i < words; i++) out.put(static_cast<char>(word >> 8)).put(static_cast<char>(word & 0xFF));
        return (dir / name).string();
    };
    configuration::EmulatorConfig cfg;
    cfg.volumePath = fill("volume.img", 64 * 128, 0);
    cfg.volumeOverlay = true;
    cfg.volumeReadOnly = true;
    cfg.stationMultiplex = false;
    cfg.model = "5362";
    cfg.cspType = "microcode";
    cfg.firmwarePaths["5362"] = fill("ros.bin", 4096, 0x10FE);
    configuration::StationConfig console, printer;
    console.role = "console";
    printer.role = "printer";
    printer.address = 1;
    printer.deviceCode = "PB";
    cfg.stations = {console, printer};
    {
        machine::Machine m(cfg);
        devices::VirtualPrinter* p01 = m.findPrinter("0.1");
        REQUIRE(p01 != nullptr);
        const std::string file = (dir / "point.s36").string();
        const auto save = [&]() -> std::string {
            std::error_code ec;
            fs::remove(file, ec);
            try {
                monitor::MachineSnapshot::save(file, cfg, &m, 0);
            } catch (const std::runtime_error& e) {
                CHECK_FALSE(fs::exists(file));
                return e.what();
            }
            CHECK(fs::exists(file));
            return "";
        };
        Pair p;
        auto session = std::make_shared<host::Telnet5250Session>(
            p.server, "test peer", "test session", host::StationKind::Printer, &m.trace, [](const WorkstationRecord&) {},
            [] {}, [](const std::string&, host::StationKind) {});
        session->start();
        negotiate(p, "IBM-3812-1");
        REQUIRE(waitFor([&] { return session->ready(); }));
        REQUIRE(p01->backend().adoptSession(session));
        CHECK(save() == "");
        const std::vector<uint8_t> line = {0xC1, 0x15};
        REQUIRE(p01->outputData(line.data(), 0, 2));
        CHECK(save() == "save snapshot must wait: printer 0.1 has a job with its client; run the machine until it ends");
        REQUIRE(p01->endJob());
        CHECK(save() == "");
        session->dispose();
        session->waitForReader();
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("twinax printer: a TN5250 client that leaves in mid-job leaves the printer not ready, and the next one gets the rest")
{
    using Station = processors::microcode::TwinaxPrinterStation;
    monitor::Tracer trace;
    host::PrinterBackend backend("127.0.0.1", 0, "printer 0.1", &trace, [] {});
    configuration::StationConfig cfg;
    cfg.address = 1;
    cfg.role = "printer";
    cfg.deviceCode = "PB";
    devices::VirtualPrinter printer(cfg, backend, trace);
    machine::TwinaxPrinterHost host(printer, 0x20);
    Station& station = host.station();
    const auto join = [&](const Pair& p) {
        auto session = std::make_shared<host::Telnet5250Session>(
            p.server, "test peer", "test session", host::StationKind::Printer, &trace, [](const WorkstationRecord&) {},
            [] {}, [](const std::string&, host::StationKind) {});
        session->start();
        negotiate(p, "IBM-3812-1");
        REQUIRE(waitFor([&] { return session->ready(); }));
        REQUIRE(backend.adoptSession(session));
    };
    const auto block = [&](uint8_t character) {
        station.receive({Station::kWriteData});
        station.receive({0x01, character, 0x15});
    };
    // Frame 1, 20: not available.
    const auto away = [&] { return (station.receive({0x10}).at(0).data & 0x20) != 0; };
    station.receive({0x13, 0x00});
    CHECK(away());
    {
        Pair p;
        join(p);
        CHECK_FALSE(away());
        block(0xC1);
        CHECK(station.bytesPrinted() == 2);
        ::close(p.client);
        p.client = -1;
        CHECK(waitFor(away));
    }
    block(0xC2);
    CHECK(station.bytesPrinted() == 2);
    Pair second;
    join(second);
    CHECK(host.ready());
    station.lineTime(10'000'000'000ULL);
    CHECK(station.bytesPrinted() == 4);
    CHECK_FALSE(away());
}

#endif
