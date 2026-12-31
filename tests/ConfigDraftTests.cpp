// The configuration draft a UI edits: its check, applying it in one step,
// the choices offered, the commands shown, and the review of a file that is
// about to be replaced.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Configuration/ConfigCheck.h"
#include "Configuration/ConfigChoices.h"
#include "Configuration/ConfigError.h"
#include "Configuration/SettingRules.h"
#include "Host/Sockets.h"
#include "Monitor/CommandFileReview.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"
#include "Storage/BlankMedia.h"
#include "TempPath.h"

using namespace sim36::configuration;
using sim36::monitor::CommandFileReview;
using sim36::monitor::CommandRegistry;
using sim36::monitor::ConfigurationError;
using sim36::monitor::ConfigurationRenderer;
using sim36::monitor::MonitorError;
using sim36::monitor::SimulatorSession;
using sim36::monitor::UnsavedLine;
namespace fs = std::filesystem;

namespace {

struct Folder {
    fs::path path;
    Folder()
    {
        static int count = 0;
        path = fs::temp_directory_path() / ("sim36-draft-" + sim36::test::processTag() + "-" + std::to_string(++count));
        fs::create_directories(path);
    }
    ~Folder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string write(const std::string& name, const std::string& text) const
    {
        const fs::path p = path / name;
        std::ofstream(p, std::ios::binary) << text;
        return p.string();
    }
    std::string disk(const std::string& name) const { return write(name, std::string(64 * 256, '\0')); }
};

// "stations/0.3/device-code: message" for each problem.
std::vector<std::string> lines(const std::vector<ConfigProblem>& problems)
{
    std::vector<std::string> out;
    for (const ConfigProblem& p : problems) out.push_back(p.field.id() + ": " + p.message);
    return out;
}

bool has(const std::vector<ConfigProblem>& problems, const std::string& line)
{
    const std::vector<std::string> all = lines(problems);
    return std::find(all.begin(), all.end(), line) != all.end();
}

EmulatorConfig draft()
{
    EmulatorConfig c;
    c.volumePath = "x.img";
    c.applyDefaultStationsIfNoneDeclared();
    return c;
}

std::vector<std::string> values(const std::vector<choices::Choice>& list)
{
    std::vector<std::string> out;
    for (const choices::Choice& c : list) out.push_back(c.value);
    return out;
}

using Words = std::vector<std::string>;

// A port nobody listens on: bound for a moment, then let go.
struct HeldPort {
    sim36::host::SocketHandle socket;
    explicit HeldPort(int port)
    {
        std::string error;
        socket = sim36::host::Sockets::listenOn("127.0.0.1", port, error);
        REQUIRE_MESSAGE(socket != sim36::host::kInvalidSocket, error);
    }
    ~HeldPort() { sim36::host::Sockets::close(socket); }
};

bool canBind(int port)
{
    std::string error;
    const sim36::host::SocketHandle s = sim36::host::Sockets::listenOn("127.0.0.1", port, error);
    if (s == sim36::host::kInvalidSocket) return false;
    sim36::host::Sockets::close(s);
    return true;
}

}  // namespace

TEST_CASE("draft: every problem is reported with its field")
{
    CHECK(checkDraft(draft()).empty());

    EmulatorConfig c = draft();
    c.model = "5364";
    c.mainStorageKb = 512;
    c.cspType = "microcode";
    c.cspAttachments = "c0";
    c.iplSourceName = "drum";
    c.iplOption = 0x10000;
    c.findStation(0, 3)->deviceCode = "ZZ";
    c.findStation(0, 4)->role = "plotter";
    c.findStation(0, 5)->listenPort = 70000;
    c.multiplexPort = 0;
    c.firmwarePaths["5362"] = "none";
    c.firmwarePaths["5361"] = "x.bin";
    const std::vector<ConfigProblem> p = checkDraft(c);
    CHECK(p.size() == 11);
    CHECK(has(p, "machine/machine/storage: model 5364 does not take 512K of main storage; it takes 256K or 1024K"));
    CHECK(has(p, "machine/machine/csp-type: CSP type microcode does not support machine model 5364"));
    CHECK(has(p, "machine/machine/csp-attachments: csp-attachments must be default, slca-e or none, not 'c0'"));
    CHECK(has(p, "machine/machine/ipl-source: IPL source must be 'disk', 'diskette', or 'tape'"));
    CHECK(has(p, "machine/machine/ipl-option: IPL option is four hex digits, 0000 to FFFF"));
    CHECK(has(p, "stations/0.4/role: station role is console, display, or printer"));
    CHECK(has(p, "stations/0.5/listen: listen needs host:port or off"));
    CHECK(has(p, "network/multiplex/listen: set terminal multiplex listen needs host:port"));
    CHECK(has(p, "machine/firmware/5362: the 5362 ROS is required; 'none' is only for an optional file"));
    CHECK(has(p, "machine/firmware/5361: no firmware file is known for '5361'; the known ones are 5362, 5362-panel, 5363, 5364"));
    CHECK(std::count_if(p.begin(), p.end(), [](const ConfigProblem& q) {
              return q.field.id() == "stations/0.3/device-code";
          }) == 1);
}

