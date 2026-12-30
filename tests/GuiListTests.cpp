// The Network Terminals window, the Printers tab and Media > New without their windows.
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "Gui/Model/NewMedium.h"
#include "Gui/Model/PrinterJobs.h"
#include "Gui/Model/RowSync.h"
#include "Gui/Model/TerminalRows.h"
#include "Monitor/SimulatorSession.h"
#include "TempPath.h"

using namespace sim36;
using namespace sim36::gui;
using host::TerminalSessionInfo;
using JobState = host::PrintTrayJob::State;
using Rows = std::vector<int>;

namespace {

TrayJob job(unsigned int sequence, const std::string& station, const std::string& title, int pages, bool read = false,
            JobState state = JobState::Finished)
{
    TrayJob j;
    j.folder = "tray";
    j.job.sequence = sequence;
    j.job.id = "job-" + std::to_string(sequence);
    j.job.station = station;
    j.job.title = title;
    j.job.pages = pages;
    j.job.read = read;
    j.job.state = state;
    j.job.started = 1000 + static_cast<std::time_t>(sequence);
    return j;
}

std::vector<unsigned int> order(std::vector<TrayJob> jobs, JobColumn column, bool ascending)
{
    sortJobs(jobs, column, ascending);
    std::vector<unsigned int> found;
    for (const TrayJob& j : jobs) found.push_back(j.job.sequence);
    return found;
}

}  // namespace

TEST_CASE("list rows: the selection and the scroll position follow their rows")
{
    const std::vector<std::string> before = {"a", "b", "c", "d", "e"};
    SUBCASE("rows inserted above")
    {
        const RowPosition p = followRows(before, {"x", "y", "a", "b", "c", "d", "e"}, {{1, 3}, 3, 2});
        CHECK(p.selected == Rows{3, 5});
        CHECK(p.focused == 5);
        CHECK(p.top == 4);
    }
    SUBCASE("a list at its top stays there")
    {
        const RowPosition p = followRows(before, {"x", "a", "b", "c", "d", "e"}, {{0}, 0, 0});
        CHECK(p.selected == Rows{1});
        CHECK(p.top == 0);
    }
    SUBCASE("rows that are gone")
    {
        const RowPosition p = followRows(before, {"a", "e"}, {{1, 2, 4}, 2, 2});
        CHECK(p.selected == Rows{1});
        CHECK(p.focused == 1);
        CHECK(p.top == 1);
    }
    SUBCASE("sorted the other way")
    {
        const RowPosition p = followRows(before, {"e", "d", "c", "b", "a"}, {{0, 1}, 1, 0});
        CHECK(p.selected == Rows{3, 4});
        CHECK(p.focused == 3);
    }
    SUBCASE("everything gone, and nothing there before")
    {
        const RowPosition p = followRows(before, {}, {{1}, 1, 3});
        CHECK(p.selected.empty());
        CHECK(p.focused == -1);
        CHECK(p.top == 0);
        const RowPosition q = followRows({}, before, {{}, -1, 0});
        CHECK(q.selected.empty());
        CHECK(q.focused == -1);
        CHECK(q.top == 0);
    }
}

