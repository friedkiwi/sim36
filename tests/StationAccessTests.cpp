// How a display station is reached: the settings, the terminals inside the
// program, and hanging up on or power cycling a station's client.
#include <doctest/doctest.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Host/LocalTerminals.h"
#include "Host/OperatorIo.h"
#include "Host/Sockets.h"
#include "Host/StationBackend.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"
#include "Monitor/Tracer.h"
#include "TempPath.h"

using namespace sim36;
using configuration::EmulatorConfig;
using configuration::StationAccess;
using configuration::StationConfig;
using configuration::StationRoute;
using host::LocalTerminalSession;
using host::WorkstationBackend;
using host::WorkstationOpcode;
using host::WorkstationRecord;
using host::WorkstationRecordFlags;
using monitor::SimulatorSession;

namespace {

// What the core prints while this lives.
class Capture : public host::OperatorIo {
public:
    Capture() { host::OperatorIo::use(this); }
    ~Capture() override { host::OperatorIo::use(nullptr); }
    void write(std::string_view s) override { text += s; }
    std::optional<std::string> ask(const std::string&) override { return std::nullopt; }
    bool confirm(const std::string&) override { return false; }
    int count(const std::string& what) const
    {
        int n = 0;
        for (std::size_t at = 0; (at = text.find(what, at)) != std::string::npos; at += what.size()) n++;
        return n;
    }
    std::string text;
};

std::string refusal(SimulatorSession& s, const std::string& line)
{
    try {
        s.execute(line);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

const std::vector<uint8_t> kPanel = {0x04, 0x40, 0x04, 0x11, 0x00, 0x08, 0x11, 0x02, 0x03, 0xC1, 0xC2};

WorkstationRecord enter() { return {WorkstationOpcode::PutGet, WorkstationRecordFlags::None, {0x01, 0x01, 0xF1}}; }

struct Folder {
    std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("sim36-station-access-" + sim36::test::processTag());
    Folder() { std::filesystem::create_directories(dir); }
    ~Folder()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

// Every built-in listener off the fixed ports, so a session binds only the
// multiplexer.
void quiet(SimulatorSession& s)
{
    s.execute("set station default");
    for (int n = 2; n <= 6; n++) s.execute("set station 0." + std::to_string(n) + " listen off");
}

}  // namespace

TEST_CASE("station access: the route of a station from the settings and the program")
{
    EmulatorConfig c;
    StationConfig s;
    s.address = 2;
    auto route = [&](bool gui) { return c.routeOf(s, gui); };
    // Nothing chosen: the program's own way.
    CHECK(route(false) == StationRoute::Multiplex);
    CHECK(route(true) == StationRoute::Gui);
    c.terminalGui = false;
    CHECK(route(true) == StationRoute::Multiplex);
    c.terminalGui.reset();
    c.stationMultiplex = false;
    CHECK(route(false) == StationRoute::Listener);
    CHECK(route(true) == StationRoute::Listener);
    CHECK_FALSE(c.multiplexerNeeded(false));
    // `gui` without GUI terminals is the multiplexer, even switched off.
    c.terminalGui = true;
    CHECK(route(false) == StationRoute::Multiplex);
    CHECK(route(true) == StationRoute::Gui);
    CHECK(c.multiplexerNeeded(false));
    CHECK_FALSE(c.multiplexerNeeded(true));
    // The station's own access comes first.
    s.access = StationAccess::Listener;
    CHECK(route(true) == StationRoute::Listener);
    s.access = StationAccess::Multiplex;
    CHECK(route(true) == StationRoute::Multiplex);
    c.stations = {s};
    CHECK(c.multiplexerNeeded(true));
    // A cable takes its whole bus, and a printer is no display.
    c.twx1[0].port = 5251;
    CHECK(route(true) == StationRoute::Cable);
    c.twx1[0].port = 0;
    // The microcode CSP's controller scans ports 0 to 3 only.
    s.port = 4;
    CHECK(route(true) == StationRoute::Multiplex);
    c.cspType = "microcode";
    CHECK(route(true) == StationRoute::NotPlugged);
    s.port = 3;
    CHECK(route(true) == StationRoute::Multiplex);
    s.port = 0;
    s.role = "printer";
    s.access = StationAccess::Default;
    CHECK(route(true) == StationRoute::Listener);
}

TEST_CASE("station access: what the commands refuse")
{
    SimulatorSession s;
    quiet(s);
    CHECK(refusal(s, "set station 0.1 access gui") == "station 0.1 is a printer; access is for displays");
    CHECK(refusal(s, "set station 0.2 access window") == "station access is gui, multiplex, listener, or default");
    CHECK(refusal(s, "set station 0.0 access listener").find("has no listener") != std::string::npos);
    CHECK(refusal(s, "disconnect station 0.2") == "disconnect station: station 0.2 has no client");
    CHECK(refusal(s, "disconnect station 1.2") == "no station 1.2");
    CHECK(refusal(s, "disconnect 0.2") == "disconnect station <port.address> | disconnect client <address:port>");
    CHECK(refusal(s, "disconnect client 127.0.0.1:1") == "disconnect client: no client 127.0.0.1:1 on the station menu");
    CHECK(refusal(s, "reset station 0.2").find("requires a constructed machine") != std::string::npos);
    CHECK(refusal(s, "reset station 0.1") == "reset station: station 0.1 is a printer");
    // A station made a printer has no access of its own.
    s.execute("set station 0.2 access gui");
    s.execute("set station 0.2 role printer");
    s.execute("set station 0.2 role display");
    CHECK(s.definition().findStation(0, 2)->access == StationAccess::Default);
    CHECK(monitor::CommandRegistry::isHostControl({"disconnect", "station", "0.2"}));
    CHECK_FALSE(monitor::CommandRegistry::isHostControl({"reset", "station", "0.2"}));
}

TEST_CASE("station access: without GUI terminals their stations are on the multiplexer, said once")
{
    const Folder folder;
    const std::string file = (folder.dir / "gui.sim").string();
    {
        std::ofstream out(file);
        out << "set terminal multiplex listen 127.0.0.1:2597\nset terminal gui on\nset terminal multiplex off\n"
               "set station default\nset station 0.2 access gui\nset station 0.3 access gui\n"
               "set station 0.4 access listener\nset station 0.4 listen off\n";
    }
    const std::string warning =
        "warning: terminal gui: not available in this build; using the multiplexer on 127.0.0.1:2597\n";
    SUBCASE("a startup file")
    {
        Capture io;
        SimulatorSession s;
        s.executeFile(file, false);
        CHECK(io.count("warning") == 0);
        s.activateConfiguredServices();
        CHECK(io.count(warning) == 1);
        CHECK(s.multiplexerEndpoint() == "127.0.0.1:2597");
        // The console, 0.2, 0.3, 0.5 and 0.6; 0.4 has its own listener.
        std::vector<std::string> offered;
        for (const auto& v : s.multiplexStations()) offered.push_back(v.id);
        CHECK(offered == std::vector<std::string>{"0.0", "0.2", "0.3", "0.5", "0.6"});
        CHECK(s.localTerminals().stations().empty());
        // The definition still says gui.
        CHECK(s.definition().terminalGui.value_or(false));
        CHECK(s.definition().findStation(0, 2)->access == StationAccess::Gui);
    }
    SUBCASE("a file run at the prompt")
    {
        Capture io;
        SimulatorSession s;
        s.execute("set terminal multiplex listen 127.0.0.1:2597");
        s.activateConfiguredServices();
        s.execute("do \"" + file + "\"");
        CHECK(io.count(warning) == 1);
        CHECK(s.multiplexerEndpoint() == "127.0.0.1:2597");
    }
    SUBCASE("a program with GUI terminals")
    {
        Capture io;
        SimulatorSession s;
        s.setGuiTerminals(true);
        s.executeFile(file, false);
        s.activateConfiguredServices();
        CHECK(io.count("warning") == 0);
        CHECK(s.multiplexerEndpoint().empty());
        CHECK(s.localTerminals().stations() == std::vector<std::string>{"0.0", "0.2", "0.3", "0.5", "0.6"});
        // One station back on the multiplexer starts it, for that one only.
        s.execute("set station 0.3 access multiplex");
        CHECK(s.multiplexerEndpoint() == "127.0.0.1:2597");
        REQUIRE(s.multiplexStations().size() == 1);
        CHECK(s.multiplexStations()[0].id == "0.3");
        CHECK(s.localTerminals().session("0.3") == nullptr);
        s.execute("set station 0.3 access gui");
        CHECK(s.multiplexerEndpoint().empty());
        CHECK(s.localTerminals().session("0.3") != nullptr);
    }
}

TEST_CASE("station access: hanging up on a client that has no station")
{
    Capture io;
    SimulatorSession s;
    quiet(s);
    s.execute("set terminal multiplex listen 127.0.0.1:2597");
    s.activateConfiguredServices();
    REQUIRE(s.multiplexerEndpoint() == "127.0.0.1:2597");
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(2597);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    using Socket = decltype(::socket(0, 0, 0));
    Socket clients[2];
    for (Socket& c : clients) {
        c = ::socket(AF_INET, SOCK_STREAM, 0);
        REQUIRE(::connect(c, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0);
    }
    for (int i = 0; i < 400 && s.terminalSessions().size() < 2; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto list = s.terminalSessions();
    REQUIRE(list.size() == 2);
    CHECK(list[0].station.empty());
    CHECK_FALSE(list[0].local);
    sockaddr_in mine{};
    socklen_t length = sizeof mine;
    REQUIRE(::getsockname(clients[0], reinterpret_cast<sockaddr*>(&mine), &length) == 0);
    const std::string peer = "127.0.0.1:" + std::to_string(ntohs(mine.sin_port));

    s.execute("disconnect client " + peer);
    CHECK(io.count("client " + peer + ": disconnected\n") == 1);
    list = s.terminalSessions();
    REQUIRE(list.size() == 1);
    CHECK(list[0].peer != peer);
    // Closed at the client's end too, after what was sent before.
    uint8_t b[64];
    int got = 1;
    while (got > 0 && host::Sockets::waitReadable(static_cast<host::SocketHandle>(clients[0]), 3000))
        got = host::Sockets::recv(static_cast<host::SocketHandle>(clients[0]), b, sizeof b);
    CHECK(got <= 0);
    CHECK(refusal(s, "disconnect client " + peer).find("no client") != std::string::npos);
    for (const Socket c : clients) host::Sockets::close(static_cast<host::SocketHandle>(c));
}

TEST_CASE("station access: a GUI terminal is switched off for a snapshot and on again")
{
    Capture io;
    const Folder folder;
    const std::string disk = (folder.dir / "disk.img").string();
    std::ofstream(disk, std::ios::binary) << std::string(9000 * 256, '\0');
    const std::string file = (folder.dir / "point.s36").string();
    SimulatorSession s;
    s.setGuiTerminals(true);
    s.execute("set terminal gui on");
    s.execute("set station 0.0 role console");
    s.execute("set station 0.2 role display");
    s.execute("attach disk0 '" + disk + "' overlay");
    s.activateConfiguredServices();
    CHECK(refusal(s, "disconnect station 0.2") == "disconnect station: station 0.2 is not switched on");
    s.execute("ipl pause");
    CHECK(refusal(s, "save snapshot '" + file + "'") ==
          "save snapshot cannot capture a connected display; use 'disconnect station 0.2' first");
    CHECK(refusal(s, "disconnect station 0.0") == "disconnect station: the console stays on in this program");

    int closed = 0;
    REQUIRE(s.localTerminals().attach("0.2", {nullptr, [&] { closed++; }}));
    s.execute("disconnect station 0.2");
    CHECK(closed == 1);
    CHECK(refusal(s, "disconnect station 0.2") == "disconnect station: station 0.2 is not switched on");
    // This machine has no guest that could see it.
    CHECK(refusal(s, "save snapshot '" + file + "'") ==
          "save snapshot must wait: station 0.2 was just switched off; run the machine until it is seen");
    // The tab stays, and finds a session once the display is on.
    CHECK(s.status().guiStations == std::vector<std::string>{"0.0", "0.2"});
    CHECK_FALSE(s.localTerminals().attach("0.2", {}));
    s.execute("reset station 0.2");
    CHECK(io.count("station 0.2: display switched on\n") == 1);
    CHECK(s.localTerminals().attach("0.2", {}));
    s.localTerminals().detach("0.2");

    // A new machine starts with every display on.
    {
        SimulatorSession other;
        quiet(other);
        other.execute("set terminal multiplex off");
        other.execute("attach disk0 '" + disk + "' overlay");
        other.execute("ipl pause");
        other.execute("save snapshot '" + file + "'");
    }
    s.execute("disconnect station 0.2");
    s.execute("load snapshot '" + file + "'");
    CHECK(s.localTerminals().attach("0.2", {}));
    s.localTerminals().detach("0.2");
}

TEST_CASE("station access: on the microcode CSP a display stays on without its GUI terminal")
{
    Capture io;
    const Folder folder;
    const std::string disk = (folder.dir / "disk.img").string();
    std::ofstream(disk, std::ios::binary) << std::string(9000 * 256, '\0');
    const std::string ros = (folder.dir / "ros.bin").string();
    std::ofstream(ros, std::ios::binary) << std::string(8192, '\0');
    SimulatorSession s;
    s.setGuiTerminals(true);
    s.execute("set terminal gui on");
    s.execute("set machine model 5362");
    s.execute("set machine csp-type microcode");
    s.execute("set firmware 5362 '" + ros + "'");
    s.execute("set station 0.0 role console");
    s.execute("set station 0.2 role display");
    s.execute("attach disk0 '" + disk + "' overlay");
    s.activateConfiguredServices();
    s.execute("ipl pause");
    s.execute("disconnect station 0.2");
    CHECK(io.count("station 0.2: terminal disconnected, the display stays on; 'reset station 0.2' connects it\n") == 1);
    CHECK_FALSE(s.localTerminals().attach("0.2", {}));
    s.execute("reset station 0.2");
    CHECK(io.count("station 0.2: terminal connected\n") == 1);
    CHECK(io.count("switched") == 0);
    CHECK(s.localTerminals().attach("0.2", {}));
    s.localTerminals().detach("0.2");
}

TEST_CASE("terminal listeners: the stations with a port of their own, then the TWX1 buses")
{
    Capture io;
    SimulatorSession s;
    quiet(s);
    CHECK(s.terminalListeners().empty());
    s.execute("set terminal multiplex listen 127.0.0.1:2597");
    s.execute("set station 0.4 access listener");
    s.execute("set station 0.4 listen 127.0.0.1:2598");
    s.execute("set station 0.2 access listener");
    s.execute("set station 0.2 listen 127.0.0.1:2599");
    s.execute("set terminal twx1 1 listen 127.0.0.1:2596");
    s.activateConfiguredServices();
    const auto list = s.terminalListeners();
    REQUIRE(list.size() == 3);
    CHECK(list[0].station == "0.2");
    CHECK(list[0].endpoint == "127.0.0.1:2599");
    CHECK(list[0].listening);
    CHECK(list[0].client.empty());
    CHECK(list[0].twx1Bus == -1);
    CHECK(list[1].station == "0.4");
    CHECK(list[2].twx1Bus == 1);
    CHECK(list[2].endpoint == "127.0.0.1:2596");
    CHECK(list[2].listening);
}

TEST_CASE("local terminal: a client in 5250 mode, with what it missed while no terminal was attached")
{
    monitor::Tracer trace;
    WorkstationBackend station("127.0.0.1", 0, "station 0.2", &trace, [] {});
    auto session = std::make_shared<LocalTerminalSession>("station 0.2", &trace);
    REQUIRE(station.adoptSession(session));
    CHECK(station.attached());
    CHECK(station.ready());
    CHECK(station.takeAttentionPending());
    CHECK(station.terminalDescription() == "IBM-3477-FC (27x132)");

    // The panel clears what was held before it.
    const std::vector<uint8_t> old = {0x04, 0x11, 0x00, 0x00, 0xC9};
    REQUIRE(station.sendDataStream(old.data(), 0, static_cast<int>(old.size())));
    REQUIRE(station.sendPut(kPanel.data(), 0, static_cast<int>(kPanel.size()), true));
    std::vector<WorkstationRecord> seen;
    int closed = 0;
    session->attachTerminal({[&](const WorkstationRecord& r) { seen.push_back(r); }, [&] { closed++; }});
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].opcode == WorkstationOpcode::PutGet);
    CHECK(seen[0].data == kPanel);

    REQUIRE(session->submit(enter()));
    CHECK(station.pendingInput() == 1);
    CHECK(station.takeAttentionPending());
    const auto traffic = session->traffic();
    CHECK(traffic.recordsIn == 1);
    CHECK(traffic.bytesIn == 3);
    CHECK(traffic.recordsOut == 2);

    // Closed, the station is powered off.
    session->dispose();
    CHECK(closed == 1);
    CHECK(station.takePowerOffPending());
    CHECK_FALSE(session->submit(enter()));
    CHECK_FALSE(station.sendDataStream(old.data(), 0, 1));
}

TEST_CASE("local terminal: the terminal answers from inside the callback")
{
    monitor::Tracer trace;
    WorkstationBackend station("127.0.0.1", 0, "station 0.2", &trace, [] {});
    auto session = std::make_shared<LocalTerminalSession>("station 0.2", &trace);
    REQUIRE(station.adoptSession(session));
    session->attachTerminal({[&](const WorkstationRecord& r) {
                                 if (r.opcode == WorkstationOpcode::SaveScreen)
                                     session->submit({WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None, {0x04, 0x12}});
                             },
                             nullptr});
    REQUIRE(station.sendSaveScreen());
    CHECK(station.pendingSaveScreens() == 1);
    session->detachTerminal();
}

TEST_CASE("local terminal: a Read Immediate is not kept for the next terminal")
{
    monitor::Tracer trace;
    auto session = std::make_shared<LocalTerminalSession>("station 0.2", &trace);
    const uint8_t immediate[] = {0x04, 0x72}, screen[] = {0x04, 0x62};
    REQUIRE(session->send(WorkstationOpcode::ReadImmediate, WorkstationRecordFlags::None, immediate, 0, 2));
    REQUIRE(session->send(WorkstationOpcode::ReadScreen, WorkstationRecordFlags::None, screen, 0, 2));
    std::vector<WorkstationRecord> seen;
    session->attachTerminal({[&](const WorkstationRecord& r) { seen.push_back(r); }, nullptr});
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].opcode == WorkstationOpcode::ReadScreen);
    session->detachTerminal();
}

TEST_CASE("local terminal: no callback runs after a terminal or a station has gone")
{
    monitor::Tracer trace;
    auto session = std::make_shared<LocalTerminalSession>("station 0.2", &trace);
    std::atomic<bool> stop{false};
    std::thread typing([&] {
        while (!stop) session->submit(enter());
    });
    for (int n = 0; n < 200; n++) {
        auto station = std::make_unique<WorkstationBackend>("127.0.0.1", 0, "station 0.2", &trace, [] {});
        CHECK(station->adoptSession(session));
        auto alive = std::make_shared<std::atomic<bool>>(true);
        std::atomic<bool> late{false};
        session->attachTerminal({[&late, alive](const WorkstationRecord&) {
                                     if (!*alive) late = true;
                                 },
                                 nullptr});
        std::thread writing([&] { station->sendDataStream(kPanel.data(), 0, static_cast<int>(kPanel.size())); });
        session->detachTerminal();
        *alive = false;
        writing.join();
        CHECK_FALSE(late);
        // The machine lets go of its client, then the station goes.
        station->releaseSession();
        station.reset();
    }
    stop = true;
    typing.join();
    CHECK(session->connected());
}

TEST_CASE("local terminals: kept across machines, and the console shows its screen to a new terminal")
{
    monitor::Tracer trace;
    host::LocalTerminals terminals(&trace);
    terminals.sync({"0.0", "0.2"});
    const auto kept = terminals.session("0.2");
    REQUIRE(kept != nullptr);
    for (int machine = 0; machine < 2; machine++) {
        CAPTURE(machine);
        WorkstationBackend console("127.0.0.1", 0, "station 0.0", &trace, [] {});
        console.attachConsole();
        WorkstationBackend display("127.0.0.1", 0, "station 0.2", &trace, [] {});
        std::vector<host::MultiplexStationView> views(2);
        views[0].id = "0.0";
        views[0].backend = &console;
        views[1].id = "0.2";
        views[1].backend = &display;
        terminals.rebind(views);
        CHECK(display.attached());
        CHECK(display.attentionPending());
        // The console was present already.
        CHECK_FALSE(console.attentionPending());
        REQUIRE(console.sendPut(kPanel.data(), 0, static_cast<int>(kPanel.size()), true));

        std::vector<WorkstationRecord> seen;
        REQUIRE(terminals.attach("0.0", {[&](const WorkstationRecord& r) { seen.push_back(r); }, nullptr}));
        REQUIRE(seen.size() == 1);
        CHECK(seen[0].opcode == WorkstationOpcode::PutGet);
        CHECK(seen[0].data.at(1) == 0x40);
        const auto list = terminals.sessions(true);
        REQUIRE(list.size() == 2);
        CHECK(list[0].station == "0.0");
        CHECK(list[0].peer == "GUI");
        CHECK(list[0].state == host::TerminalSessionInfo::State::Attached);
        terminals.detach("0.0");
        terminals.reclaim();
        CHECK_FALSE(display.attached());
        CHECK_FALSE(display.powerOffPending());
        CHECK(terminals.session("0.2") == kept);
        CHECK(kept->connected());
    }
    CHECK_FALSE(terminals.attach("0.3", {}));
    terminals.sync({"0.0"});
    CHECK_FALSE(kept->connected());
}

TEST_CASE("power cycle: the display is present again only after the guest took the power-off")
{
    monitor::Tracer trace;
    WorkstationBackend station("127.0.0.1", 0, "station 0.2", &trace, [] {});
    CHECK_FALSE(station.powerCycle());
    auto session = std::make_shared<LocalTerminalSession>("station 0.2", &trace);
    REQUIRE(station.adoptSession(session));
    REQUIRE(station.takeAttentionPending());
    REQUIRE(station.sendPut(kPanel.data(), 0, static_cast<int>(kPanel.size()), true));
    std::vector<WorkstationRecord> seen;
    session->attachTerminal({[&](const WorkstationRecord& r) { seen.push_back(r); }, nullptr});
    seen.clear();

    REQUIRE(station.powerCycle());
    CHECK(station.powerOffPending());
    CHECK(station.powerCyclePending());
    CHECK_FALSE(station.attentionPending());
    CHECK(session->connected());
    // Typed before the guest noticed: gone with the power.
    session->submit(enter());
    station.takeAttentionPending();

    REQUIRE(station.takePowerOffPending());
    station.clearForPowerOff();
    CHECK_FALSE(station.powerCyclePending());
    CHECK(station.takeAttentionPending());
    CHECK(station.pendingInput() == 0);
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].data == std::vector<uint8_t>{0x04, 0x40});
    // Until the guest writes, what the client sends answers nothing.
    session->submit(enter());
    session->submit({WorkstationOpcode::SaveScreen, WorkstationRecordFlags::None, {0x04, 0x12}});
    CHECK(station.pendingInput() == 0);
    CHECK(station.pendingSaveScreens() == 0);
    CHECK_FALSE(station.attentionPending());
    REQUIRE(station.sendPut(kPanel.data(), 0, static_cast<int>(kPanel.size()), true));
    session->submit(enter());
    CHECK(station.pendingInput() == 1);

    // Hanging up in between leaves it off.
    station.takeAttentionPending();
    REQUIRE(station.powerCycle());
    session->dispose();
    REQUIRE(station.takePowerOffPending());
    station.clearForPowerOff();
    CHECK_FALSE(station.attentionPending());

    // A new machine never saw a display that went off before.
    session = std::make_shared<LocalTerminalSession>("station 0.2", &trace);
    REQUIRE(station.adoptSession(session));
    session->dispose();
    REQUIRE(station.powerOffPending());
    station.resetForMachine();
    CHECK_FALSE(station.powerOffPending());
    CHECK_FALSE(station.attentionPending());
}

TEST_CASE("power cycle: the console is repainted, never switched off")
{
    monitor::Tracer trace;
    WorkstationBackend console("127.0.0.1", 0, "station 0.0", &trace, [] {});
    console.attachConsole();
    CHECK_FALSE(console.repaintConsole());
    auto session = std::make_shared<LocalTerminalSession>("station 0.0", &trace);
    REQUIRE(console.adoptSession(session));
    const long long images = console.consoleImagesPresented();
    CHECK_FALSE(console.powerCycle());
    CHECK(console.repaintConsole());
    CHECK(console.consoleImagesPresented() == images + 1);
    CHECK(console.disconnectClient());
    CHECK_FALSE(console.powerOffPending());
    CHECK_FALSE(console.disconnectClient());
    CHECK(console.attached());
}