TEST_CASE("draft: validate reports the first problem of the check")
{
    EmulatorConfig c = draft();
    c.stations[2].deviceCode = "PB";
    c.stations[3].listenPort = c.stations[4].listenPort;
    const std::vector<ConfigProblem> p = checkDefinition(c);
    REQUIRE(p.size() == 2);
    CHECK(p[0].field.id() == "stations/0.2/device-code");
    CHECK(p[1].field.id() == "stations/0.4/listen");
    CHECK_THROWS_WITH_AS(c.validate("t"), ("t: " + p[0].message).c_str(), ConfigError);

    // What a file or a command accepts, a draft accepts.
    c = draft();
    c.iplSourceName = "0x08";
    CHECK(checkDraft(c).empty());
    c.iplSourceName = "tape-04";
    c.taskWorkAreaSectors = 70000;
    c.hostProcessorFeature = 0x12345;
    CHECK(checkDraft(c).empty());
    CHECK_NOTHROW(c.validate("t"));

    // A machine without a disk is a definition, but not one that can IPL.
    c = draft();
    c.volumePath.clear();
    REQUIRE(checkDraft(c).size() == 1);
    CHECK(checkDraft(c)[0].field.id() == "storage/disk0/path");
    CHECK(checkDraft(c)[0].onlyStopsIpl);
}

TEST_CASE("draft: the communications lines and shared endpoints")
{
    EmulatorConfig c = draft();
    CommLineConfig& l = c.commLines[0];
    l.snusnuUrl = "http://x";
    l.snusnuTokenSource = "s3cret";
    l.snusnuCaFile = "/nonexistent/ca.pem";
    l.snusnuLocalCp = "A.B.C";
    l.snusnuPartner = "NAME";
    l.protocol = "bsc";
    CommLineConfig again;
    c.commLines.push_back(again);
    CommLineConfig nine;
    nine.line = 9;
    c.commLines.push_back(nine);
    std::vector<ConfigProblem> p = checkDraft(c);
    CHECK(p.size() == 8);
    CHECK(has(p, "communications/line1/snusnu: line1: the URL must start with wss://, or ws:// to a loopback address"));
    CHECK(has(p, "communications/line1/snusnu-token: line1: snusnu-token must be env:NAME or file:PATH"));
    CHECK(has(p, "communications/line1/snusnu-ca-file: line1: CA file /nonexistent/ca.pem not found"));
    CHECK(has(p, "communications/line1/line: duplicate line1"));
    CHECK(has(p, "communications/line9/line: line9: line number must be 1-8"));

    c = draft();
    c.twx1[0] = {"127.0.0.1", 2300};
    c.twx1[1] = {"127.0.0.1", 5251};
    c.twx1[2] = {"127.0.0.1", 5251};
    p = checkDraft(c);
    REQUIRE(p.size() == 2);
    CHECK(has(p, "network/twx1-0/listen: twx1 0 and terminal multiplex share 127.0.0.1:2300"));
    CHECK(has(p, "network/twx1-2/listen: twx1 2 and twx1 1 share 127.0.0.1:5251"));
    // A display's own port counts only while it is used.
    c = draft();
    c.twx1[1] = {"127.0.0.1", 2303};
    CHECK(checkDraft(c).empty());
    c.stationMultiplex = false;
    CHECK(has(checkDraft(c), "stations/0.3/listen: station 0.3 and twx1 1 share 127.0.0.1:2303"));
}

