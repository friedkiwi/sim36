// The Operator Panel tab's panel: the 5362's power-on and IPL sequence.
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include "Gui/Model/FrontPanel.h"
#include "Host/HostFile.h"
#include "Machine/IplCompletion.h"

using namespace sim36;
using gui::FrontPanel;
using Action = gui::FrontPanel::Action;

namespace {

monitor::SessionStatus session(bool constructed = false, bool running = false, int src = -1)
{
    monitor::SessionStatus s;
    s.open = true;
    s.constructed = constructed;
    s.running = running;
    s.src = src;
    return s;
}

}  // namespace

TEST_CASE("front panel: Power at Service waits for Select Function and Start Function")
{
    FrontPanel p;
    CHECK(p.power() == Action::None);   // no session
    p.follow(session(), {});
    CHECK_FALSE(p.powered());
    CHECK(p.service());
    CHECK(p.display().empty());
    CHECK(p.start() == Action::None);

    CHECK(p.power() == Action::None);
    CHECK(p.powered());
    CHECK(p.function() == 1);
    CHECK(p.display() == "0000");
    p.follow(session(), {});
    CHECK(p.powered());

    for (const int f : {2, 5, 6, 8, 9}) {   // those that work without the microcode CSP
        CHECK(p.select() == Action::None);
        CHECK(p.function() == f);
        CHECK(p.display() == (f == 2 ? "0000" : ""));
    }
    p.select();
    CHECK(p.function() == 1);
    p.input(1);
    p.input(4);
    CHECK(p.display() == "1001");
    for (int i = 0; i < 15; ++i) p.input(4);
    CHECK(p.display() == "1000");

    CHECK(p.start() == Action::Load);
    p.follow(session(true, true, 0xE090), {});
    CHECK(p.powered());
    CHECK(p.display() == "E090");
    // Again, on the running machine.
    CHECK(p.start() == Action::Load);
    CHECK(p.power() == Action::PowerOff);
    p.follow(session(), {});
    CHECK_FALSE(p.powered());
    CHECK(p.function() == 0);
}

TEST_CASE("front panel: at Normal Power IPLs, and only function 1 can be selected")
{
    FrontPanel p;
    p.follow(session(), {});
    CHECK(p.turnKey() == Action::None);
    CHECK_FALSE(p.service());
    CHECK(p.power() == Action::Ipl);
    p.follow(session(true, true, 0), {});
    CHECK(p.function() == 0);
    CHECK(p.display() == "0000");
    p.select();
    p.select();
    CHECK(p.function() == 1);
    p.input(1);
    CHECK(p.display() == "0000");
    CHECK(p.start() == Action::Load);
    // Turned to Service on a running machine, its reference code stays.
    p.follow(session(true, true, 0x1234), {});
    p.turnKey();
    CHECK(p.display() == "1234");
    CHECK(p.function() == 1);
}

TEST_CASE("front panel: the other functions without a panel in the core")
{
    FrontPanel p;
    p.follow(session(), {});
    p.power();
    const auto to = [&](int f) { while (p.function() != f) p.select(); };
    to(8);
    CHECK(p.start() == Action::None);
    CHECK(p.lampTest());
    CHECK(p.display() == "8888");
    p.select();
    CHECK_FALSE(p.lampTest());
    CHECK(p.start() == Action::None);   // 9, and no CSP to start

    // System Reset keeps the power on; the monitor's reset does not.
    p.follow(session(true, false, 0), {});
    to(5);
    CHECK(p.start() == Action::Reset);
    p.resetting();
    p.follow(session(), {});
    p.resetEnded();
    CHECK(p.powered());
    p.follow(session(true, false, 0), {});
    p.follow(session(), {});
    CHECK_FALSE(p.powered());

    // Power Off, before and after an IPL.
    p.power();
    to(6);
    CHECK(p.start() == Action::None);
    CHECK_FALSE(p.powered());
    p.power();
    p.follow(session(true, true, 0), {});
    to(6);
    CHECK(p.start() == Action::PowerOff);
    // POWER OFF at the console.
    monitor::SessionStatus off = session(true, false, 0);
    off.poweredOff = true;
    p.follow(off, {});
    CHECK_FALSE(p.powered());
    CHECK(p.display().empty());
    CHECK(p.power() == Action::None);
    CHECK(p.powered());
    CHECK(p.display() == "0000");
    // Nothing to go on with: it needs an IPL.
    to(9);
    CHECK(p.start() == Action::None);
    to(1);
    CHECK(p.start() == Action::Load);
}

