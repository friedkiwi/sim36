// The autoinstall step engine against a scripted console.  Everything here is
// synthetic: no IBM media.
#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Install/InstallEngine.h"
#include "Install/ReleaseDefinition.h"

using namespace sim36;
using namespace sim36::install;

namespace {

// A console that plays a scripted SSP installation: each panel says what
// it shows, its input fields, and what happens on Enter.
class FakeConsole : public InstallTarget {
public:
    struct Panel {
        std::vector<std::string> rows;            // row text, from row 1
        std::vector<ScreenField> fields;
        std::function<void(FakeConsole&)> enter;  // what Enter does
        int cursorRow = 1, cursorCol = 1;
    };

    std::map<std::string, Panel> panels;
    std::string current;
    bool running = true;
    int checks = 0;
    double clock = 0;
    std::string src;                               // the microcode CSP's reference code
    std::function<void(FakeConsole&)> onLoad;      // what the panel's Load does
    processors::microcode::CspStop cspStop = processors::microcode::CspStop::None;
    double busyUntil = 0;                          // the keyboard is locked until then
    std::vector<std::string> log;                  // keys, inserts, typing, IPLs
    std::map<std::pair<int, int>, std::string> typed;
    std::string inserted;

    void show(const std::string& name)
    {
        current = name;
        typed.clear();
    }

    ScreenSnapshot screen() override
    {
        ScreenSnapshot s;
        const Panel& p = panels.at(current);
        for (int r = 0; r < 24; ++r) {
            std::string row = r < static_cast<int>(p.rows.size()) ? p.rows[static_cast<std::size_t>(r)] : "";
            row.resize(80, ' ');
            s.visible.push_back(row);
            s.all.push_back(row);
        }
        s.inputFields = p.fields;
        s.cursorRow = p.cursorRow;
        s.cursorCol = p.cursorCol;
        return s;
    }
    bool typeInto(int row, int col, const std::string& text) override
    {
        for (const ScreenField& f : panels.at(current).fields)
            if (f.row == row && col >= f.col && col < f.col + f.length) {
                typed[{f.row, f.col}] = text;
                log.push_back("type " + text);
                return true;
            }
        return false;
    }
    bool inputInvited() override { return clock >= busyUntil; }
    bool light = false;                            // message waiting
    bool messageWaiting() override { return light; }
    void sendKey(const std::string& key) override
    {
        log.push_back("key " + key);
        if (key == "Enter" && panels.at(current).enter) panels.at(current).enter(*this);
    }
    void insertDiskette(const std::string& path) override
    {
        inserted = path;
        log.push_back("insert " + path);
    }
    void ejectDiskette() override { log.push_back("eject"); }
    void iplFromDisk() override
    {
        log.push_back("ipl disk");
        running = true;
        show("signon");
    }
    void powerOff() override
    {
        log.push_back("power off");
        running = false;
    }
    void panelLoad(int function, const std::string& data) override
    {
        log.push_back("panel load " + std::to_string(function) + " " + data);
        running = true;
        cspStop = processors::microcode::CspStop::None;
        if (onLoad) onLoad(*this);
    }
    MachineCondition condition() override
    {
        MachineCondition c;
        c.constructed = true;
        c.running = running;
        c.checks = checks;
        c.lastCheck = "SVC not serviced";
        c.src = src;
        c.cspStop = cspStop;
        return c;
    }
    double now() override { return clock; }
    void pause(int milliseconds) override { clock += milliseconds / 1000.0; }
    void progress(const std::string&) override {}
};

ReleaseDefinition engineRelease()
{
    ReleaseDefinition d;
    d.id = "fake";
    d.title = "fake";
    d.model = "5364";
    d.minimumDiskBytes = 1;
    d.iplDate = "121687";
    d.files = {{"F.zip", "https://example.invalid/F.zip", std::string(64, 'a'), 1}};
    d.volumes = {{"01", "F.zip", "a.IMD", ""}, {"02", "F.zip", "b.IMD", ""}, {"05", "F.zip", "c.IMD", ""}};
    d.iplVolume = "01";
    d.expectedMessages = {"SYS-3908", "SYS-5518", "SYS-5590"};
    d.responders = {{"SYS-5518", "Enter"}};
    d.steps = {
        {StepKind::WaitScreen, "GENERATION - SIGN ON", "", 60, ""},
        {StepKind::Answer, "functional microcode", "N", 0, ""},
        {StepKind::Send, "Enter", "", 0, ""},
        {StepKind::WaitScreen, "SYS-3908", "", 60, ""},
        {StepKind::Send, "Enter", "", 0, ""},
        {StepKind::WaitStopped, "", "", 600, ""},
        {StepKind::EjectDiskette, "", "", 0, ""},
        {StepKind::IplFromDisk, "", "", 0, ""},
        {StepKind::WaitScreen, "IPL SIGN ON", "", 60, ""},
        {StepKind::Answer, "User ID", "OPER", 0, ""},
        {StepKind::Answer, "Date", "{date}", 0, ""},
        {StepKind::Send, "Enter", "", 0, ""},
        {StepKind::WaitScreen, "Ready for option number or command", "", 60, ""},
    };
    d.successCheck = {{StepKind::TypeAtCursor, "STATUS USERS", "", 0, ""},
                      {StepKind::Send, "Enter", "", 0, ""},
                      {StepKind::WaitScreen, "SYS-5590", "", 60, ""}};
    return d;
}

void scriptInstallation(FakeConsole& c)
{
    c.panels["gen"] = {{"SSP GENERATION - SIGN ON", "", "  Load functional microcode? . . . Y"},
                       {{3, 38, 1}},
                       [](FakeConsole& f) { f.show("messages"); }};
    c.panels["messages"] = {{"MESSAGES", "", "SYS-3908 System error--an invalid SSP was found"},
                            {},
                            [](FakeConsole& f) { f.show("ask02"); }};
    c.panels["ask02"] = {{"INPUT/OUTPUT", "Insert diskette: 02 of 11"}, {}, [](FakeConsole& f) {
                             if (f.inserted == "/m/02.img") f.show("ask05");
                         }};
    c.panels["ask05"] = {{"INPUT/OUTPUT", "Insert diskette: 05 of 11"}, {}, [](FakeConsole& f) {
                             if (f.inserted == "/m/05.img") {
                                 f.show("done");
                                 f.running = false;   // SSP stops the machine for the IPL from disk
                             }
                         }};
    c.panels["done"] = {{"SSP generation complete"}, {}, nullptr};
    c.panels["signon"] = {{"IPL SIGN ON", "", "  User ID . . .", "  Date  . . . ."},
                          {{3, 20, 8}, {4, 20, 6}},
                          [](FakeConsole& f) {
                              if (f.typed[{3, 20}] == "OPER" && f.typed[{4, 20}] == "121687") f.show("warning");
                          }};
    c.panels["warning"] = {{"SYS-5518 Earlier date entered"}, {}, [](FakeConsole& f) { f.show("main"); }};
    c.panels["main"] = {{"MAIN  Main System/36 help menu", "", "Ready for option number or command"},
                        {{20, 2, 70}},
                        [](FakeConsole& f) {
                            if (f.typed[{20, 2}] == "STATUS USERS") f.show("status");
                        },
                        20,
                        2};
    c.panels["status"] = {{"SYS-5590 No user jobs currently active"}, {}, nullptr};
    c.show("gen");
}

const std::map<std::string, std::string> kVolumes = {{"01", "/m/01.img"}, {"02", "/m/02.img"}, {"05", "/m/05.img"}};

}  // namespace