TEST_CASE("draft: a role, an output and a model bring what their commands bring")
{
    SimulatorSession s;
    s.execute("set station default");
    EmulatorConfig c = s.definition();
    c.findStation(0, 2)->changeRole("printer");
    c.findStation(0, 2)->changeOutput("txtout", "jobs");
    c.findStation(0, 1)->changeRole("display");
    c.chooseModel("9402-436");
    s.execute("set station 0.2 role printer");
    s.execute("set station 0.2 output txtout jobs");
    s.execute("set station 0.1 role display");
    s.execute("set machine model 9402-436");
    CHECK(c.stations == s.definition().stations);
    CHECK(c.hostModel == "436");
    CHECK(ConfigurationRenderer::renderReplay(c) == ConfigurationRenderer::renderReplay(s.definition()));
}

TEST_CASE("apply: the draft replaces the definition, and the drives stay")
{
    Folder folder;
    SimulatorSession s;
    s.execute("set terminal multiplex off");
    s.execute("set station default");
    s.execute("attach diskette0 kept.img ro");
    s.execute("attach tape0 kept.tap rw");

    EmulatorConfig c = s.definition();
    c.volumePath = folder.disk("disk.img");
    c.chooseModel("5364");
    c.mainStorageKb = 256;
    c.iplType = "attended";
    c.diskettePath = "other.img";
    c.tape.reset();
    CommLineConfig two;
    two.line = 2;
    two.snusnuPartner = "neta.cp1";
    c.commLines.insert(c.commLines.begin(), two);
    for (StationConfig& st : c.stations) st.listenPort = 0;
    c.stations[2].listenPort = 24871;
    CHECK(s.applyConfiguration(c).empty());

    const EmulatorConfig& d = s.definition();
    CHECK(d.model == "5364");
    CHECK(d.mainStorageKb == 256);
    CHECK(d.iplType == "attend");
    CHECK(d.volumePath == c.volumePath);
    CHECK(d.diskettePath == "kept.img");
    CHECK(d.disketteReadOnly);
    REQUIRE(d.tape);
    CHECK(d.tape->path == "kept.tap");
    REQUIRE(d.commLines.size() == 2);
    CHECK(d.commLines[0].line == 1);
    CHECK(d.commLines[1].snusnuPartner == "NETA.CP1");
    c.commLines[0].snusnuPartner = "None";
    CHECK(s.applyConfiguration(c).empty());
    CHECK(s.definition().findCommLine(2)->snusnuPartner == "none");
    CHECK_FALSE(canBind(24871));   // the station listens
}

TEST_CASE("apply: a refused draft changes nothing")
{
    Folder folder;
    SimulatorSession s;
    s.execute("set terminal multiplex off");
    s.execute("set station 0.0 role console");
    const std::string before = ConfigurationRenderer::renderReplay(s.definition());
    EmulatorConfig c = s.definition();
    c.volumePath.clear();
    c.iplOption = 0x1000;
    c.stations[0].role = "printer";
    c.stations[0].printerPaper = "purple";
    try {
        s.applyConfiguration(c);
        FAIL("accepted");
    } catch (const ConfigurationError& e) {
        // The missing disk is listed but does not refuse the draft.
        CHECK(std::string(e.what()) == "station 0.0 cannot be a printer; it is the system console");
        CHECK(e.problems().size() == 3);
        CHECK(e.problems().back().onlyStopsIpl);
    }
    CHECK(ConfigurationRenderer::renderReplay(s.definition()) == before);

    c = s.definition();
    c.volumePath = (folder.path / "missing.img").string();
    c.iplOption = 0x1000;
    REQUIRE(s.checkConfiguration(c).size() == 1);
    CHECK(s.checkConfiguration(c)[0].field.id() == "storage/disk0/path");
    CHECK_THROWS_AS(s.applyConfiguration(c), ConfigurationError);
    CHECK(ConfigurationRenderer::renderReplay(s.definition()) == before);

    // A machine without a disk can be applied.
    c.volumePath.clear();
    CHECK_NOTHROW(s.applyConfiguration(c));
    CHECK(s.definition().iplOption == 0x1000);
}

