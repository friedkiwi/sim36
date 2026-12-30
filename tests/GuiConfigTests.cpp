// What the GUI's Configuration tab, task dialog and wizard decide without
// Windows (src/Gui/Model).
#include <doctest/doctest.h>

#include <algorithm>

#include "Gui/Model/ConfigDraft.h"
#include "Gui/Model/MachineFile.h"
#include "Gui/Model/TaskFeed.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"

using namespace sim36;
using configuration::EmulatorConfig;
using gui::ConfigDraft;
using Field = configuration::ConfigField;

namespace {

EmulatorConfig builtIn()
{
    EmulatorConfig c;
    c.applyDefaultStationsIfNoneDeclared();
    return c;
}

ConfigDraft draftOf(const EmulatorConfig& c)
{
    ConfigDraft d;
    d.reset(c);
    return d;
}

std::string problemAt(const ConfigDraft& d, const Field& f)
{
    for (const auto& p : d.problems())
        if (p.field == f) return ConfigDraft::shortMessage(p);
    return {};
}

bool offers(const ConfigDraft& d, const Field& f, const std::string& value)
{
    const auto all = d.choices(f);
    return std::any_of(all.begin(), all.end(), [&](const auto& c) { return c.value == value; });
}

Field stationField(const std::string& id, const std::string& field) { return {"stations", id, field}; }
Field lineField(const std::string& field) { return {"communications", "line1", field}; }

bool contains(const std::vector<std::string>& lines, const std::string& line)
{
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

}  // namespace

TEST_CASE("the draft follows the session until it has edits")
{
    ConfigDraft d = draftOf(builtIn());
    CHECK_FALSE(d.edited());
    CHECK_FALSE(d.follow(builtIn()));

    EmulatorConfig session = builtIn();
    session.taskWorkAreaSectors = 80;
    CHECK(d.follow(session));
    CHECK(d.value(Field::advanced("task-work-area-sectors")) == "80");
    CHECK_FALSE(d.edited());

    d.set(Field::advanced("task-work-area-sectors"), "90");
    CHECK(d.edited());
    session.taskWorkAreaSectors = 100;
    session.diskettePath = "a.img";
    d.follow(session);
    CHECK(d.value(Field::advanced("task-work-area-sectors")) == "90");
    // The drives are not part of the draft.
    CHECK(d.config().diskettePath == "a.img");

    d.revert();
    CHECK(d.value(Field::advanced("task-work-area-sectors")) == "100");
    CHECK_FALSE(d.edited());
}

TEST_CASE("a model the IPL detects reaches a draft with edits")
{
    ConfigDraft d = draftOf(builtIn());
    d.set(Field::advanced("task-work-area-sectors"), "90");
    EmulatorConfig session = builtIn();
    session.model = "5362";
    session.modelOrigin = configuration::ModelOrigin::IplDiskette;
    d.follow(session);
    CHECK(d.value(Field::machine("model")) == "auto");
    CHECK(d.choices(Field::machine("model")).front().description == "5362");
    CHECK(d.value(Field::advanced("task-work-area-sectors")) == "90");
}

TEST_CASE("text that is no value stays as typed and is a problem at its field")
{
    ConfigDraft d = draftOf(builtIn());
    for (const Field& f : {Field::machine("storage"), Field::machine("ipl-option"), Field::advanced("task-work-area-sectors"),
                           Field::advanced("host-processor-feature"), Field::advanced("signon-router-key"),
                           Field::multiplex(), Field::twx1(3), stationField("0.2", "listen")}) {
        CAPTURE(f.id());
        CHECK(problemAt(d, f).empty());
        const std::string before = d.value(f);
        d.set(f, "xyz");
        CHECK(d.value(f) == "xyz");
        CHECK(d.hasUnreadableText());
        CHECK(d.edited());
        CHECK_FALSE(problemAt(d, f).empty());
        d.set(f, before);
        CHECK(problemAt(d, f).empty());
        CHECK_FALSE(d.hasUnreadableText());
        CHECK_FALSE(d.edited());
    }
    d.set(Field::multiplex(), "");
    CHECK(problemAt(d, Field::multiplex()) == "listen needs host:port");
}

TEST_CASE("the model decides the storage sizes, the CSP types and the firmware")
{
    ConfigDraft d = draftOf(builtIn());
    CHECK(d.firmwareItems().empty());
    d.set(Field::machine("model"), "5362");
    CHECK(offers(d, Field::machine("storage"), "512K"));
    d.set(Field::machine("storage"), "300K");
    CHECK(problemAt(d, Field::machine("storage")).rfind("it takes 128K", 0) == 0);
    d.set(Field::machine("storage"), "512K");
    CHECK(d.config().mainStorageKb == 512);
    REQUIRE(offers(d, Field::machine("csp-type"), "microcode"));
    CHECK_FALSE(d.applies(Field::machine("csp-attachments")));
    d.set(Field::machine("csp-type"), "microcode");
    CHECK(d.applies(Field::machine("csp-attachments")));
    CHECK(d.firmwareItems() == std::vector<std::string>{"5362", "5362-panel"});
    d.set(Field::firmware("5362-panel"), "none");
    CHECK(problemAt(d, Field::firmware("5362-panel")).empty());
    d.set(Field::firmware("5362"), "none");
    CHECK_FALSE(problemAt(d, Field::firmware("5362")).empty());
    d.set(Field::firmware("5362"), "");
    CHECK(d.config().firmwarePaths.count("5362") == 0);

    d.set(Field::machine("model"), "advanced36");
    CHECK(d.value(Field::machine("csp-type")) == "advanced36");
    CHECK(d.value(Field::machine("storage")) == "default");
    CHECK(problemAt(d, Field::machine("csp-type")).empty());
}

TEST_CASE("the CSP type brings its model while none is chosen")
{
    ConfigDraft d = draftOf(builtIn());
    REQUIRE(offers(d, Field::machine("csp-type"), "microcode"));
    d.set(Field::machine("csp-type"), "microcode");
    CHECK(d.value(Field::machine("model")) == "auto");
    CHECK(d.config().model != "advanced36");
    CHECK_FALSE(d.firmwareItems().empty());
    CHECK(problemAt(d, Field::machine("csp-type")).empty());
}

TEST_CASE("stations are added, moved, changed and removed")
{
    ConfigDraft d = draftOf(builtIn());
    const std::string added = d.addStation();
    CHECK(added == "1.0");
    CHECK(offers(d, stationField(added, "id"), "1.3"));
    CHECK_FALSE(offers(d, stationField(added, "id"), "0.2"));
    d.set(stationField(added, "listen"), "nowhere");
    d.set(stationField(added, "id"), "1.3");
    CHECK(d.value(stationField("1.3", "listen")) == "nowhere");
    d.set(stationField("1.3", "listen"), "127.0.0.1:2399");

    d.set(stationField("1.3", "role"), "printer");
    CHECK_FALSE(d.applies(stationField("1.3", "access")));
    d.set(stationField("1.3", "output"), "txtout");
    CHECK(problemAt(d, stationField("1.3", "output")) == "txtout output needs a path");
    d.set(stationField("1.3", "output-path"), "/tmp/out");
    CHECK(problemAt(d, stationField("1.3", "output")).empty());
    CHECK(d.value(stationField("1.3", "listen")).empty());
    CHECK(d.applies(stationField("1.3", "output-path")));

    CHECK_FALSE(offers(d, stationField("0.0", "access"), "listener"));
    CHECK_FALSE(offers(d, stationField("0.0", "role"), "printer"));
    CHECK_FALSE(d.applies(stationField("0.0", "id")));

    d.removeStation("1.3");
    CHECK_FALSE(d.edited());
}

TEST_CASE("a typed router credential is an edit and is never in the commands")
{
    ConfigDraft d = draftOf(builtIn());
    CHECK_FALSE(d.applies(lineField("snusnu")));
    d.set(lineField("snusnu-link"), "on");
    d.set(lineField("token-from"), "env");
    CHECK_FALSE(problemAt(d, lineField("snusnu-token")).empty());
    d.set(lineField("snusnu-token"), "TOKEN");
    CHECK(problemAt(d, lineField("snusnu-token")).empty());
    CHECK(d.config().commLines.front().snusnuTokenSource == "env:TOKEN");
    const EmulatorConfig applied = d.config();
    d.reset(applied);
    d.set(lineField("token-from"), "typed");
    d.set(lineField("snusnu-token"), "hunter2");
    CHECK(d.edited());
    for (const std::string& line : monitor::ConfigurationRenderer::renderCommands(d.config()))
        CHECK(line.find("hunter2") == std::string::npos);
    d.set(lineField("installed"), "off");
    CHECK(contains(monitor::ConfigurationRenderer::renderCommands(d.config()), "set line1 none"));
}

TEST_CASE("what applying said stays at the field until it changes")
{
    ConfigDraft d = draftOf(builtIn());
    d.report({{Field::multiplex(), "address in use", false}});
    CHECK(problemAt(d, Field::multiplex()) == "address in use");
    d.set(Field::multiplex(), "127.0.0.1:2310");
    CHECK(problemAt(d, Field::multiplex()).empty());
}

TEST_CASE("a draft with every page changed is applied as it is shown")
{
    monitor::SimulatorSession session;
    session.executeTokens({"set", "terminal", "multiplex", "off"});
    ConfigDraft d = draftOf(session.definition());
    d.set(Field::machine("model"), "5360");
    d.set({"storage", "disk0", "mode"}, "overlay");
    d.set({"network", "terminal", "gui"}, "off");
    d.set(Field::advanced("listener-auto-signon"), "on");
    d.set(lineField("snusnu-partner"), "NET.PEER");
    const std::string added = d.addStation();
    d.set(stationField(added, "access"), "gui");
    session.applyConfiguration(d.config());
    CHECK(monitor::ConfigurationRenderer::renderCommands(session.definition()) ==
          monitor::ConfigurationRenderer::renderCommands(d.config()));
    CHECK(d.follow(session.definition()));
    CHECK_FALSE(d.edited());
}

TEST_CASE("progress nobody looked at is replaced, the beginning and the end are kept")
{
    gui::TaskFeed feed;
    gui::TaskEvent e;
    e.label = "a file";
    CHECK(feed.put(e));
    e.what = gui::TaskEvent::What::Advanced;
    for (int i = 0; i < 1000; ++i) {
        e.progress.done = i;
        CHECK_FALSE(feed.put(e));
    }
    e.what = gui::TaskEvent::What::Ended;
    CHECK_FALSE(feed.put(e));
    const auto events = feed.take();
    REQUIRE(events.size() == 3);
    CHECK(events[0].label == "a file");
    CHECK(events[1].progress.done == 999);
    CHECK(feed.take().empty());
    CHECK(feed.put(e));
}

TEST_CASE("a progress bar's position")
{
    host::TaskProgress p;
    CHECK(gui::taskPosition(p, 1000) == -1);
    p.done = 5;
    CHECK(gui::taskPosition(p, 1000) == -1);
    p.total = 10;
    CHECK(gui::taskPosition(p, 1000) == 500);
    p.done = 20;
    CHECK(gui::taskPosition(p, 1000) == 1000);
    host::TaskProgress step;
    step.step = 1;
    step.steps = 4;
    CHECK(gui::taskPosition(step, 1000) == 0);
    step.step = 4;
    CHECK(gui::taskPosition(step, 1000) == 750);
}

TEST_CASE("a new machine prints to the tray")
{
    const EmulatorConfig c = gui::newMachine("/disks/a.img", "/data/output");
    CHECK(c.volumePath == "/disks/a.img");
    int printers = 0;
    for (const auto& s : c.stations) {
        if (!s.isPrinter()) continue;
        ++printers;
        CHECK(s.printerOutput == "tray");
        CHECK(s.printerOutputPath == "/data/output");
    }
    CHECK(printers > 0);
    CHECK(configuration::checkDraft(c, true).empty());
}

TEST_CASE("what saving over a file loses")
{
    using Line = monitor::UnsavedLine;
    CHECK_FALSE(gui::fileLoss({}).any());
    const gui::FileLoss loss = gui::fileLoss({{1, Line::Kind::Comment, {}}, {2, Line::Kind::Command, "ipl"},
                                              {3, Line::Kind::Command, "do"}, {4, Line::Kind::Command, "ipl"},
                                              {5, Line::Kind::Credential, "set"}});
    CHECK(loss.comments);
    CHECK(loss.credential);
    CHECK(loss.commands == std::vector<std::string>{"ipl", "do"});
}