TEST_CASE("step engine: a scripted installation from the sign-on to the success check")
{
    FakeConsole c;
    scriptInstallation(c);
    const ReleaseDefinition d = engineRelease();
    InstallEngine engine(d, c, kVolumes);
    const InstallFailure f = engine.run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    const std::vector<std::string> want = {
        "type N",        "key Enter", "key Enter", "insert /m/02.img", "key Enter", "insert /m/05.img",
        "key Enter",     "eject",     "ipl disk",  "type OPER",        "type 121687", "key Enter",
        "key Enter",     "type STATUS USERS",      "key Enter"};
    CHECK(c.log == want);
    CHECK(c.current == "status");
}

TEST_CASE("step engine: autoinstall check signs an installed system on and runs only the checks")
{
    FakeConsole c;
    scriptInstallation(c);
    c.show("signon");
    ReleaseDefinition d = engineRelease();
    // The sign-on is the end of the steps, after the IPL from disk.
    d.signOn.assign(d.steps.end() - 5, d.steps.end());
    d.programChecks = {{StepKind::TypeAtCursor, "STATUS USERS", "", 0, ""},
                       {StepKind::Send, "Enter", "", 0, ""},
                       {StepKind::WaitScreen, "SYS-5590", "", 60, ""}};
    d.successCheck.clear();
    InstallEngine engine(d, c, {});
    const InstallFailure f = engine.runChecks();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    // No generation, diskette or IPL: the sign-on, then the program check.
    const std::vector<std::string> want = {"type OPER", "type 121687", "key Enter", "key Enter", "type STATUS USERS",
                                           "key Enter"};
    CHECK(c.log == want);
    CHECK(c.current == "status");
}

TEST_CASE("step engine: a step types only once W1 invites input, not when the screen is merely quiet")
{
    // RPGC shows its panel with the keyboard locked for minutes; the next
    // command typed then is type-ahead that the compile's own read can take.
    ReleaseDefinition d = engineRelease();
    d.signOn.assign(d.steps.end() - 5, d.steps.end());
    d.successCheck.clear();
    d.programChecks = {{StepKind::TypeAtCursor, "RPGC HELLO", "", 0, ""},
                       {StepKind::Send, "Enter", "", 0, ""},
                       {StepKind::TypeAtCursor, "// LOAD HELLO", "", 0, ""},
                       {StepKind::Send, "Enter", "", 0, ""},
                       {StepKind::WaitScreen, "SYS-5590", "", 60, ""}};
    for (const double compile : {300.0, 1e9}) {
        FakeConsole c;
        scriptInstallation(c);
        double loadTypedAt = -1;
        c.panels["main"].enter = [compile, &loadTypedAt](FakeConsole& f) {
            if (f.typed[{20, 2}] == "RPGC HELLO") {
                f.busyUntil = f.clock + compile;
                f.typed.clear();
            } else if (f.typed[{20, 2}] == "// LOAD HELLO") {
                loadTypedAt = f.clock;
                f.show("status");
            }
        };
        c.show("signon");
        const InstallFailure f = InstallEngine(d, c, {}).runChecks();
        INFO(f.step << ": " << f.reason << "\n" << f.screen);
        if (compile < 1e6) {
            CHECK_FALSE(f.failed);
            CHECK(loadTypedAt >= c.busyUntil);
        } else {
            REQUIRE(f.failed);
            CHECK(f.reason == "W1 never invited input in 900 s");
            CHECK(f.step.find("type '// LOAD HELLO'") != std::string::npos);
            CHECK(loadTypedAt < 0);
        }
    }
}

