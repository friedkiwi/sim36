// What the GUI's Configuration tab, task dialog and wizard decide without
// Windows (src/Gui/Model).
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>

#include "Gui/Model/ChoiceLabels.h"
#include "Gui/Model/ReleaseLabel.h"
#include "Gui/Model/ConfigDraft.h"
#include "Gui/Model/MachineFile.h"
#include "Gui/Model/TaskFeed.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"
#include "TempPath.h"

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

TEST_CASE("a draft with edits takes what else the session changed")
{
    ConfigDraft d = draftOf(builtIn());
    d.set(Field::advanced("task-work-area-sectors"), "90");
    d.set(stationField("0.3", "listen"), "127.0.0.1:5999");
    EmulatorConfig session = builtIn();
    session.iplType = "attend";
    session.multiplexPort = 2400;
    session.firmwarePaths["5362"] = "a.bin";
    session.findStation(0, 2)->listenPort = 5250;
    session.findStation(0, 3)->listenPort = 5251;
    session.stations.erase(std::find_if(session.stations.begin(), session.stations.end(),
                                        [](const auto& s) { return s.id() == "0.6"; }));
    configuration::StationConfig added;
    added.port = 1;
    added.address = 4;
    session.stations.push_back(added);
    CHECK(d.follow(session));
    CHECK(d.edited());
    const EmulatorConfig& c = d.config();
    CHECK(c.iplType == "attend");
    CHECK(c.multiplexPort == 2400);
    CHECK(c.firmwarePaths.at("5362") == "a.bin");
    CHECK(c.findStation(0, 2)->listenPort == 5250);
    CHECK(c.findStation(0, 6) == nullptr);
    CHECK(c.findStation(1, 4) != nullptr);
    // What was edited here stays: the number, and the whole station 0.3.
    CHECK(c.taskWorkAreaSectors == 90);
    CHECK(c.findStation(0, 3)->listenPort != 5251);
    d.revert();
    CHECK(d.config().findStation(0, 3)->listenPort == 5251);
}