TEST_CASE("front panel: the microcode CSP's own panel takes the keys")
{
    monitor::SessionStatus s = session();
    s.microcodeCsp = true;
    FrontPanel p;
    p.follow(s, {});
    CHECK(p.power() == Action::PowerOn);
    CHECK_FALSE(p.powered());   // until the machine is there
    s.constructed = true;
    monitor::PanelState core;
    core.card = true;
    core.function = 1;
    core.key = "service";
    core.display = "0000";
    p.follow(s, core);
    CHECK(p.powered());
    CHECK(p.display() == "0000");
    CHECK(p.select() == Action::Core);
    CHECK(p.input(1) == Action::Core);
    CHECK(p.start() == Action::Load);
    CHECK(p.option() == "0000");
    core.lights[3] = true;   // the display shows output
    p.follow(s, core);
    CHECK(p.option().empty());
    core.lights[3] = false;
    core.function = 8;
    p.follow(s, core);
    CHECK(p.option().empty());
    CHECK(p.start() == Action::Core);
    CHECK(p.turnKey() == Action::Core);
    // The model of the panel leaves the lamp test and the power to the page.
    core.card = false;
    p.follow(s, core);
    CHECK(p.start() == Action::None);
    CHECK(p.lampTest());
    core.function = 6;
    p.follow(s, core);
    CHECK(p.start() == Action::PowerOff);
}

TEST_CASE("front panel: the switch stays where it is, and the power does not outlive its session")
{
    monitor::SessionStatus s = session(true, true, 0);
    s.microcodeCsp = true;
    monitor::PanelState core;
    core.key = "service";
    FrontPanel p;
    p.follow(s, core);
    p.turnKey();
    CHECK_FALSE(p.turnedToService());
    // Turned before the first poll as well.
    FrontPanel early;
    early.follow(s, {});
    CHECK(early.turnKey() == Action::Core);
    CHECK_FALSE(early.turnedToService());

    core.key = "normal";
    p.follow(s, core);
    s.running = false;
    s.poweredOff = true;
    p.follow(s, core);
    CHECK_FALSE(p.powered());
    CHECK_FALSE(p.service());
    CHECK(p.power() == Action::Ipl);

    // Turned with SSP's power off: the core's switch turns as well, and an
    // older state does not turn it back.
    CHECK(p.turnKey() == Action::Core);
    CHECK(p.turnedToService());
    p.follow(s, core);
    CHECK(p.turnedToService());
    CHECK(p.turnKey() == Action::Core);   // twice before the next state
    CHECK_FALSE(p.turnedToService());
    p.turnKey();
    core.key = "service";
    p.follow(s, core);
    CHECK(p.service());
    CHECK(p.power() == Action::PowerOn);

    FrontPanel q;
    q.follow(session(), {});
    q.power();
    s = session();
    s.microcodeCsp = true;
    q.follow(s, {});
    CHECK_FALSE(q.powered());
    q.follow(session(), {});
    q.turnKey();
    q.turnKey();
    q.power();
    q.turnKey();
    q.sessionStarted();
    q.follow(session(), {});
    CHECK_FALSE(q.powered());
    CHECK(q.service());
}

TEST_CASE("front panel: the digits follow the codes of an IPL and show ---- once it is complete")
{
    FrontPanel p;
    p.follow(session(), {});
    p.power();
    CHECK(p.display() == "0000");
    monitor::SessionStatus s = session(true, true, 0xE090);
    p.follow(s, {});
    CHECK(p.display() == "E090");
    s.src = 0;
    p.follow(s, {});
    CHECK(p.display() == "0000");
    s.iplComplete = true;
    p.follow(s, {});
    CHECK(p.display() == "----");
    // Later codes do not show, until the machine stops.
    s.src = 0x1234;
    p.follow(s, {});
    CHECK(p.display() == "----");
    s.running = false;
    p.follow(s, {});
    CHECK(p.display() == "1234");
    s.running = true;
    p.follow(s, {});
    CHECK(p.display() == "----");
    // Keyed digits show, and the next start ends that.
    p.input(1);
    CHECK(p.display() == "1000");
    s.running = false;
    p.follow(s, {});
    CHECK(p.display() == "1000");
    s.running = true;
    s.iplComplete = false;
    p.follow(s, {});
    CHECK(p.display() == "1234");
    // The power goes, with SSP's IPL ended before.
    s.iplComplete = true;
    s.running = false;
    s.poweredOff = true;
    p.follow(s, {});
    CHECK(p.display().empty());

    // A window that opens on a running machine.
    FrontPanel later;
    s.poweredOff = false;
    s.running = true;
    later.follow(s, {});
    CHECK(later.display() == "----");
}