TEST_CASE("apply: refused while a machine is constructed")
{
    Folder folder;
    SimulatorSession s;
    s.execute("set terminal multiplex off");
    s.execute("set station 0.0 role console");
    s.execute("attach disk0 '" + folder.disk("disk.img") + "' overlay");
    s.execute("ipl pause");
    EmulatorConfig c = s.definition();
    c.iplOption = 0x1000;
    CHECK(s.checkConfiguration(c).empty());
    CHECK_THROWS_WITH_AS(s.applyConfiguration(c),
                         "machine definition is latched by the current IPL; use 'reset' before changing it", MonitorError);
    s.execute("reset --yes");
    CHECK(s.applyConfiguration(c).empty());
    CHECK(s.definition().iplOption == 0x1000);
}

TEST_CASE("apply: endpoints can change hands in one step")
{
    SimulatorSession s;
    s.execute("set terminal multiplex listen 127.0.0.1:24881");
    s.execute("set terminal multiplex on");
    s.execute("set terminal twx1 1 listen 127.0.0.1:24882");
    s.execute("set station 0.0 role console");
    s.execute("set station 0.1 role printer");
    s.execute("set station 0.1 listen 127.0.0.1:24883");
    s.execute("set station 0.2 role printer");
    s.execute("set station 0.2 listen 127.0.0.1:24884");
    REQUIRE(s.multiplexerEndpoint() == "127.0.0.1:24881");

    EmulatorConfig c = s.definition();
    c.multiplexPort = 24882;
    c.twx1[1].port = 24883;
    c.findStation(0, 1)->listenPort = 24884;
    c.findStation(0, 2)->listenPort = 24881;
    CHECK(lines(s.applyConfiguration(c)).empty());
    CHECK(s.multiplexerEndpoint() == "127.0.0.1:24882");
    for (int port : {24881, 24882, 24883, 24884}) CHECK_FALSE(canBind(port));

    c.stationMultiplex = false;
    c.twx1[1].port = 0;
    c.stations.pop_back();
    CHECK(lines(s.applyConfiguration(c)).empty());
    CHECK(s.multiplexerEndpoint().empty());
    for (int port : {24881, 24882, 24883}) CHECK(canBind(port));
}

TEST_CASE("apply: a listener that cannot open is a warning on its field")
{
    SimulatorSession s;
    s.execute("set terminal multiplex listen 127.0.0.1:24891");
    s.execute("set terminal multiplex on");
    s.execute("set station 0.0 role console");
    s.execute("set station 0.1 role printer");

    const auto one = std::make_unique<HeldPort>(24892);
    const HeldPort two(24893), three(24894);
    EmulatorConfig c = s.definition();
    c.multiplexPort = 24892;
    c.twx1[1] = {"127.0.0.1", 24893};
    c.findStation(0, 1)->listenPort = 24894;
    c.iplOption = 0x1000;
    // The unit tests have no operator, where a command would throw.
    const std::vector<ConfigProblem> w = s.applyConfiguration(c);
    REQUIRE(w.size() == 3);
    CHECK(w[0].field.id() == "network/multiplex/listen");
    CHECK(w[1].field.id() == "network/twx1-1/listen");
    CHECK(w[2].field.id() == "stations/0.1/listen");
    CHECK(s.definition().multiplexPort == 24892);
    CHECK(s.definition().iplOption == 0x1000);
    CHECK(s.multiplexerEndpoint().empty());
}

TEST_CASE("apply: what failed is tried again")
{
    SimulatorSession s;
    s.execute("set station 0.0 role console");
    EmulatorConfig c = s.definition();
    c.multiplexPort = 24896;
    {
        const HeldPort held(24896);
        CHECK(s.applyConfiguration(c).size() == 1);
    }
    CHECK(s.applyConfiguration(c).empty());
    CHECK(s.multiplexerEndpoint() == "127.0.0.1:24896");
}