TEST_CASE("step engine: an unexpected SYS message stops with the step and the screen")
{
    FakeConsole c;
    scriptInstallation(c);
    c.panels["messages"].rows[2] = "SYS-1234 Something unexpected";
    const ReleaseDefinition d = engineRelease();
    const InstallFailure f = InstallEngine(d, c, kVolumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "SSP reported SYS-1234, which this installation does not expect");
    CHECK(f.step.find("step 4 of 16") == 0);
    CHECK(f.screen.find("SYS-1234 Something unexpected") != std::string::npos);
}

TEST_CASE("step engine: a volume the definition cannot supply, a check, a stop and a timeout")
{
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["ask05"].rows[1] = "Insert diskette: 06 of 11";
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "SSP asks for volume 06, which the definition has no source for");
    }
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["ask02"].enter = [](FakeConsole& f) { f.checks = 1; };
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "machine check: SVC not serviced");
    }
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["messages"].enter = [](FakeConsole& f) { f.running = false; };
        c.panels["signon"].enter = [](FakeConsole& f) { f.running = false; };
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.step.find("wait up to 60s for W1 to show 'Ready for option number or command'") != std::string::npos);
        CHECK(f.reason == "the machine stopped");
    }
    {
        FakeConsole c;
        scriptInstallation(c);
        c.panels["gen"].enter = nullptr;   // the panel never answers
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "timed out after 60s");
        CHECK(f.step.find("SYS-3908") != std::string::npos);
    }
}

TEST_CASE("step engine: a generation that ends waiting at its last panel instead of stopping")
{
    FakeConsole c;
    scriptInstallation(c);
    // SSP leaves the machine running at "MSIPL from disk required".
    c.panels["ask05"].enter = [](FakeConsole& f) {
        if (f.inserted == "/m/05.img") f.show("done");
    };
    c.panels["done"].rows = {"SSP generation complete, MSIPL from disk required."};
    ReleaseDefinition d = engineRelease();
    {
        // Without the panel text the step waits for a stop that never comes.
        const InstallFailure f = InstallEngine(d, c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "timed out after 600s");
    }
    FakeConsole c2;
    scriptInstallation(c2);
    c2.panels["ask05"].enter = c.panels["ask05"].enter;
    c2.panels["done"].rows = c.panels["done"].rows;
    d.steps[5].text = "MSIPL from disk required";
    const double before = c2.clock;
    const InstallFailure f = InstallEngine(d, c2, kVolumes).run();
    INFO(f.step << ": " << f.reason);
    CHECK_FALSE(f.failed);
    CHECK(c2.current == "status");
    CHECK(c2.clock - before >= InstallEngine::kQuietSeconds);
}

namespace {

// After the base installation: CNFIGSSP's programming support panels, then
// the apply asking for diskettes.
void scriptPrograms(FakeConsole& c, ReleaseDefinition& d)
{
    d.volumes.push_back({"5727-UT6, 1", "F.zip", "u1.IMD", ""});
    d.volumes.push_back({"5727-UT6, 2", "F.zip", "u2.IMD", ""});
    d.expectedMessages.insert(d.expectedMessages.end(), {"SYS-3725", "SYS-1485", "SYS-2176", "SYS-5677"});
    d.responders.push_back({"SYS-2176  Options", "Enter", "1"});
    d.programs = {{"Utilities", {"Source entry utility"}, {"SEU has been installed"}, "", ""},
                  {"FORTRAN", {}, {}, "no diskette", ""}};
    d.steps = {{StepKind::WaitScreen, "19.0", "", 60, ""},
               {StepKind::SelectPrograms, "MEMBER MENU", "", 0, ""},
               {StepKind::WaitScreen, "Do you want a printout", "", 600, ""}};
    d.successCheck.clear();
    d.shutdown = {{StepKind::TypeAtCursor, "STOP SYSTEM", "", 0, ""},
                  {StepKind::Send, "Enter", "", 0, ""},
                  {StepKind::WaitScreen, "SYS-5677", "", 60, ""},
                  {StepKind::PowerOff, "", "", 0, ""}};
    // The indicator columns are bypass fields; the '+' goes in the last one.
    c.panels["19.0"] = {{"19.0  PROGRAMMING SUPPORT", "  3. Source entry utility (SEU) . . .", "  6. FORTRAN . . . ."},
                        {{2, 50, 1, true}, {2, 60, 1, false}, {3, 50, 1, true}, {3, 60, 1, false}},
                        [](FakeConsole& f) {
                            if (f.typed[{2, 60}] == "+" && f.typed.count({3, 60}) == 0) f.show("menu");
                        }};
    c.panels["menu"] = {{"CONFIGURATION MEMBER MENU"}, {}, nullptr};
    // The apply: volume 1 by label, its end of volume, a not-ready, done.
    const std::vector<std::string> ask = {"DFU --Insert the diskette containing this file.",
                                          "Diskette label and volume number are ..... 5727-UT6, 1"};
    c.panels["ask1"] = {{ask[0], ask[1], "SYS-3725  Options (0    )"}, {{20, 3, 60}}, [](FakeConsole& f) {
                            if (f.inserted == "/m/u1.img" && f.typed[{20, 3}] == "0") f.show("eov");
                        }, 20, 3};
    c.panels["eov"] = {{ask[0], ask[1], "SEU has been installed", "SYS-1485  Options (0123 )"}, {{20, 3, 60}},
                       [](FakeConsole& f) {
                           if (f.inserted == "/m/u2.img" && f.typed[{20, 3}] == "0") f.show("notready");
                       }, 20, 3};
    c.panels["notready"] = {{ask[0], ask[1], "SYS-2176  Options ( 12  )"}, {{20, 3, 60}}, [](FakeConsole& f) {
                                if (f.typed[{20, 3}] == "1") f.show("printout");
                            }, 20, 3};
    // (The shutdown types STOP SYSTEM on the panel the last step waited for.)
    c.panels["printout"] = {{"Do you want a printout of this configuration?"}, {{20, 3, 60}},
                            [](FakeConsole& f) {
                                if (f.typed[{20, 3}] == "STOP SYSTEM") f.show("stopped");
                            }, 20, 3};
    c.panels["stopped"] = {{"SYS-5677 STOP SYSTEM command has completed."}, {}, nullptr};
    c.panels.at("menu").enter = nullptr;
    c.show("19.0");
}

}  // namespace