TEST_CASE("front panel: a running microcode CSP's codes show, but for what the operator asked and a stop's code")
{
    monitor::SessionStatus s = session(true, false, -1);
    s.microcodeCsp = true;
    monitor::PanelState core;
    core.card = true;
    core.function = 1;
    core.key = "service";
    core.display = "0200";
    FrontPanel p;
    p.follow(s, core);
    CHECK(p.display() == "0200");   // no IPL yet
    s.running = true;
    s.src = 0x2110;
    p.follow(s, core);
    CHECK(p.display() == "2110");
    CHECK(p.option() == "0200");
    core.key = "normal";
    core.function = 0;
    core.display = "    ";
    s.src = 0x201C;
    p.follow(s, core);
    CHECK(p.display() == "201C");
    s.iplComplete = true;
    p.follow(s, core);
    CHECK(p.display() == "----");
    s.src = 0xE0F0;
    p.follow(s, core);
    CHECK(p.display() == "----");
    core.asked = true;
    p.follow(s, core);
    CHECK(p.display() == "----");   // nothing shows there
    core.function = 7;
    core.display = "0010";
    p.follow(s, core);
    CHECK(p.display() == "0010");
    core.asked = false;
    s.running = false;
    p.follow(s, core);
    CHECK(p.display() == "E0F0");   // Stop
    core.lights[3] = true;
    core.display = "DC36";
    p.follow(s, core);
    CHECK(p.display() == "DC36");   // the panel's program shows a stop's code
}

TEST_CASE("front panel: Diskette In Use from the first request until shortly after the last")
{
    constexpr uint64_t kHold = FrontPanel::kDisketteHold;
    FrontPanel p;
    monitor::SessionStatus s = session(true, true);
    p.follow(s, {});
    p.noteDiskette(0, 1000);
    CHECK_FALSE(p.disketteInUse());
    p.noteDiskette(1, 1250);   // a single request, over long before the next look
    CHECK(p.disketteInUse());
    p.noteDiskette(1, 1250 + kHold - 1);
    CHECK(p.disketteInUse());
    p.noteDiskette(1, 1250 + kHold);
    CHECK_FALSE(p.disketteInUse());
    // Steady through a series, with pauses shorter than the hold.
    uint64_t now = 10000;
    for (uint32_t n = 2; n < 12; ++n, now += kHold - 500) {
        p.noteDiskette(n, now);
        CHECK(p.disketteInUse());
        p.noteDiskette(n, now + kHold - 501);
        CHECK(p.disketteInUse());
    }
    // A new machine counts from 0; that is no request, its first one is.
    p.noteDiskette(0, now);
    CHECK_FALSE(p.disketteInUse());
    p.noteDiskette(1, now);
    CHECK(p.disketteInUse());
    // The power off darkens the panel.
    s.running = false;
    s.poweredOff = true;
    p.follow(s, {});
    CHECK_FALSE(p.disketteInUse());
}

TEST_CASE("front panel: the lamp test lights Diskette In Use")
{
    FrontPanel p;
    p.follow(session(), {});
    p.power();
    while (p.function() != 8) p.select();
    CHECK_FALSE(p.disketteInUse());
    p.start();
    CHECK(p.disketteInUse());
    p.select();
    CHECK_FALSE(p.disketteInUse());
}

TEST_CASE("front panel: Program and Processor of a machine without a panel in the core")
{
    FrontPanel p;
    monitor::SessionStatus s = session(true, true);
    using Lights = std::array<bool, 4>;   // Console, Program, Processor, Output Display
    p.follow(s, {});
    CHECK(p.lights() == Lights{});
    s.running = false;
    s.programCheck = true;
    p.follow(s, {});
    CHECK(p.lights() == Lights{false, true, false, false});
    s.programCheck = false;
    s.processorCheck = true;
    p.follow(s, {});
    CHECK(p.lights() == Lights{false, false, true, false});
    s.poweredOff = true;
    p.follow(s, {});
    CHECK(p.lights() == Lights{});

    // A panel in the core has its own.
    s.poweredOff = false;
    s.microcodeCsp = true;
    monitor::PanelState core;
    core.key = "service";
    core.lights = {true, false, false, true};
    p.follow(s, core);
    CHECK(p.lights() == core.lights);
}

