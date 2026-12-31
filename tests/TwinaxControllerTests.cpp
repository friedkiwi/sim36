// SIM/36's own work station controller, driving our display station model
// (and a small printer) over a cable in memory, on a clock the test turns.
#include <doctest/doctest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "Devices/DeviceCodes.h"
#include "Devices/TwinaxController.h"
#include "Devices/WorkStationController.h"
#include "Host/StationBackend.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Storage/Ebcdic.h"

using namespace sim36;
using Bytes = std::vector<uint8_t>;
using Station = processors::microcode::TwinaxDisplayStation;

namespace {

Bytes text(const std::string& s) { return storage::Ebcdic::fromAscii(s); }

Bytes operator+(Bytes a, const Bytes& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// A printer with one receive buffer, which the test empties.
struct Printer {
    bool modeSet = false, level = false, writing = false, full = false, asked = false;
    Bytes paper;

    Bytes receive(const Bytes& m)
    {
        switch (m[0]) {
        case 0x10: case 0x30:
            if (m[0] == 0x30) level = !level;
            if (!modeSet) return {0x0E};
            return {static_cast<uint8_t>(level ? 0x01 : 0x00), static_cast<uint8_t>(full ? 0x20 : 0x00)};
        case 0x13: modeSet = true; return {};
        case 0x0C: asked = true; return {};
        case 0x00: return asked ? Bytes{0xAC} : Bytes{};
        case 0x1E:
            CHECK_FALSE(full);
            writing = true;
            return {};
        case 0x01:
            CHECK(writing);
            CHECK(m.size() <= 257);
            paper.insert(paper.end(), m.begin() + 1, m.end());
            writing = false;
            full = true;
            return {};
        default: return {};
        }
    }
};

struct Cable final : host::TwinaxCable {
    bool plugged = true;
    std::map<int, std::unique_ptr<Station>> displays;
    std::map<int, Printer> printers;
    std::size_t longest = 0;
    int parityErrors = 0;
    // Lose every nth write command that comes ahead of its data.
    int loseWrites = 0, writes = 0;
    bool refused = false;
    int refusals = 0;

    bool connected() const override { return plugged; }
    std::vector<host::TwinaxFrame> exchange(const std::vector<host::TwinaxFrame>& message) override
    {
        const int address = message.front().address;
        Bytes bytes;
        for (const auto& f : message) bytes.push_back(f.data);
        if (bytes[0] != 0x01) longest = std::max(longest, bytes.size());
        std::vector<host::TwinaxFrame> answer;
        // A lost write command: the station refuses the data that follows.
        if (loseWrites > 0 && (bytes[0] == 0x1D || bytes[0] == 0x1E) && ++writes % loseWrites == 0) {
            refused = true;
            return answer;
        }
        if (refused && bytes[0] == 0x01) return answer;
        if (refused && (bytes[0] & 0x1F) == 0x10) {
            refusals++;
            return {{0x04, static_cast<uint8_t>(address)}, {0x00, static_cast<uint8_t>(address)}};
        }
        if (refused && bytes[0] == 0x05) refused = false;
        if (auto d = displays.find(address); d != displays.end()) {
            for (const auto& f : d->second->receive(bytes)) answer.push_back({f.data, f.address});
            if (parityErrors > 0 && (bytes[0] & 0x0F) == 0 && bytes[0] >= 0x10 && !answer.empty()) {
                parityErrors--;
                answer[0].data |= Station::kStatusLineParity;
            }
        } else if (auto p = printers.find(address); p != printers.end()) {
            for (const uint8_t b : p->second.receive(bytes)) answer.push_back({b, static_cast<uint8_t>(address)});
        }
        return answer;
    }
};

struct Bus {
    monitor::Tracer trace;
    Cable cable;
    std::atomic<int> rings{0};
    std::vector<std::unique_ptr<host::WorkstationBackend>> idle;
    std::vector<std::unique_ptr<devices::TwinaxWorkstation>> stations;
    std::vector<std::unique_ptr<devices::TwinaxPrinter>> printers;
    std::unique_ptr<devices::TwinaxController> controller;
    int64_t now = 0;

    explicit Bus(int bus = 0)
    {
        std::array<devices::TwinaxController::Address, devices::TwinaxController::kAddresses> addresses;
        for (int a = 0; a < devices::TwinaxController::kAddresses; a++) {
            configuration::StationConfig s;
            s.port = bus;
            s.address = a;
            idle.push_back(std::make_unique<host::WorkstationBackend>("127.0.0.1", 0, "idle", &trace, [] {}));
            stations.push_back(std::make_unique<devices::TwinaxWorkstation>(s, true, *idle.back(), trace, [this] { rings++; }));
            printers.push_back(std::make_unique<devices::TwinaxPrinter>(s.id(), trace));
            addresses[static_cast<std::size_t>(a)] = {stations.back().get(), printers.back().get()};
        }
        controller = std::make_unique<devices::TwinaxController>(cable, bus, addresses, trace);
    }
    Station& plug(int address)
    {
        cable.displays[address] = std::make_unique<Station>(static_cast<uint8_t>(address));
        return *cable.displays[address];
    }
    void run(int milliseconds)
    {
        const int64_t until = now + milliseconds;
        while (now < until) {
            now += controller->round(now);
            for (auto& [a, d] : cable.displays) d->lineTime(static_cast<uint64_t>(now) * 10000000ULL);
        }
    }
    void put(int address, const Bytes& stream, bool invite = false)
    {
        auto& s = *stations[static_cast<std::size_t>(address)];
        if (invite) s.outputDataWithInvite(stream.data(), 0, static_cast<int>(stream.size()));
        else s.outputData(stream.data(), 0, static_cast<int>(stream.size()));
    }
};

const Bytes kPanel = Bytes{0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 2, 5} + text("Sign on") +
                     Bytes{0x11, 5, 10, 0x1D, 0x40, 0x00, 0x24, 0x00, 0x08};

}  // namespace

TEST_CASE("twinax controller: stations are found, and the panel painted, by the exchange alone")
{
    Bus b;
    CHECK(b.stations[0]->attached());        // the console is part of the machine
    CHECK_FALSE(b.stations[1]->attached());
    b.put(0, kPanel, true);
    b.run(1000);                             // a silent cable
    Station& console = b.plug(0);
    Station& other = b.plug(3);
    b.run(1500);

    CHECK(console.renderRow(1).substr(4, 7) == "Sign on");
    CHECK(console.cell(4, 9) == 0x24);
    CHECK(console.cursor() == 4 * 80 + 10);
    CHECK((console.indicators() & 0x02) == 0);
    CHECK_FALSE(b.stations[0]->attentionPending());
    CHECK(b.stations[3]->attached());
    CHECK(b.stations[3]->takeAttentionPending());
    CHECK((other.indicators() & 0x02) != 0);
    CHECK_FALSE(b.stations[2]->attached());
    CHECK(b.cable.longest <= devices::TwinaxController::kQueue);
    CHECK(console.unmodelledCounts().empty());
    CHECK(console.quietResets() == 0);
}

TEST_CASE("twinax controller: keys reach the field and the AID answers the invite")
{
    Bus b;
    Station& console = b.plug(0);
    b.put(0, kPanel, true);
    b.run(1500);
    REQUIRE(console.typeText("qsecofr"));
    b.run(2000);
    CHECK(console.renderRow(4).substr(10, 7) == "qsecofr");
    CHECK(console.cursor() == 4 * 80 + 17);
    Bytes enter;
    REQUIRE(Station::keyCodes("Enter", enter));
    console.pressKeys(enter);
    b.run(200);
    CHECK((console.indicators() & 0x02) != 0);

    auto& s = *b.stations[0];
    CHECK(s.takeAttentionPending());
    CHECK(s.inputStatusPending());
    CHECK_FALSE(s.tryCompleteInviteResponse());
    uint16_t cursor = 0;
    uint8_t aid = 0;
    REQUIRE(s.tryTakeInputStatus(cursor, aid));
    CHECK(cursor == 0x0512);
    CHECK(aid == 0xF1);
    REQUIRE(s.tryCompleteInviteResponse());
    CHECK_FALSE(s.inviteOutstanding());
    CHECK(s.retainedDeviceInput());
    Bytes fields;
    REQUIRE(s.tryTakeInputFields(0x22, fields));
    CHECK(fields == Bytes{5, 18, 0xF1, 0x11, 5, 11} + text("qsecofr"));
    CHECK(s.pendingInput() == 0);
}

TEST_CASE("twinax controller: an unplugged station is powered off, the console is not")
{
    Bus b;
    b.plug(0);
    b.plug(1);
    b.put(0, kPanel, true);
    b.run(1500);
    REQUIRE(b.stations[1]->takeAttentionPending());
    b.cable.plugged = false;
    b.run(200);
    CHECK_FALSE(b.stations[1]->attached());
    CHECK(b.stations[1]->takePowerOffPending());
    CHECK(b.stations[0]->attached());
    CHECK_FALSE(b.stations[0]->takePowerOffPending());

    // The displays reset themselves on a dead line and stay silent for a
    // while; then both are found again.
    b.run(3000);
    b.cable.plugged = true;
    b.run(15000);
    CHECK(b.cable.displays[0]->quietResets() == 1);
    CHECK(b.stations[1]->attached());
    CHECK(b.stations[1]->takeAttentionPending());
    CHECK(b.cable.displays[0]->renderRow(1).substr(4, 7) == "Sign on");
}

TEST_CASE("twinax controller: a line parity error has the screen sent again")
{
    Bus b;
    Station& console = b.plug(0);
    b.put(0, kPanel, true);
    b.run(1500);
    b.cable.parityErrors = 2;
    b.run(500);
    CHECK(b.cable.parityErrors == 0);
    CHECK(console.renderRow(1).substr(4, 7) == "Sign on");
}

TEST_CASE("twinax controller: a write command lost before its data is sent again with it")
{
    Bus b;
    Station& console = b.plug(0);
    b.cable.printers[1];
    b.run(1500);
    b.cable.loseWrites = 4;
    Bytes stream = {0x04, 0x40, 0x04, 0x11, 0x00, 0x00};
    for (uint8_t row = 1; row <= 6; row++) stream = stream + Bytes{0x11, row, 2} + text("A line of text on the screen");
    b.put(0, stream);
    b.run(3000);
    CHECK(b.cable.refusals > 0);
    for (int row = 0; row < 6; row++) CHECK(console.renderRow(row).substr(1, 28) == "A line of text on the screen");

    const Bytes job(256, 0xC1);
    auto& p = *b.printers[1];
    b.cable.loseWrites = 2;
    b.cable.writes = 0;
    p.sendDataStream(job.data(), 0, 256);
    p.sendDataStream(job.data(), 0, 256);
    b.run(200);
    b.cable.printers[1].full = false;
    b.run(500);
    CHECK(b.cable.printers[1].paper.size() == 512);
}

TEST_CASE("twinax controller: 27 x 132, the alarm, message waiting and the error line")
{
    Bus b;
    Station& console = b.plug(0);
    b.put(0, Bytes{0x04, 0x20, 0x00, 0x04, 0x11, 0x00, 0x05, 0x11, 27, 100} + text("wide"));
    b.run(1500);
    CHECK(console.wide());
    CHECK(console.renderRow(26).substr(99, 4) == "wide");
    CHECK((console.indicators() & 0x80) != 0);
    b.stations[0]->setMessageWaiting(false);
    b.put(0, kPanel, true);
    b.run(500);
    CHECK_FALSE(console.wide());
    CHECK(console.renderRow(1).substr(4, 7) == "Sign on");
    CHECK((console.indicators() & 0x80) == 0);
    b.put(0, Bytes{0x04, 0x21, 0x22} + text("SYS-0001"));
    b.run(500);
    CHECK(console.renderRow(23).substr(1, 8) == "SYS-0001");
    CHECK((console.controlByte() & Station::kControlCursorBlink) != 0);
    console.pressKey(0x7E);
    b.run(500);
    CHECK(console.renderRow(23).find_first_not_of(' ') == std::string::npos);
}

TEST_CASE("twinax controller: a screen saved and restored is painted again")
{
    Bus b;
    Station& console = b.plug(0);
    auto& s = *b.stations[0];
    b.put(0, kPanel, true);
    b.run(1500);
    REQUIRE(s.beginSaveScreen());
    Bytes saved;
    REQUIRE(s.tryTakeSaveScreen(saved));
    b.put(0, Bytes{0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 9, 9} + text("Help"));
    b.run(500);
    CHECK(console.renderRow(8).substr(8, 4) == "Help");
    REQUIRE(s.restoreScreen(saved.data(), 0, static_cast<int>(saved.size())));
    b.run(500);
    CHECK(console.renderRow(8).substr(8, 4) == "    ");
    CHECK(console.renderRow(1).substr(4, 7) == "Sign on");
}

TEST_CASE("twinax controller: a text screen is typed on")
{
    Bus b;
    Station& console = b.plug(0);
    // DEFINE TEXT SCREEN FORMAT, insert mode, and a line on row 3 that ends
    // the page.
    b.put(0, Bytes{0x04, 0x40, 0x04, 0xF3, 0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x50, 0x00, 0x10,
                   0x00, 0x1C, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x00, 0x00, 0x03, 0x00, 0x02,
                   0x10, 0x80, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x01, 0x20, 0x0C,
                   0x00, 0x07, 0xD9, 0x33, 0x00, 0xA7, 0x00}, false);
    const Bytes read = {0x04, 0xF3, 0x00, 0x08, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x28};
    b.put(0, read, true);
    b.run(1500);
    CHECK(console.cursor() == 2 * 80 + 1);
    REQUIRE(console.typeText("leter"));
    b.run(500);
    Bytes left;
    REQUIRE(Station::keyCodes("Left", left));
    for (int n = 0; n < 3; n++) console.pressKeys(left);
    b.run(500);
    REQUIRE(console.typeText("t"));
    b.run(500);
    CHECK(console.renderRow(2).substr(1, 6) == "letter");
    CHECK(console.cursor() == 2 * 80 + 4);
}

TEST_CASE("twinax controller: an ordinary read of a text screen has its changed lines")
{
    Bus b;
    Station& console = b.plug(0);
    b.put(0, Bytes{0x04, 0x40, 0x04, 0xF3, 0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x50, 0x00, 0x10,
                   0x00, 0x1C, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x00, 0x00, 0x03, 0x00, 0x02,
                   0x10, 0x80, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x01, 0x20, 0x0C}, false);
    b.put(0, Bytes{0x04, 0x52, 0x00, 0x00}, true);
    b.run(1500);
    REQUIRE(console.typeText("ab"));
    b.run(500);
    Bytes enter;
    REQUIRE(Station::keyCodes("Enter", enter));
    console.pressKeys(enter);
    b.run(200);
    auto& s = *b.stations[0];
    uint16_t cursor = 0;
    uint8_t aid = 0;
    REQUIRE(s.tryTakeInputStatus(cursor, aid));
    REQUIRE(s.tryCompleteInviteResponse());
    Bytes sent;
    REQUIRE(s.tryTakeInputFields(0x42, sent));
    REQUIRE(sent.size() == 3 + 12 + 14 + 80 + 16);
    CHECK(sent[6] == 0x32);
    CHECK(Bytes(sent.begin() + 30, sent.begin() + 32) == Bytes{0x81, 0x82});
}

TEST_CASE("twinax controller: Attn is a request, not input")
{
    Bus b;
    Station& console = b.plug(0);
    b.put(0, kPanel, true);
    b.run(1500);
    console.pressKey(0x7C);
    b.run(200);
    auto& s = *b.stations[0];
    CHECK(s.takeAttentionPending());
    CHECK(s.pendingInput() == 0);
    host::WorkstationRecordFlags flags{};
    REQUIRE(s.tryTakeRequest(flags));
    CHECK(flags == host::WorkstationRecordFlags::Attention);
}

TEST_CASE("twinax controller: a printer is told by its identification and sent data as it has room")
{
    Bus b(1);
    b.cable.printers[2];
    b.run(1500);
    auto& p = *b.printers[2];
    REQUIRE(p.attached());
    CHECK(p.deviceCode() == "PG");
    CHECK_FALSE(b.stations[2]->attached());
    Bytes job(600, 0xC1);
    REQUIRE(p.sendDataStream(job.data(), 0, 600));
    b.run(500);
    CHECK(b.cable.printers[2].paper.size() == 256);
    for (int n = 0; n < 3; n++) {
        b.cable.printers[2].full = false;
        b.run(500);
    }
    CHECK(b.cable.printers[2].paper == job);
    b.cable.printers.clear();
    b.run(1000);
    CHECK_FALSE(p.attached());
    CHECK_FALSE(p.sendDataStream(job.data(), 0, 600));
}

TEST_CASE("twinax controller: Cmd and a letter on a text screen, and on another")
{
    const Bytes commandB = {0x6F, 0x05};
    Bus b;
    Station& console = b.plug(0);
    // DEFINE TEXT SCREEN FORMAT, and a line on row 3 that ends the page.
    b.put(0, Bytes{0x04, 0x40, 0x04, 0xF3, 0x00, 0x0D, 0xD9, 0x34, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x50, 0x00, 0x10,
                   0x00, 0x1C, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x00, 0x00, 0x03, 0x00, 0x02,
                   0x10, 0x80, 0x01, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x01, 0x20, 0x0C,
                   0x00, 0x07, 0xD9, 0x33, 0x00, 0xA7, 0x00}, false);
    b.put(0, Bytes{0x04, 0xF3, 0x00, 0x08, 0xD9, 0x36, 0x00, 0x80, 0x20, 0x28}, true);
    b.run(1500);
    console.pressKeys(commandB);
    b.run(500);
    REQUIRE(console.typeText("a"));
    b.run(500);
    CHECK(console.cell(2, 1) == 0x22);
    CHECK(console.cell(2, 2) == 0x81);
    CHECK(console.cursor() == 2 * 80 + 3);

    Station& panel = b.plug(1);
    b.put(1, kPanel, true);
    b.run(1500);
    panel.pressKeys(commandB);
    b.run(500);
    CHECK(panel.renderRow(23).find("0003") != std::string::npos);
}

TEST_CASE("twinax controller: a slot on a cable is what answered until it is configured")
{
    Bus b(1);
    const auto slotFor = [&](int a, bool printerDeclared) {
        struct Print final : devices::IPrinterBackend {
            devices::TwinaxPrinter& p;
            explicit Print(devices::TwinaxPrinter& q) : p(q) {}
            std::string name() const override { return p.name(); }
            bool attached() const override { return p.attached(); }
            bool ready() const override { return p.ready(); }
            bool sendDataStream(const uint8_t* d, int o, int n) override { return p.sendDataStream(d, o, n); }
            bool endJob() override { return p.endJob(); }
        };
        auto& printer = *b.printers[static_cast<std::size_t>(a)];
        return devices::WorkStationSlot(1, a, printerDeclared ? "PB" : "11", printerDeclared,
                                        std::make_unique<devices::VirtualWorkstationBackend>(*b.stations[static_cast<std::size_t>(a)]),
                                        std::make_unique<Print>(printer), false, [&printer] { return printer.deviceCode(); });
    };
    auto display = slotFor(1, true);
    auto printer = slotFor(2, false);
    display.settleKind();
    printer.settleKind();
    CHECK(display.isPrinter);
    CHECK_FALSE(printer.isPrinter);
    b.plug(1);
    b.cable.printers[2];
    b.run(1500);
    display.settleKind();
    printer.settleKind();
    CHECK_FALSE(display.isPrinter);
    CHECK_FALSE(display.device.isPrinter());
    CHECK(printer.isPrinter);
    CHECK(printer.device.family == 0x2C);
    display.configure({0x11, 0x20, 0, 0x11, 0, 0});
    CHECK(display.isPrinter);
    display.settleKind();
    CHECK(display.isPrinter);
}

TEST_CASE("twinax controller: the guest writes and reads while the operator types")
{
    // The controller on its own thread, the guest on this one.  The models'
    // lineTime stands still, so a slow host cannot make a display reset.
    Bus b;
    Station& console = b.plug(0);
    b.plug(1);
    b.cable.printers[2];
    auto& s = *b.stations[0];
    auto& other = *b.stations[1];
    b.controller->start();
    Bytes enter;
    REQUIRE(Station::keyCodes("Enter", enter));
    const auto waitFor = [](const std::function<bool()>& what) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < end) {
            if (what()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    REQUIRE(waitFor([&] { return other.attached(); }));
    for (int n = 0; n < 12; n++) {
        b.put(0, kPanel, true);
        REQUIRE(console.typeText("abc"));
        console.pressKeys(enter);
        // The guest is busy on both displays while the keys come in.
        uint16_t cursor = 0;
        uint8_t aid = 0;
        REQUIRE(waitFor([&] {
            b.put(1, kPanel);
            b.put(0, Bytes{0x04, 0x11, 0x00, 0x00, 0x11, 9, 9} + text("busy"));
            other.setMessageWaiting(n % 2 == 0);
            const Bytes line(40, 0xC1);
            b.printers[2]->sendDataStream(line.data(), 0, 40);
            (void)s.statusText();
            (void)b.printers[2]->statusText();
            s.takeAttentionPending();
            return s.tryTakeInputStatus(cursor, aid);
        }));
        CHECK(aid == 0xF1);
        Bytes fields;
        REQUIRE(s.tryTakeInputFields(0x22, fields));
        CHECK(fields == Bytes{5, 14, 0xF1, 0x11, 5, 11} + text("abc"));
        REQUIRE(s.beginSaveScreen());
        Bytes saved;
        REQUIRE(s.tryTakeSaveScreen(saved));
        CHECK(s.restoreScreen(saved.data(), 0, static_cast<int>(saved.size())));
    }
    b.controller->stop();
}