TEST_CASE("step engine: licensed programs are marked, their diskettes inserted, and the machine powered off")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    // Leaving the member menu starts the apply.
    c.panels["menu"].rows.push_back("x");
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    InstallEngine engine(d, c, volumes);
    const InstallFailure f = engine.run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    const std::vector<std::string> want = {"type +",          "key Enter", "key Enter", "insert /m/u1.img",
                                           "type 0",          "key Enter", "insert /m/u2.img", "type 0",
                                           "key Enter",       "type 1",    "key Enter", "type STOP SYSTEM",
                                           "key Enter",       "power off"};
    CHECK(c.log == want);
    CHECK(engine.installedPrograms() == std::vector<std::string>{"Utilities"});
}

TEST_CASE("step engine: a licensed program SSP never reports installed fails the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    c.panels["eov"].rows[2] = "";
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "Utilities: SSP never reported 'SEU has been installed'");
}

TEST_CASE("step engine: SSP trying the wrong diskette first (SYS-1493) gets the requested one and option 0")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.expectedMessages.push_back("SYS-1493");
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    c.panels["ask1"].rows[2] = "SYS-1493  Options (0123 )";
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    INFO(f.step << ": " << f.reason);
    CHECK_FALSE(f.failed);
    REQUIRE(c.log.size() > 4);
    CHECK(c.log[3] == "insert /m/u1.img");
    CHECK(c.log[4] == "type 0");
}

TEST_CASE("step engine: a diskette SSP keeps refusing stops the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.expectedMessages.push_back("SYS-1494");
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    // Every answer brings the same refusal back, on a fresh screen.
    c.panels["ask1"].rows[2] = "SYS-1494  Options ( 123 )";
    c.panels["ask1"].enter = [](FakeConsole& f) {
        f.panels["ask1"].rows.push_back("again");
        f.show("ask1");
    };
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "SSP still refuses volume 5727-UT6, 1 after 4 answers (SYS-1494)");
}