TEST_CASE("IPL completion: SSP's own record of it, and not the previous IPL's")
{
    using machine::IplCompletion;
    machine::MachineState m(64 * 1024);
    IplCompletion ipl;
    const auto sampled = [&] { ipl.sample(m); return ipl.complete(); };
    CHECK_FALSE(sampled());
    // A storage test's pattern.
    for (int at = 0; at < 0x1000; ++at) m.writeByte(at, 0xFF);
    CHECK_FALSE(sampled());
    m.writeByte(IplCompletion::kStatus, 0x05);
    for (std::size_t i = 0; i < IplCompletion::kIplMark.size(); ++i)
        m.writeByte(IplCompletion::kMark + static_cast<int>(i), IplCompletion::kIplMark[i]);
    CHECK_FALSE(sampled());
    m.writeByte(IplCompletion::kStatus, 0x55);
    CHECK(sampled());
    m.writeByte(IplCompletion::kMark, 0x40);
    CHECK(sampled());
    m.writeByte(IplCompletion::kMark, IplCompletion::kIplMark[0]);
    // As after a restore: another observer, the same storage.
    IplCompletion restored;
    restored.sample(m);
    CHECK(restored.complete());
    // A reset that leaves main storage alone, then the next IPL.
    ipl.reset(m);
    CHECK_FALSE(ipl.complete());
    CHECK_FALSE(sampled());
    m.writeByte(IplCompletion::kStatus, 0x05);
    CHECK_FALSE(sampled());
    m.writeByte(IplCompletion::kStatus, 0x55);
    CHECK(sampled());
}

// SimulatorSession::panelPowerOn and panelLoad on a ROS of our own.
TEST_CASE("front panel: Power and Start Function on a machine without the panel's program")
{
    namespace fs = std::filesystem;
    const fs::path folder = host::HostFile::temporaryDirectory() / ("sim36-panel-" + host::HostFile::randomHex(12));
    fs::create_directory(folder);
    const std::string ros = (folder / "ros.bin").string(), disk = (folder / "disk.img").string();
    std::ofstream(ros, std::ios::binary) << std::string(8192, '\0');
    std::ofstream(disk, std::ios::binary) << std::string(9000 * 256, '\0');
    {
        monitor::SimulatorSession s;
        s.setGuiTerminals(true);
        for (const std::string& line :
             {std::string("set terminal multiplex off"), std::string("set machine model 5362"),
              std::string("set machine csp-type microcode"), std::string("set machine ipl-source diskette"),
              std::string("set machine ipl-option 1000"), "set firmware 5362 '" + ros + "'",
              std::string("set firmware 5362-panel none"), "attach disk0 '" + disk + "' overlay"})
            s.execute(line);
        const std::string before = s.status().settings;
        s.panelPowerOn(true);
        std::optional<monitor::PanelState> state = s.panelState();
        REQUIRE(state);
        CHECK(state->key == "service");
        CHECK(state->function == 1);
        CHECK(state->display == "1000");
        CHECK_FALSE(s.status().running);
        CHECK_FALSE(state->asked);
        s.execute("press panel input 1");
        CHECK(s.panelState()->display == "2000");
        CHECK(s.panelState()->asked);
        // Not from a function's answer.
        s.execute("set panel function d");
        s.execute("press panel enter");
        s.execute("press panel input 1");
        CHECK(s.panelState()->display == "1000");
        s.execute("set panel key normal");
        CHECK(s.panelState()->display.empty());
        CHECK(s.panelState()->function == 1);
        CHECK_FALSE(s.panelState()->asked);
        s.execute("set panel key service");
        CHECK(s.panelState()->display == "1000");

        // At Normal: function 1 from the disk, whatever the definition says.
        s.execute("reset --yes");
        s.setPanelSwitch(false);
        s.panelPowerOn(false);
        s.execute("stop");
        state = s.panelState();
        REQUIRE(state);
        CHECK(state->key == "normal");
        CHECK(state->function == 1);
        CHECK(s.status().settings == before);
        // The next machine finds the switch where it was; `ipl` is as before.
        s.execute("reset --yes");
        s.execute("ipl pause");
        CHECK(s.panelState()->key == "normal");
        CHECK(s.panelState()->function == 3);
    }
    std::error_code ec;
    fs::remove_all(folder, ec);
}