TEST_CASE("an edited CSP type or storage size stands while other settings change")
{
    ConfigDraft d = draftOf(builtIn());
    d.set(Field::machine("csp-type"), "microcode");
    REQUIRE(problemAt(d, Field::machine("csp-type")).empty());
    const std::string model = d.config().model;
    EmulatorConfig session = builtIn();
    session.iplType = "attend";
    d.follow(session);
    CHECK(d.config().iplType == "attend");
    CHECK(d.config().cspType == "microcode");
    CHECK(d.config().model == model);
    CHECK(problemAt(d, Field::machine("csp-type")).empty());
    CHECK(problemAt(d, Field::machine("model")).empty());

    // The IPL detected the model the edit brings, and it is let go again.
    session.model = model;
    session.modelOrigin = configuration::ModelOrigin::UnitDefinitionTable;
    d.reset(session);
    d.set(Field::machine("csp-type"), "microcode");
    session.chooseModelAutomatically();
    d.follow(session);
    CHECK(problemAt(d, Field::machine("csp-type")).empty());

    session.chooseModel("5362");
    session.selectCspType("microcode");
    d.reset(session);
    d.set(Field::machine("storage"), "256K");
    REQUIRE(d.edited());
    session.cspAttachments = "none";
    d.follow(session);
    CHECK(d.config().cspAttachments == "none");
    CHECK(d.config().mainStorageKb == 256);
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
    CHECK(d.config().model == "5362");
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
    CHECK(problemAt(d, stationField("1.3", "listen")) == "listen needs host:port");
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

TEST_CASE("a station has only the settings its role and its access use")
{
    ConfigDraft d = draftOf(builtIn());
    const auto used = [&d](const std::string& id) {
        std::vector<std::string> fields;
        for (const char* f : {"id", "role", "device-code", "access", "output", "listen", "output-path", "paper", "signon-at-ipl"})
            if (d.applies(stationField(id, f))) fields.push_back(f);
        return fields;
    };
    using Fields = std::vector<std::string>;
    CHECK(used("0.0") == Fields{"role", "device-code", "access", "signon-at-ipl"});
    const Fields display = {"id", "role", "device-code", "access", "signon-at-ipl"};
    const Fields listening = {"id", "role", "device-code", "access", "listen", "signon-at-ipl"};
    CHECK(used("0.2") == display);
    d.set(stationField("0.2", "access"), "listener");
    CHECK(used("0.2") == listening);
    d.set(stationField("0.2", "access"), "multiplex");
    CHECK(used("0.2") == display);
    // Without the multiplexer the default is the station's own listener.
    CHECK(used("0.3") == display);
    CHECK(d.applies(Field::multiplex()));
    d.set({"network", "terminal", "multiplex"}, "off");
    CHECK(used("0.3") == listening);
    CHECK(d.applies(Field::multiplex()));   // for 0.2
    d.set(stationField("0.2", "access"), "default");
    CHECK_FALSE(d.applies(Field::multiplex()));
    d.set({"network", "terminal", "gui"}, "on");
    CHECK(used("0.3") == display);

    const std::string printer = d.addStation();
    d.set(stationField(printer, "role"), "printer");
    d.set(stationField(printer, "output"), "tn5250");
    CHECK(used(printer) == Fields{"id", "role", "output", "listen"});
    d.set(stationField(printer, "output"), "console");
    CHECK(used(printer) == Fields{"id", "role", "output", "paper"});
    d.set(stationField(printer, "output"), "pdfout");
    CHECK(used(printer) == Fields{"id", "role", "output", "output-path", "paper"});
    CHECK(used("7.6").empty());
}

TEST_CASE("the settings of all stations become their commands")
{
    ConfigDraft d = draftOf(builtIn());
    const auto commands = [&d] { return monitor::ConfigurationRenderer::renderCommands(d.config()); };
    d.set({"network", "terminal", "multiplex"}, "off");
    CHECK(contains(commands(), "set terminal multiplex off"));
    d.set(Field::multiplex(), "127.0.0.1:2400");
    CHECK(contains(commands(), "set terminal multiplex listen 127.0.0.1:2400"));
    d.set({"network", "terminal", "gui"}, "on");
    CHECK(contains(commands(), "set terminal gui on"));
    d.set({"network", "terminal", "gui"}, "off");
    CHECK(contains(commands(), "set terminal gui off"));
    d.set(Field::twx1(7), "127.0.0.1:2407");
    CHECK(contains(commands(), "set terminal twx1 7 listen 127.0.0.1:2407"));
    // A listener that is not shown is kept.
    d.set(stationField("0.2", "listen"), "127.0.0.1:2502");
    d.set(stationField("0.2", "access"), "gui");
    CHECK(d.value(stationField("0.2", "listen")) == "127.0.0.1:2502");
    CHECK(contains(commands(), "set station 0.2 listen 127.0.0.1:2502"));
}

TEST_CASE("a typed router credential is an edit and is never in the commands")
{
    ConfigDraft d = draftOf(builtIn());
    CHECK_FALSE(d.applies(lineField("snusnu")));
    d.set(lineField("snusnu-link"), "on");
    d.set(lineField("snusnu-token"), "hunter2");
    // Without a disk only an IPL is refused.
    for (const auto& p : d.problems()) CHECK_MESSAGE(p.onlyStopsIpl, p.message);
    CHECK(d.edited());
    for (const std::string& line : monitor::ConfigurationRenderer::renderCommands(d.config()))
        CHECK(line.find("hunter2") == std::string::npos);
    d.set(lineField("installed"), "off");
    CHECK(contains(monitor::ConfigurationRenderer::renderCommands(d.config()), "set line1 none"));
}

TEST_CASE("a router credential from a variable or file stays until one is typed")
{
    EmulatorConfig session = builtIn();
    session.commLines.front().snusnu = true;
    session.commLines.front().snusnuTokenSource = "env:TOKEN";
    ConfigDraft d = draftOf(session);
    CHECK(d.value(lineField("token-source")) == "env:TOKEN");
    CHECK(d.value(lineField("snusnu-token")).empty());
    d.set(lineField("snusnu-partner"), "NET.PEER");
    CHECK(d.config().commLines.front().snusnuTokenSource == "env:TOKEN");
    d.set(lineField("snusnu-token"), "hunter2");
    CHECK(d.config().commLines.front().snusnuTokenSource.empty());
    CHECK(d.value(lineField("token-source")).empty());
    d.set(lineField("snusnu-token"), "");
    CHECK(d.config().commLines.front().snusnuTokenSource == "env:TOKEN");
}

TEST_CASE("each choice has one label, and none shows a device code")
{
    ConfigDraft d = draftOf(builtIn());
    const std::string printer = d.addStation();
    d.set(stationField(printer, "role"), "printer");
    std::vector<Field> lists;
    for (const char* f : {"model", "storage", "csp-type", "csp-attachments", "ipl-source", "ipl-type"})
        lists.push_back(Field::machine(f));
    for (const char* f : {"role", "device-code", "access"}) lists.push_back(stationField("0.0", f));
    for (const char* f : {"device-code", "output", "paper"}) lists.push_back(stationField(printer, f));
    d.set(Field::machine("csp-type"), "microcode");
    for (const Field& f : lists) {
        std::set<std::pair<unsigned, std::string>> seen;
        CHECK_FALSE(d.choices(f).empty());
        for (const ConfigDraft::Choice& c : d.choices(f)) {
            const gui::ChoiceLabel l = gui::choiceLabel(f.field, c.value);
            CAPTURE(c.value);
            CHECK((l.id != 0) != !l.text.empty());
            CHECK(seen.insert({l.id, l.text}).second);
            if (f.field == "device-code") CHECK(l.text != c.value);
        }
    }
    CHECK(gui::choiceLabel("device-code", "11").text == "3180 Model 2");
    CHECK(gui::choiceLabel("csp-type", "advanced36").text == "advanced36");
    CHECK(gui::choiceLabel("csp-type", "microcode").text == "microcode");
}

TEST_CASE("a DBCS display is not offered, but a file that has one keeps it")
{
    EmulatorConfig session = builtIn();
    ConfigDraft d = draftOf(session);
    CHECK_FALSE(offers(d, stationField("0.0", "device-code"), "31"));
    session.stations.front().deviceCode = "31";
    session.stations.front().deviceCodeGiven = true;
    d = draftOf(session);
    CHECK(offers(d, stationField("0.0", "device-code"), "31"));
    CHECK(d.value(stationField("0.0", "device-code")) == "31");
    CHECK(gui::choiceLabel("device-code", "31").id != 0);
    CHECK_FALSE(d.edited());
}

TEST_CASE("what applying said stays at the field until it changes")
{
    ConfigDraft d = draftOf(builtIn());
    d.report({{Field::multiplex(), "address in use", false}});
    CHECK(problemAt(d, Field::multiplex()) == "address in use");
    // It is shown, but does not keep another edit from being applied.
    for (const auto& p : d.refusals()) CHECK(p.onlyStopsIpl);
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

TEST_CASE("a release on a model's own CSP is named after the model")
{
    install::ReleaseDefinition d;
    d.id = "r2";
    d.model = "5362";
    CHECK(gui::releaseLabel(d).number == "2");
    CHECK(gui::releaseLabel(d).cspModel.empty());
    d.id = "r1-csp";
    d.model = "5360";
    d.cspType = "microcode";
    CHECK(gui::releaseLabel(d).number == "1");
    CHECK(gui::releaseLabel(d).cspModel == "5360");

    // No two of the list look the same.
    std::set<std::string> names;
    for (const install::ReleaseDefinition& r : install::releases()) {
        const gui::ReleaseLabel label = gui::releaseLabel(r);
        CHECK_MESSAGE(names.insert(label.number + "/" + label.cspModel).second, r.id);
    }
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

TEST_CASE("a copy in small pieces does not flood the window")
{
    gui::TaskFeed feed;
    gui::TaskEvent e;
    int told = 0;
    // One that looks at each event at once.
    const auto put = [&] { if (feed.put(e)) ++told, feed.take(); };
    put();
    e.what = gui::TaskEvent::What::Advanced;
    e.progress.total = 200000;
    for (int i = 1; i <= 200000; ++i) {
        e.progress.done = i;
        if (i == 200000) told = 0;
        put();
        if (i == 199999) CHECK(told <= 201);
    }
    CHECK(told == 1);   // the end is shown
    e.progress.text = "another step";
    CHECK(feed.put(e));
    feed.take();
    e.what = gui::TaskEvent::What::Ended;
    CHECK(feed.put(e));
    feed.take();
    e.what = gui::TaskEvent::What::Advanced;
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

TEST_CASE("a new machine is the built-in one with its disk")
{
    const EmulatorConfig c = gui::newMachine("/disks/a.img");
    CHECK(c.volumePath == "/disks/a.img");
    CHECK(c.stations == EmulatorConfig::defaultStations());
    CHECK(configuration::checkDraft(c, true).empty());
}

TEST_CASE("the open file: unsaved settings, a file read in part, and one another program changed")
{
    using Overwrite = gui::OpenFile::Overwrite;
    const auto folder = std::filesystem::temp_directory_path() / ("sim36-open-file-" + sim36::test::processTag());
    std::filesystem::create_directories(folder);
    const std::string path = (folder / "machine.sim").string(), other = (folder / "other.sim").string();
    std::ofstream(path) << "set machine model 5362\n";
    std::ofstream(other) << "x\n";
    gui::OpenFile f;
    f.opening(path);
    f.opened(true, "a");
    CHECK_FALSE(f.unsaved("a"));
    CHECK(f.unsaved("b"));
    CHECK(f.overwrite(path) == Overwrite::Safe);
    CHECK(f.overwrite((folder / "." / "machine.sim").string()) == Overwrite::Safe);
    std::ofstream(path, std::ios::app) << "set machine ipl-type attend\n";
    CHECK(f.overwrite(path) == Overwrite::Changed);
    CHECK(f.overwrite((folder / "." / "machine.sim").string()) == Overwrite::Changed);
    CHECK(f.overwrite(other) == Overwrite::Safe);
    f.saved(path, "b");
    CHECK(f.overwrite(path) == Overwrite::Safe);
    CHECK_FALSE(f.unsaved("b"));
    // `save config` typed at the monitor, or in a file it ran.
    std::ofstream(path) << "set machine ipl-type attend\nset machine model 5364\nset machine ipl-source disk\n";
    CHECK(f.overwrite(path) == Overwrite::Changed);
    f.commandSaved(other, "d");
    CHECK(f.unsaved("d"));
    CHECK(f.overwrite(path) == Overwrite::Changed);
    f.commandSaved(path, "c");
    CHECK_FALSE(f.unsaved("c"));
    CHECK(f.overwrite(path) == Overwrite::Safe);
    f.opening(path);
    f.opened(false, "a");
    CHECK(f.overwrite(path) == Overwrite::Unread);
    std::filesystem::remove(path);
    CHECK(f.overwrite(path) == Overwrite::Safe);
    std::filesystem::remove_all(folder);

    CHECK(gui::commandWords(" QUIT").at(0) == "quit");
    CHECK(gui::commandWords("exit").at(0) == "quit");
    CHECK(gui::commandWords("panic").at(0) == "panic");
    CHECK(gui::commandWords("IPL pause").at(0) == "ipl");
    CHECK(gui::commandWords("stop") == std::vector<std::string>{"stop"});
    CHECK(gui::commandWords("stop xyz").size() == 2);
    CHECK(gui::commandWords("show quit").at(0) == "show");
    CHECK(gui::commandWords("'").empty());
    CHECK(gui::commandWords("").empty());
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