TEST_CASE("choices: each one is accepted by its command")
{
    for (const choices::Choice& m : choices::models()) {
        CAPTURE(m.value);
        CHECK_FALSE(m.description.empty());
        const choices::StorageChoices sizes = choices::storage(m.value);
        CHECK(ModelTable::isStorageSize(m.value, sizes.defaultKb));
        CHECK(sizes.sizesKb.empty() == (sizes.stepKb != 0));
        for (int kb : sizes.sizesKb) {
            SimulatorSession s;
            s.execute("set machine model " + m.value);
            CHECK_NOTHROW(s.execute("set machine storage " + std::to_string(kb) + "K"));
        }
        for (const choices::Choice& t : choices::cspTypes(m.value)) {
            EmulatorConfig c = draft();
            c.chooseModel(m.value);
            c.cspType = t.value;
            CHECK(checkDraft(c).empty());
        }
    }
    CHECK(values(choices::cspTypes("5362")) == Words{"advanced36", "microcode"});
    CHECK(values(choices::cspTypes("5360")) == Words{"advanced36"});
    EmulatorConfig unchosen;
    CHECK(values(choices::cspTypes(unchosen)) == Words{"advanced36", "microcode"});
    unchosen.selectCspType("microcode");
    CHECK(CspTypeTable::supportsModel("microcode", unchosen.model));
    unchosen.chooseModel("5360");
    CHECK(values(choices::cspTypes(unchosen)) == Words{"advanced36"});
    CHECK(values(choices::cspAttachments("microcode", "5362")) == Words{"default", "slca-e", "none"});
    CHECK(choices::cspAttachments("advanced36", "5362").empty());
    CHECK(choices::cspAttachments("microcode", "5360").empty());
    CHECK(values(choices::iplSources()) == Words{"disk", "diskette", "tape"});
    CHECK(values(choices::iplTypes()) == Words{"unattend", "attend"});
    CHECK(values(choices::stationRoles(0, 0)) == Words{"console", "display"});
    CHECK(values(choices::stationRoles(0, 1)) == Words{"display", "printer"});
    CHECK(values(choices::printerPapers()) == Words{"green", "blue", "gray", "orange", "white"});

    SimulatorSession s;
    s.execute("set station 0.1 role printer");
    for (const choices::Choice& o : choices::printerOutputs()) {
        std::string searched;
        if (o.value == "pdfout" && settings::pdfFontMissing(searched)) continue;
        CHECK_NOTHROW(s.execute("set station 0.1 output " + o.value + (settings::outputTakesPath(o.value) ? " x" : "")));
    }
    for (const choices::Choice& p : choices::iplSources()) CHECK_NOTHROW(s.execute("set machine ipl-source " + p.value));

    for (bool printer : {false, true}) {
        const std::vector<choices::Choice> codes = choices::deviceCodes(printer);
        CHECK(codes.size() == (printer ? 1 : 12));
        for (const choices::Choice& code : codes) {
            CHECK_FALSE(code.description.empty());
            EmulatorConfig c = draft();
            StationConfig& st = *c.findStation(0, printer ? 1 : 2);
            st.deviceCode = code.value;
            st.deviceCodeGiven = true;
            CHECK(checkDraft(c).empty());
        }
    }
}

TEST_CASE("choices: blank media are what create makes")
{
    std::string summary;
    for (const auto& command : CommandRegistry::all())
        if (std::string(command.name) == "create") summary = command.summary;
    for (const choices::Choice& d : choices::blankDisks()) {
        CHECK_NOTHROW(sim36::storage::BlankMedia::parseDiskBytes(d.value));
        CHECK(summary.find(d.value) != std::string::npos);
    }
    const std::vector<choices::BlankDiskette> all = choices::blankDiskettes();
    REQUIRE(all.size() == 7);
    CHECK(all[0].type == "8");
    CHECK(all[0].sectorBytes == 1024);
    CHECK(all[0].description == "8-inch, two-sided, 1024-byte sectors");
    std::set<std::string> seen;
    for (const choices::BlankDiskette& d : all) {
        const auto f = sim36::storage::BlankMedia::parseDisketteType(d.type, std::to_string(d.sectorBytes));
        CHECK(d.size == std::to_string(f.totalBytes() / 1024) + "K");
        CHECK(seen.insert(d.description).second);
    }
}