TEST_CASE("list rows: a time in the host's zone")
{
    CHECK(localTimeText(0).empty());
    const std::string t = localTimeText(1'800'000'000);
    REQUIRE(t.size() == 16);
    CHECK(t[10] == ' ');
}

TEST_CASE("terminal rows: what the commands apply to")
{
    TerminalSessionInfo display;
    display.station = "0.2";
    display.peer = "127.0.0.1:50000";
    TerminalSessionInfo menu = display;
    menu.station.clear();
    menu.state = TerminalSessionInfo::State::Menu;
    TerminalSessionInfo printer = display;
    printer.station = "0.4";
    printer.kind = host::StationKind::Printer;
    TerminalSessionInfo console = display;
    console.station = "0.0";
    TerminalSessionInfo parked = display;
    parked.state = TerminalSessionInfo::State::Parked;
    TerminalSessionInfo tab = display;
    tab.local = true;

    const auto shown = networkSessions({display, tab, menu});
    REQUIRE(shown.size() == 2);
    CHECK(shown[1].station.empty());

    CHECK(disconnectCommand(display) == "disconnect station 0.2");
    CHECK(disconnectCommand(menu) == "disconnect client 127.0.0.1:50000");
    CHECK(resetCommand(display) == "reset station 0.2");

    CHECK(canReset(display, true, false));
    CHECK_FALSE(canReset(display, false, false));
    CHECK_FALSE(canReset(display, true, true));
    CHECK(canReset(console, true, true));
    CHECK_FALSE(canReset(menu, true, false));
    CHECK_FALSE(canReset(parked, true, false));
    CHECK_FALSE(canReset(printer, true, false));

    // The same connection on the menu and on a station is one row.
    CHECK(terminalKey(menu) == terminalKey(display));
    menu.connectedSince += std::chrono::seconds(1);
    CHECK(terminalKey(menu) != terminalKey(display));
}

TEST_CASE("printer jobs: order, unread count and file names")
{
    const std::vector<TrayJob> jobs = {job(1, "0.4", "PAYROLL", 3), job(2, "0.1", "INVENTORY", 1, true),
                                       job(3, "0.4", "", 0, false, JobState::Printing), job(4, "0.1", "PAYROLL", 1)};
    using Order = std::vector<unsigned int>;
    CHECK(order(jobs, JobColumn::Time, false) == Order{4, 3, 2, 1});
    CHECK(order(jobs, JobColumn::Time, true) == Order{1, 2, 3, 4});
    CHECK(order(jobs, JobColumn::Printer, true) == Order{2, 4, 1, 3});
    CHECK(order(jobs, JobColumn::Title, false) == Order{4, 1, 2, 3});
    CHECK(order(jobs, JobColumn::Pages, true) == Order{3, 2, 4, 1});
    CHECK(order(jobs, JobColumn::State, true) == Order{3, 1, 2, 4});
    CHECK(unreadJobs(jobs) == 2);
    CHECK(jobKey(jobs[0]) == "tray/job-1");

    CHECK(suggestedFileName(jobs[0].job) == "PAYROLL");
    CHECK(suggestedFileName(jobs[2].job) == "job-3");
    CHECK(suggestedFileName(job(5, "0.1", "A/R: \"LEDGER\"  12/30.", 1).job) == "A R LEDGER 12 30");
    CHECK(suggestedFileName(job(6, "0.1", "CON", 1).job) == "job-6");
    CHECK(suggestedFileName(job(7, "0.1", std::string(80, 'X'), 1).job).size() == 60);
}

TEST_CASE("printer jobs: the folders come from the definition, each once")
{
    configuration::EmulatorConfig c;
    c.stations.clear();
    CHECK(trayPrinters(c).defaultPrinter.empty());
    const auto folder = std::filesystem::temp_directory_path() / ("sim36-gui-tray-" + test::processTag());
    std::filesystem::create_directories(folder);
    for (int address : {5, 1, 4, 6}) {
        configuration::StationConfig s;
        s.address = address;
        s.role = address == 6 ? "display" : "printer";
        c.stations.push_back(s);
    }
    TrayPrinters found = trayPrinters(c);
    CHECK(found.stations.empty());
    CHECK(found.folders.empty());
    CHECK(found.defaultPrinter == "0.1");
    for (auto& s : c.stations) {
        s.printerOutput = "tray";
        s.printerOutputPath = folder.string();
    }
    c.stations[2].printerOutputPath = (folder / ".").string();
    c.stations[1].printerOutputPath = "other";
    found = trayPrinters(c);
    CHECK(found.stations == std::vector<std::string>{"0.5", "0.1", "0.4"});
    CHECK(found.folders == std::vector<std::string>{folder.string(), "other"});
    std::filesystem::remove_all(folder);
}

TEST_CASE("printer jobs: a page fills the paper in proportion")
{
    const host::PrinterForm form;
    // Letter, landscape, a quarter inch margin, 600 by 300 dots an inch.
    const PagePlacement p = placeOnPaper(form, 6300, 2400, 600, 300);
    CHECK(p.scaleX / p.scaleY == doctest::Approx(2.0));
    CHECK(form.width * p.scaleX == doctest::Approx(6300));
    CHECK(form.height * p.scaleY <= 2400.001);
    CHECK(p.x == doctest::Approx(0));
    CHECK(p.y == doctest::Approx((2400 - form.height * p.scaleY) / 2));
}

TEST_CASE("printer form: its shapes stay on the page, in the paper's colours")
{
    using Kind = host::PrinterFormShape::Kind;
    const host::PrinterForm form;
    for (const std::string paper : {"green", "blue", "white"}) {
        const host::PrinterPalette palette = host::printerPalette(paper);
        int bands = 0, labels = 0, holes = 0, rules = 0;
        for (const host::PrinterFormShape& s : host::printerFormShapes(form, palette)) {
            CHECK(s.x - s.radius >= 0);
            CHECK(s.y - s.radius >= 0);
            CHECK(s.x + s.width + s.radius <= form.width);
            CHECK(s.y + s.height + s.radius <= form.height);
            if (s.kind == Kind::Band) {
                ++bands;
                CHECK(s.fill.r == palette.light.r);
            }
            if (s.kind == Kind::Rule) {
                ++rules;
                CHECK(s.stroke.g == palette.dark.g);
            }
            labels += s.kind == Kind::Label ? 1 : 0;
            holes += s.kind == Kind::Hole ? 1 : 0;
        }
        CHECK(bands == 10);
        CHECK(rules == 27);
        CHECK(labels == 140);
        CHECK(holes == 44);
    }
}

namespace {

// Not there yet; with a space, as a user's folders have.
std::filesystem::path mediumFile(const std::string& name)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / (test::processTag() + " " + name);
    std::filesystem::remove(path);
    return path;
}

}  // namespace

TEST_CASE("new medium: every diskette type offered can be created, and no two look the same")
{
    std::set<std::string> labels;
    const auto formats = storage::BlankMedia::disketteFormats();
    REQUIRE(!formats.empty());
    CHECK(disketteKilobytes(formats.front()) == 1225);
    for (const auto& f : formats) {
        CHECK(labels.insert(f.typeName() + " " + std::to_string(disketteKilobytes(f))).second);
        const std::filesystem::path path = mediumFile("new diskette.img");
        monitor::SimulatorSession session;
        session.execute(createDisketteCommand(path.u8string(), f));
        CHECK(std::filesystem::file_size(path) == static_cast<std::uintmax_t>(f.totalBytes()));
        CHECK(session.definition().diskettePath == path.u8string());
        // Again over the same file: the operator has agreed.
        session.execute(createDisketteCommand(path.u8string(), f));
        CHECK(session.definition().diskettePath == path.u8string());
    }
}

TEST_CASE("new medium: a tape is labelled and mounted")
{
    const std::filesystem::path path = mediumFile("new tape.tap");
    monitor::SimulatorSession session;
    session.execute(createTapeCommand(path.u8string(), "TAPE01"));
    CHECK(std::filesystem::file_size(path) > 80);
    REQUIRE(session.definition().tape);
    CHECK(session.definition().tape->path == path.u8string());
}
