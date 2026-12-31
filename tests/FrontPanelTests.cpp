// The Operator Panel tab's panel: the 5362's power-on and IPL sequence.
#include <doctest/doctest.h>

#include <string>

#include "Gui/Model/FrontPanel.h"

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

    for (int f = 2; f <= 0xE; ++f) {
        CHECK(p.select() == Action::None);
        CHECK(p.function() == f);
        CHECK(p.display() == (f <= 3 || f == 7 || f >= 0xD ? "0000" : ""));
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
    to(4);
    CHECK(p.start() == Action::Unavailable);
    to(3);
    CHECK(p.start() == Action::Unavailable);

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
    core.function = 8;
    p.follow(s, core);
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