TEST_CASE("show commands: the lines of save config, never a credential")
{
    EmulatorConfig c = draft();
    c.commLines[0].snusnu = true;
    c.commLines[0].snusnuToken = std::make_shared<const Secret>("s3cret");
    CommLineConfig two;
    two.line = 2;
    two.snusnu = true;
    two.snusnuTokenSource = "s3cret";   // put in the wrong place
    c.commLines.push_back(two);
    std::string joined;
    for (const std::string& line : ConfigurationRenderer::renderCommands(c)) joined += line + "\n";
    CHECK(joined == ConfigurationRenderer::renderReplay(c));
    CHECK(joined.find("s3cret") == std::string::npos);
    CHECK(joined.find("# line2: the router credential") != std::string::npos);
    CHECK(two.describeToken() == "(entered, not shown)");
    CHECK(ConfigurationRenderer::renderCommands(EmulatorConfig()) == Words{ConfigurationRenderer::kAllDefaultsComment});
}

TEST_CASE("file review: only what save config would drop is listed")
{
    Folder folder;
    auto review = [&](const std::string& text) {
        std::vector<std::string> out;
        for (const UnsavedLine& u : CommandFileReview::unsavedLines(folder.write("f.sim", text)))
            out.push_back(std::to_string(u.line) + " " +
                          (u.kind == UnsavedLine::Kind::Comment ? "comment" : u.kind == UnsavedLine::Kind::Command ? "command" : "credential") +
                          (u.verb.empty() ? "" : " " + u.verb));
        return out;
    };
    CHECK(CommandFileReview::unsavedLines((folder.path / "none.sim").string()).empty());
    CHECK_THROWS_AS(CommandFileReview::unsavedLines(folder.path.string()), MonitorError);

    // Settings in any spelling, blank lines and quoted semicolons.
    CHECK(review("SET Machine model 5362\r\n\n  \nattach disk0 \"a;b #1.img\" rw\nset line1 snusnu-token env:TOKEN\n"
                 "eject tape0\nremove station 0.3\nset station 0.2 role display\nset disk0 overlay\n").empty());
    CHECK(review("# my machine\nset disk0 overlay ; why\nipl\ndo more.sim\nset station 0.2 render wtd\n"
                 "set tape0 wrap on\nset panel key service\ncreate disk0 x 30M\nattach tu\nset disk0 'open\n"
                 "set line1 snusnu-token s3cret\nexit\n[machine]\n") ==
          Words{"1 comment", "2 comment", "3 command ipl", "4 command do", "5 command set", "6 command set",
                "7 command set", "8 command create", "9 command attach", "10 command", "11 credential set",
                "12 command quit", "13 command [machine]"});

    // A file `save config` wrote, with every comment it can write.
    EmulatorConfig c = draft();
    c.modelOrigin = ModelOrigin::Default;
    c.mainStorageKb = 100;
    c.commLines[0].snusnu = true;
    c.commLines[0].snusnuToken = std::make_shared<const Secret>("s3cret");
    const std::string saved = ConfigurationRenderer::renderReplay(c);
    CHECK(std::count(saved.begin(), saved.end(), '#') == 2);
    CHECK(review(saved).empty());
    CHECK(review(ConfigurationRenderer::renderReplay(EmulatorConfig())).empty());
}

TEST_CASE("apply: a station's access moves it between listener, multiplexer and tab")
{
    using sim36::configuration::StationAccess;
    SimulatorSession s;
    s.setGuiTerminals(true);
    s.execute("set station 0.0 role console");
    s.execute("set station 0.2 role display");
    s.execute("set station 0.2 listen 127.0.0.1:24891");
    s.execute("set terminal multiplex listen 127.0.0.1:24892");
    s.activateConfiguredServices();
    CHECK(canBind(24891));
    CHECK(canBind(24892));   // both displays are tabs
    CHECK(s.localTerminals().stations() == std::vector<std::string>{"0.0", "0.2"});

    EmulatorConfig c = s.definition();
    c.findStation(0, 2)->access = StationAccess::Listener;
    CHECK(s.applyConfiguration(c).empty());
    CHECK_FALSE(canBind(24891));
    CHECK(s.localTerminals().stations() == std::vector<std::string>{"0.0"});

    c.findStation(0, 2)->access = StationAccess::Multiplex;
    CHECK(s.applyConfiguration(c).empty());
    CHECK(canBind(24891));
    CHECK_FALSE(canBind(24892));

    c.findStation(0, 0)->access = StationAccess::Listener;
    REQUIRE(s.checkConfiguration(c).size() == 2);   // and no disk
    CHECK(s.checkConfiguration(c)[1].field.id() == "stations/0.0/access");
}