TEST_CASE("step engine: a release's licensed program CNFIGSSP never offers stops the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.programs.push_back({"Query", {"Query/36 ."}, {}, "", ""});
    const std::map<std::string, std::string> volumes = {{"01", "/m/01.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "CNFIGSSP never offered Query");
}

TEST_CASE("step engine: SSP sitting on an answered diskette request stops the installation")
{
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    scriptPrograms(c, d);
    d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
    c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
    c.panels["ask1"].enter = nullptr;   // the answer changes nothing
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    const InstallFailure f = InstallEngine(d, c, volumes).run();
    REQUIRE(f.failed);
    CHECK(f.reason == "SSP did not go on after SYS-3725 was answered for volume 5727-UT6, 1 (300 s)");
}

TEST_CASE("step engine: only a declared damage symptom is gone past, and it is reported")
{
    auto build = [](FakeConsole& c, ReleaseDefinition& d) {
        d = engineRelease();
        scriptPrograms(c, d);
        d.steps.insert(d.steps.begin() + 2, {StepKind::Send, "Enter", "", 0, ""});
        c.panels["menu"].enter = [](FakeConsole& f) { f.show("ask1"); };
        c.panels["ask1"].rows.push_back("SYS-5542 #CPML--MIC number 5676 not found in MSG1");
    };
    const std::map<std::string, std::string> volumes = {
        {"01", "/m/01.img"}, {"5727-UT6, 1", "/m/u1.img"}, {"5727-UT6, 2", "/m/u2.img"}};
    {
        FakeConsole c;
        ReleaseDefinition d;
        build(c, d);
        const InstallFailure f = InstallEngine(d, c, volumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "SSP reported SYS-5542, which this installation does not expect");
    }
    {
        FakeConsole c;
        ReleaseDefinition d;
        build(c, d);
        d.knownDamage = {{"01", "SYS-5542", "MIC number 5676 not found", "its text is lost"}};
        InstallEngine engine(d, c, volumes);
        const InstallFailure f = engine.run();
        INFO(f.reason);
        CHECK_FALSE(f.failed);
        REQUIRE(engine.workarounds().size() == 1);
        CHECK(engine.workarounds()[0] ==
              "SYS-5542 (MIC number 5676 not found) went past: volume 01 is damaged; its text is lost");
    }
    {
        // The same message with another text is still an error.
        FakeConsole c;
        ReleaseDefinition d;
        build(c, d);
        d.knownDamage = {{"01", "SYS-5542", "MIC number 1234 not found", "its text is lost"}};
        const InstallFailure f = InstallEngine(d, c, volumes).run();
        CHECK(f.failed);
    }
}

TEST_CASE("step engine: a question in the rolling display is answered once, while it is the last line written")
{
    // Release 1 and 2 BLDLIBR ask "Do you wish to install the SEU format
    // source members?" in the Input-Output display.  The answered line stays
    // on the screen as later output rolls it up; it must not be answered
    // again.
    FakeConsole c;
    ReleaseDefinition d = engineRelease();
    d.steps = {{StepKind::WaitScreen, "BLDLIBR", "", 60, ""}, {StepKind::WaitScreen, "RPG --Insert", "", 60, ""}};
    d.successCheck.clear();
    d.responders = {{"install the SEU format source members", "Enter", "Y", true}};
    const std::string q = " Do you wish to install the SEU format source members? Enter 'Y' or 'N'.";
    c.panels["q"] = {{" BLDLIBR procedure is running", q}, {{23, 3, 60}}, [](FakeConsole& f) {
                         if (f.typed[{23, 3}] == "Y") f.show("rolled");
                     }, 23, 3};
    c.panels["rolled"] = {{" BLDLIBR procedure is running", q, " BLDLIBR procedure is running",
                           "RPG --Insert diskette containing this program product."},
                          {{23, 3, 60}},
                          nullptr,
                          23,
                          3};
    c.show("q");
    const InstallFailure f = InstallEngine(d, c, kVolumes).run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    CHECK(std::count(c.log.begin(), c.log.end(), "type Y") == 1);
    CHECK(c.current == "rolled");
}

TEST_CASE("step engine: cancelled in every kind of wait, it ends at once and is no failure")
{
    // Cancel when the engine first pauses while the named panel shows.
    struct Cancelling : FakeConsole {
        host::CancellationToken token;
        std::string at;
        double cancelledAt = -1;
        std::vector<std::string> steps;
        void pause(int milliseconds) override
        {
            if (cancelledAt < 0 && current == at) {
                cancelledAt = clock;
                token.cancel();
            }
            FakeConsole::pause(milliseconds);
        }
        void step(int number, int count, const std::string& text) override
        {
            steps.push_back(std::to_string(number) + "/" + std::to_string(count) + " " + text);
        }
    };
    ReleaseDefinition d = engineRelease();
    d.steps[0].what = "generation";
    auto run = [&d](Cancelling& c) {
        InstallEngine engine(d, c, kVolumes);
        engine.setCancellation(&c.token);
        const InstallFailure f = engine.run();
        CHECK(f.cancelled);
        CHECK_FALSE(f.failed);
        CHECK(f.reason.empty());
        CHECK(c.clock - c.cancelledAt < 1.5 * InstallEngine::kPollMilliseconds / 1000.0);
        return f;
    };
    for (const char* panel : {"gen", "messages", "ask02", "ask05", "signon", "warning", "main", "status"}) {
        CAPTURE(panel);
        Cancelling c;
        scriptInstallation(c);
        c.at = panel;
        run(c);
        CHECK(c.current == panel);   // no key after the cancellation
    }
    {
        // WaitStopped, with SSP running on for ever.
        Cancelling c;
        scriptInstallation(c);
        c.panels["ask05"].enter = [](FakeConsole& f) { f.show("done"); };
        c.at = "done";
        CHECK(run(c).step.find("step 6 of 16") == 0);
        CHECK(c.steps.front() == "1/16 generation");
        CHECK(c.steps.back() == "6/16 ");
    }
    {
        // Waiting for W1 to invite input.
        Cancelling c;
        scriptInstallation(c);
        c.busyUntil = 1e9;
        c.at = "gen";
        run(c);
    }
    {
        // Set before the first step: nothing is pressed or inserted.
        FakeConsole c;
        scriptInstallation(c);
        host::CancellationToken token;
        token.cancel();
        InstallEngine engine(d, c, kVolumes);
        engine.setCancellation(&token);
        const InstallFailure f = engine.run();
        CHECK(f.cancelled);
        CHECK(c.log.empty());
    }
}

// ---------------------------------------------------------------- the microcode CSP

namespace {

using processors::microcode::CspStop;

// engineRelease() behind a CSP setup of two diskettes.
ReleaseDefinition setupRelease()
{
    ReleaseDefinition d = engineRelease();
    d.volumes.push_back({"DSKT01", "F.zip", "s1.IMD", ""});
    d.volumes.push_back({"DSKT02", "F.zip", "s2.IMD", ""});
    d.setup = {"DSKT01",
               "1000",
               {{StepKind::WaitScreen, "SETUP MENU", "", 60, "setting up the CSP"},
                {StepKind::TypeAtCursor, "1", "", 0, ""},
                {StepKind::Send, "Enter", "", 0, ""},
                {StepKind::WaitScreen, "Insert diskette 02", "", 60, ""},
                {StepKind::InsertVolume, "DSKT02", "", 0, ""},
                {StepKind::Send, "Enter", "", 0, ""},
                {StepKind::WaitScreen, "SETUP COMPLETE", "", 60, ""}}};
    return d;
}

const std::map<std::string, std::string> kSetupVolumes = {{"01", "/m/01.img"},     {"02", "/m/02.img"},
                                                          {"05", "/m/05.img"},     {"DSKT01", "/m/s1.img"},
                                                          {"DSKT02", "/m/s2.img"}};

// The setup's screens, then scriptInstallation() from the Reload on.  They
// hold what the installation would act on: a volume request, a responder's
// text and an unexpected SYS message.
void scriptSetup(FakeConsole& c)
{
    scriptInstallation(c);
    c.src = "1111";
    c.panels["setup"] = {{"SETUP MENU", "SYS-5518 SYS-1234"}, {{20, 2, 10}}, [](FakeConsole& f) {
                             if (f.typed[{20, 2}] == "1") f.show("setup2");
                         }, 20, 2};
    c.panels["setup2"] = {{"Insert diskette 02", "Insert diskette: 02 of 03"}, {}, [](FakeConsole& f) {
                              if (f.inserted == "/m/s2.img") f.show("setupdone");
                          }};
    c.panels["setupdone"] = {{"SETUP COMPLETE", "SYS-1234", "Insert diskette: 05 of 11"}, {}, nullptr};
    c.onLoad = [](FakeConsole& f) { f.show("gen"); };
    c.show("setup");
}

const std::vector<std::string> kSetupLog = {"type 1", "key Enter", "insert /m/s2.img", "key Enter",
                                            "insert /m/01.img", "panel load 2 0000"};

InstallFailure runSrcWait(FakeConsole& c)
{
    ReleaseDefinition d = engineRelease();
    d.steps = {{StepKind::WaitSrc, "00AB", "", 60, ""}};
    d.successCheck.clear();
    c.panels["blank"] = {{}, {}, nullptr};
    c.show("blank");
    return InstallEngine(d, c, kVolumes).run();
}

// Runs a scripted event when the clock reaches its time.
struct TimedConsole : FakeConsole {
    std::map<double, std::function<void(TimedConsole&)>> at;
    void pause(int milliseconds) override
    {
        FakeConsole::pause(milliseconds);
        while (!at.empty() && clock >= at.begin()->first) {
            const auto event = at.begin()->second;
            at.erase(at.begin());
            event(*this);
        }
    }
};

}  // namespace

TEST_CASE("step engine: the CSP setup runs first, then the SSP volume and the Reload, in one count")
{
    struct Counting : FakeConsole {
        std::vector<std::string> steps;
        void step(int number, int count, const std::string& text) override
        {
            steps.push_back(std::to_string(number) + "/" + std::to_string(count) + " " + text);
        }
    } c;
    scriptSetup(c);
    const InstallFailure f = InstallEngine(setupRelease(), c, kSetupVolumes).run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    // The setup's volume requests, responder text and SYS message are left
    // alone; only its own steps act.  Then the installation is the native one.
    FakeConsole native;
    scriptInstallation(native);
    CHECK_FALSE(InstallEngine(engineRelease(), native, kVolumes).run().failed);
    std::vector<std::string> want = kSetupLog;
    want.insert(want.end(), native.log.begin(), native.log.end());
    CHECK(c.log == want);
    // 7 setup steps, the volume, the Load, 13 steps, 3 of the success check.
    REQUIRE(c.steps.size() == 25);
    CHECK(c.steps.front() == "1/25 setting up the CSP");
    CHECK(c.steps[8] == "9/25 Reload from volume 01");
    CHECK(c.steps.back() == "25/25 ");
}

TEST_CASE("step engine: the screen from before the panel Load is not acted on")
{
    // The Load leaves the setup's last screen up for a while; the volume
    // request and SYS message on it are not SSP's.
    TimedConsole c;
    scriptSetup(c);
    c.onLoad = [&c](FakeConsole& f) {
        c.at[f.clock + 30] = [](TimedConsole& t) { t.show("gen"); };
    };
    const InstallFailure f = InstallEngine(setupRelease(), c, kSetupVolumes).run();
    INFO(f.step << ": " << f.reason << "\n" << f.screen);
    CHECK_FALSE(f.failed);
    REQUIRE(c.log.size() > kSetupLog.size());
    CHECK(c.log[kSetupLog.size()] == "type N");
}

TEST_CASE("step engine: a stop, a machine check and a timeout in the CSP setup")
{
    const auto fails = [](const std::function<void(FakeConsole&)>& enter) {
        FakeConsole c;
        scriptSetup(c);
        c.panels["setup"].enter = enter;
        InstallFailure f = InstallEngine(setupRelease(), c, kSetupVolumes).run();
        CHECK(f.failed);
        CHECK(f.step.find("step 4 of 25 (CSP setup): ") == 0);
        return f.reason;
    };
    CHECK(fails([](FakeConsole& c) {
              c.running = false;
              c.cspStop = CspStop::Wait;
              c.src = "6457";
          }) == "the machine stopped with SRC 6457");
    CHECK(fails([](FakeConsole& c) {
              c.running = false;
              c.cspStop = CspStop::PowerOff;
          }) == "the machine stopped with SRC 1111");
    CHECK(fails([](FakeConsole& c) { c.checks = 1; }) == "machine check: SVC not serviced; SRC 1111");
    CHECK(fails(nullptr) == "timed out after 60s; SRC 1111");
}

TEST_CASE("step engine: a machine that stops while a setup step waits to type is reported at once")
{
    TimedConsole c;
    scriptSetup(c);
    c.busyUntil = 1e9;
    c.at[10] = [](TimedConsole& t) {
        t.running = false;
        t.cspStop = CspStop::ProcessorCheckHalt;
        t.src = "6457";
    };
    const InstallFailure f = InstallEngine(setupRelease(), c, kSetupVolumes).run();
    REQUIRE(f.failed);
    CHECK(f.step.find("step 2 of 25 (CSP setup): type '1'") == 0);
    CHECK(f.reason == "the machine stopped with SRC 6457");
    CHECK(c.clock < 15);
}

TEST_CASE("step engine: cancelled in the CSP setup, nothing more is pressed, inserted or loaded")
{
    for (const char* panel : {"setup", "setup2", "setupdone"}) {
        CAPTURE(panel);
        struct Cancelling : FakeConsole {
            host::CancellationToken token;
            std::string at;
            std::size_t logged = 0;
            void pause(int milliseconds) override
            {
                if (current == at && !token.cancelled()) {
                    logged = log.size();
                    token.cancel();
                }
                FakeConsole::pause(milliseconds);
            }
        } c;
        scriptSetup(c);
        c.at = panel;
        const ReleaseDefinition d = setupRelease();
        InstallEngine engine(d, c, kSetupVolumes);
        engine.setCancellation(&c.token);
        const InstallFailure f = engine.run();
        CHECK(f.cancelled);
        CHECK_FALSE(f.failed);
        CHECK(f.step.find("(CSP setup)") != std::string::npos);
        CHECK(c.current == panel);
        CHECK(c.log.size() == c.logged);
    }
}

TEST_CASE("step engine: WaitSrc wants its code up for the settle time, running or stopped")
{
    {
        // Up for a moment, gone, then up to stay.
        TimedConsole c;
        c.src = "0000";
        c.at[5] = [](TimedConsole& t) { t.src = "00AB"; };
        c.at[6] = [](TimedConsole& t) { t.src = "00AC"; };
        c.at[20] = [](TimedConsole& t) { t.src = "00AB"; };
        CHECK_FALSE(runSrcWait(c).failed);
        CHECK(c.clock >= 20 + InstallEngine::kVerdictMilliseconds / 1000.0);
        CHECK(c.clock < 25);
    }
    {
        // Stopped with the code.
        FakeConsole c;
        c.src = "00AB";
        c.running = false;
        c.cspStop = CspStop::Wait;
        CHECK_FALSE(runSrcWait(c).failed);
    }
    {
        FakeConsole c;
        c.src = "6457";
        c.running = false;
        c.cspStop = CspStop::Wait;
        const InstallFailure f = runSrcWait(c);
        REQUIRE(f.failed);
        CHECK(f.step == "step 1 of 1: wait up to 60s for SRC 00AB");
        CHECK(f.reason == "the machine stopped with SRC 6457");
        CHECK(c.clock == 0);
    }
    {
        FakeConsole c;
        c.src = "1111";
        const InstallFailure f = runSrcWait(c);
        REQUIRE(f.failed);
        CHECK(f.reason == "timed out after 60s; SRC 1111");
    }
}

TEST_CASE("step engine: a key waits longer for a settled screen on the microcode CSP")
{
    const auto seconds = [](const std::string& csp) {
        ReleaseDefinition d = engineRelease();
        d.cspType = csp;
        d.steps = {{StepKind::Send, "Enter", "", 60, ""}};
        d.successCheck.clear();
        d.shutdown.clear();
        FakeConsole c;
        double pressed = -1;
        c.panels["panel"] = {{"A PANEL"}, {}, [&pressed](FakeConsole& f) { pressed = f.clock; }};
        c.show("panel");
        CHECK_FALSE(InstallEngine(d, c, kVolumes).run().failed);
        CHECK(c.log == std::vector<std::string>{"key Enter"});
        return pressed;
    };
    const double native = seconds("advanced36");
    CHECK(native >= 0.29);
    CHECK(native < 0.5);
    CHECK(seconds("microcode") >= 1.49);
}

TEST_CASE("step engine: a message is judged on the settled screen")
{
    // The microcode CSP paints a message and its text a row at a time.
    ReleaseDefinition d = engineRelease();
    d.steps = {{StepKind::WaitScreen, "NEXT PANEL", "", 60, ""}};
    d.successCheck.clear();
    d.shutdown.clear();
    d.responders = {{"Invalid directory entry", "Enter"}};
    d.knownDamage = {{"01", "SYS-2520", "#ONLPD --Invalid directory entry", "its text is lost"}};
    const auto prepare = [](TimedConsole& c) {
        c.panels["blank"] = {{}, {}, nullptr};
        c.panels["half"] = {{"SYS-2520 Options ( 123 )"}, {}, nullptr};
        c.panels["whole"] = {{"SYS-2520 Options ( 123 )", "#ONLPD --Invalid directory entry"},
                             {},
                             [](FakeConsole& f) { f.show("next"); }};
        c.panels["other"] = {{"SYS-2520 Options ( 123 )", "#OTHER --Invalid library"}, {}, nullptr};
        c.panels["next"] = {{"NEXT PANEL"}, {}, nullptr};
        c.show("blank");
        c.at[5] = [](TimedConsole& t) { t.show("half"); };
    };
    {
        // The text comes a poll later: the declared damage, and its answer.
        TimedConsole c;
        prepare(c);
        c.at[5.25] = [](TimedConsole& t) { t.show("whole"); };
        InstallEngine engine(d, c, kVolumes);
        const InstallFailure f = engine.run();
        INFO(f.reason);
        CHECK_FALSE(f.failed);
        CHECK(engine.workarounds().size() == 1);
        CHECK(c.log == std::vector<std::string>{"key Enter"});
    }
    {
        // Another text stops it, and the report has that text.
        TimedConsole c;
        prepare(c);
        c.at[5.25] = [](TimedConsole& t) { t.show("other"); };
        const InstallFailure f = InstallEngine(d, c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "SSP reported SYS-2520, which this installation does not expect");
        CHECK(f.screen.find("#OTHER --Invalid library") != std::string::npos);
        CHECK(c.log.empty());
    }
    {
        // The message is gone again.
        TimedConsole c;
        prepare(c);
        c.at[5.5] = [](TimedConsole& t) { t.show("blank"); };
        c.at[20] = [](TimedConsole& t) { t.show("next"); };
        CHECK_FALSE(InstallEngine(d, c, kVolumes).run().failed);
    }
    {
        // A screen that never settles does not hold up the failure.
        TimedConsole c;
        prepare(c);
        for (int i = 0; i < 400; i++)
            c.at[5.25 + i * 0.25] = [i](TimedConsole& t) {
                t.panels["half"].rows = {"SYS-2520 Options ( 123 )", std::to_string(i)};
            };
        const InstallFailure f = InstallEngine(d, c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.reason == "SSP reported SYS-2520, which this installation does not expect");
        CHECK(c.clock < 45);
    }
}

TEST_CASE("step engine: ReadMessages presses Enter once the message-waiting light is on, and again for the next one")
{
    ReleaseDefinition d = engineRelease();
    d.steps = {{StepKind::ReadMessages, "5677", "", 60, ""}};
    d.signOn.clear();
    d.successCheck.clear();
    d.shutdown.clear();
    const auto run = [&d](FakeConsole& c) {
        c.panels["log"].rows = {"STOP SYSTEM"};
        c.panels["other"].rows = {"ANOTHER MESSAGE"};
        c.panels["done"].rows = {"MESSAGE 5677"};
        c.panels["log"].enter = [](FakeConsole& f) { f.light ? f.show("other") : f.show("log"); };
        c.panels["other"].enter = [](FakeConsole& f) { f.light = false; f.show("done"); };
        c.show("log");
        InstallEngine e(d, c, {});
        return e.run();
    };
    {
        TimedConsole c;
        c.at[20] = [](TimedConsole& t) { t.light = true; };
        CHECK_FALSE(run(c).failed);
        CHECK(c.log == std::vector<std::string>{"key Enter", "key Enter"});
        CHECK(c.clock >= 20);
    }
    {
        FakeConsole c;
        c.light = true;
        CHECK_FALSE(run(c).failed);
        CHECK(c.log == std::vector<std::string>{"key Enter", "key Enter"});
        CHECK(c.clock < 20);
    }
    {
        FakeConsole c;
        const InstallFailure f = run(c);
        REQUIRE(f.failed);
        CHECK(f.reason == "timed out after 60s");
        CHECK(c.log.empty());
    }
}

TEST_CASE("step engine: a CSP that stops itself does not end the generation")
{
    for (const CspStop stop : {CspStop::ProcessorCheckHalt, CspStop::PowerOff}) {
        FakeConsole c;
        scriptInstallation(c);
        c.src = "1111";
        c.panels["ask05"].enter = [stop](FakeConsole& f) {
            f.show("done");
            f.running = false;
            f.cspStop = stop;
            f.src = "6457";
        };
        const InstallFailure f = InstallEngine(engineRelease(), c, kVolumes).run();
        REQUIRE(f.failed);
        CHECK(f.step.find("step 6 of 16") == 0);
        CHECK(f.reason == "the machine stopped with SRC 6457");
    }
}

TEST_CASE("step engine: the CSP powering off ends the shutdown, any other stop fails it")
{
    for (const CspStop stop : {CspStop::PowerOff, CspStop::Wait}) {
        FakeConsole c;
        scriptInstallation(c);
        c.src = "1111";
        ReleaseDefinition d = engineRelease();
        d.steps.resize(1);
        d.successCheck.clear();
        d.shutdown = {{StepKind::Send, "Enter", "", 0, ""},
                      {StepKind::WaitScreen, "CONSOLE", "", 60, ""},
                      {StepKind::Send, "Enter", "", 0, ""},
                      {StepKind::WaitScreen, "SYS-5677", "", 60, ""},
                      {StepKind::PowerOff, "", "", 0, ""}};
        c.panels["gen"].enter = [stop](FakeConsole& f) {
            f.running = false;
            f.cspStop = stop;
        };
        const InstallFailure f = InstallEngine(d, c, kVolumes).run();
        if (stop == CspStop::PowerOff) {
            CHECK_FALSE(f.failed);
            CHECK(c.log == std::vector<std::string>{"key Enter", "power off"});
        } else {
            REQUIRE(f.failed);
            CHECK(f.reason == "the machine stopped with SRC 1111");
        }
    }
}
