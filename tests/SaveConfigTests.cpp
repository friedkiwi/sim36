// `save config` writes only what differs from a fresh session, and the file
// it writes rebuilds the same definition when replayed.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Configuration/ModelTable.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"

using namespace sim36::configuration;
using sim36::monitor::ConfigurationRenderer;
using sim36::monitor::SimulatorSession;

namespace {

namespace fs = std::filesystem;

struct ScratchFolder {
    fs::path path;
    ScratchFolder()
    {
        path = fs::temp_directory_path() /
               ("sim36-save-config-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "-" +
                std::to_string(std::random_device{}()));
        fs::create_directories(path);
    }
    ~ScratchFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::vector<StationConfig> sortedStations(const EmulatorConfig& c)
{
    std::vector<StationConfig> s = c.stations.empty() ? EmulatorConfig::defaultStations() : c.stations;
    std::sort(s.begin(), s.end(), [](const StationConfig& a, const StationConfig& b) {
        return a.port != b.port ? a.port < b.port : a.address < b.address;
    });
    return s;
}

TapeConfig tapeOf(const EmulatorConfig& c) { return c.tape ? *c.tape : TapeConfig(); }

// Everything `save config` promises to keep.  Not compared: a detected
// model's evidence, and a router credential typed at the prompt.
void checkSameDefinition(const EmulatorConfig& a, const EmulatorConfig& b)
{
    CHECK(a.modelExplicit() == b.modelExplicit());
    if (a.modelExplicit()) CHECK(a.model == b.model);
    CHECK(a.cspType == b.cspType);
    CHECK(a.cspAttachments == b.cspAttachments);
    CHECK(a.mainStorageKb == b.mainStorageKb);
    CHECK(a.taskWorkAreaSectors == b.taskWorkAreaSectors);
    CHECK(a.hostModel == b.hostModel);
    CHECK(a.hostProcessorFeature == b.hostProcessorFeature);
    CHECK(a.hostProcessorModel == b.hostProcessorModel);
    CHECK(a.iplType == b.iplType);
    CHECK(a.iplSourceName == b.iplSourceName);
    CHECK(a.listenerAutoSignOn == b.listenerAutoSignOn);
    CHECK(a.consoleSignOnRouterKey == b.consoleSignOnRouterKey);
    CHECK(a.consoleSignOnUseRouter == b.consoleSignOnUseRouter);
    CHECK(a.consoleSignOnStatement == b.consoleSignOnStatement);
    CHECK(a.consoleSignOnRequest == b.consoleSignOnRequest);
    CHECK(a.wsInteractive == b.wsInteractive);
    CHECK(a.stationMultiplex == b.stationMultiplex);
    CHECK((a.terminalGui == b.terminalGui));
    CHECK(a.multiplexHost == b.multiplexHost);
    CHECK(a.multiplexPort == b.multiplexPort);
    CHECK((a.twx1 == b.twx1));
    CHECK(a.volumePath == b.volumePath);
    CHECK(a.volumeReadOnly == b.volumeReadOnly);
    CHECK(a.volumeOverlay == b.volumeOverlay);
    CHECK(a.diskettePath == b.diskettePath);
    CHECK(a.disketteReadOnly == b.disketteReadOnly);
    CHECK(tapeOf(a).path == tapeOf(b).path);
    CHECK(tapeOf(a).readOnly == tapeOf(b).readOnly);
    CHECK(a.autoinstallCache == b.autoinstallCache);
    CHECK(a.firmwarePaths == b.firmwarePaths);
    CHECK(sortedStations(a) == sortedStations(b));
    REQUIRE(a.commLines.size() == b.commLines.size());
    for (std::size_t i = 0; i < a.commLines.size(); i++) {
        const CommLineConfig& x = a.commLines[i];
        const CommLineConfig& y = b.commLines[i];
        CHECK(x.line == y.line);
        CHECK(x.protocol == y.protocol);
        CHECK(x.snusnu == y.snusnu);
        CHECK(x.snusnuUrl == y.snusnuUrl);
        CHECK(x.snusnuTokenSource == y.snusnuTokenSource);
        CHECK(x.snusnuCaFile == y.snusnuCaFile);
        CHECK(x.snusnuLocalCp == y.snusnuLocalCp);
        CHECK(x.snusnuPartner == y.snusnuPartner);
    }
}

std::string replayOf(const SimulatorSession& s) { return ConfigurationRenderer::renderReplay(s.definition()); }

bool has(const std::string& text, const std::string& line) { return text.find(line + "\n") != std::string::npos; }

// Replay the rendered file both ways a fresh session can take it: as a
// startup file (no stations yet; the defaults are applied afterwards when
// none were declared) and with `do`-style execution into a session that
// already has the default stations.  The original session lets go of its
// listeners meanwhile, so the replays can bind the same ports, and takes
// the saved file back afterwards.
void checkReplays(SimulatorSession& original, const fs::path& folder)
{
    const EmulatorConfig expected = original.definition();
    const std::string replay = ConfigurationRenderer::renderReplay(expected);
    CAPTURE(replay);
    const fs::path file = folder / "saved.sim";
    {
        std::ofstream out(file, std::ios::binary);
        out << replay;
    }
    original.execute("set station default");

    {
        SimulatorSession startup;
        REQUIRE_NOTHROW(startup.executeFile(file.string(), false));
        EmulatorConfig activated = startup.definition();
        activated.applyDefaultStationsIfNoneDeclared();
        checkSameDefinition(expected, activated);
        // Rendering is stable: the replayed definition renders the same file.
        CHECK(ConfigurationRenderer::renderReplay(activated) == replay);
    }
    {
        SimulatorSession interactive;
        interactive.execute("set station default");
        REQUIRE_NOTHROW(interactive.executeFile(file.string(), false));
        checkSameDefinition(expected, interactive.definition());
    }
    REQUIRE_NOTHROW(original.executeFile(file.string(), false));
    checkSameDefinition(expected, original.definition());
}

}  // namespace

TEST_CASE("save config: a fresh session is all defaults")
{
    SimulatorSession fresh;
    CHECK(replayOf(fresh) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
    fresh.execute("set station default");
    CHECK(replayOf(fresh) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");

    // Setting a value to its default is no difference.
    fresh.execute("set machine ipl-type unattend");
    fresh.execute("set machine csp-type advanced36");
    fresh.execute("set machine csp-attachments default");
    fresh.execute("set terminal multiplex listen 127.0.0.1:2300");
    fresh.execute("set disk0 writable");
    fresh.execute("set diskette0 rw");
    fresh.execute("set tape0 writable");
    fresh.execute("set line1 sdlc");
    fresh.execute("set station 0.3 listen 127.0.0.1:2303");
    CHECK(replayOf(fresh) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
}

TEST_CASE("save config: how stations are reached is kept")
{
    ScratchFolder folder;
    for (const char* gui : {"on", "off"}) {
        CAPTURE(gui);
        SimulatorSession s;
        s.execute("set station default");
        s.execute(std::string("set terminal gui ") + gui);
        s.execute("set station 0.2 access gui");
        s.execute("set station 0.3 access multiplex");
        s.execute("set station 0.4 access listener");
        s.execute("set station 0.5 access listener");
        s.execute("set station 0.5 access default");
        const std::string r = replayOf(s);
        CHECK(has(r, std::string("set terminal gui ") + gui));
        CHECK(has(r, "set station 0.2 access gui"));
        CHECK(has(r, "set station 0.3 access multiplex"));
        CHECK(has(r, "set station 0.4 access listener"));
        CHECK(r.find("0.5") == std::string::npos);
        checkReplays(s, folder.path);
    }
    // Nothing chosen is not `off`, and it is not written.
    SimulatorSession s;
    s.execute("set terminal gui off");
    s.execute("set terminal gui default");
    CHECK_FALSE(s.definition().terminalGui.has_value());
    CHECK(replayOf(s) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
}

TEST_CASE("save config: csp-attachments none is written and read back")
{
    SimulatorSession s;
    s.execute("set machine csp-attachments NONE");
    CHECK(replayOf(s) == "set machine csp-attachments none\n");
    SimulatorSession back;
    for (const char* line : {"set machine csp-attachments none"}) back.execute(line);
    CHECK(back.definition().cspAttachments == "none");
    CHECK_THROWS(s.execute("set machine csp-attachments c0"));
    s.execute("set machine csp-attachments slca-e");
    CHECK(replayOf(s) == "set machine csp-attachments slca-e\n");
}

TEST_CASE("save config: csp-type microcode brings its own defaults")
{
    ScratchFolder folder;
    SimulatorSession s;
    s.execute("set station default");
    s.execute("set machine csp-type microcode");
    CHECK(s.definition().model == "5362");
    CHECK_FALSE(s.definition().modelExplicit());
    CHECK(s.definition().installedStorageKb() == 2048);
    CHECK(s.definition().stations == EmulatorConfig::defaultStations());
    CHECK(replayOf(s) == "set machine csp-type microcode\n");
    checkReplays(s, folder.path);

    SUBCASE("model auto stays the microcode CSP's model")
    {
        s.execute("set machine model 5362");
        s.execute("set machine model auto");
        CHECK(s.definition().model == "5362");
    }
    SUBCASE("a storage size of the 5362 replays without a model")
    {
        s.execute("set machine storage 1024K");
        CHECK(has(replayOf(s), "set machine storage 1024K"));
        CHECK_FALSE(has(replayOf(s), "set machine model 5362"));
        checkReplays(s, folder.path);
    }
    SUBCASE("going back brings the Advanced/36 defaults")
    {
        s.execute("set machine storage 1024K");
        s.execute("set machine csp-type advanced36");
        CHECK(s.definition().model == "advanced36");
        CHECK(s.definition().installedStorageKb() == 8192);
        CHECK(replayOf(s) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
    }
}

TEST_CASE("save config: csp-type keeps what the operator chose")
{
    ScratchFolder folder;
    SimulatorSession s;
    s.execute("set station default");
    s.execute("set machine model 5360");
    s.execute("set machine ipl-source diskette");
    s.execute("set machine csp-type microcode");
    CHECK(s.definition().model == "5360");
    CHECK(s.definition().modelExplicit());
    CHECK(s.definition().iplSourceName == "diskette");
    checkReplays(s, folder.path);
}

TEST_CASE("save config: a panel program left out stays left out")
{
    ScratchFolder folder;
    SimulatorSession s;
    s.execute("set firmware 5362-panel none");
    CHECK(replayOf(s) == "set firmware 5362-panel none\n");
    checkReplays(s, folder.path);
}

TEST_CASE("save config: machine settings are written only when changed")
{
    SimulatorSession s;
    s.execute("set machine ipl-type attend");
    s.execute("set machine ipl-source diskette");
    s.execute("set machine task-work-area-sectors 90");
    s.execute("set machine signon-router-key 17");
    s.execute("set machine ws-interactive on");
    s.execute("set machine signon-use-router off");
    const std::string r = replayOf(s);
    CHECK(r == "set machine task-work-area-sectors 90\n"
               "set machine ipl-type attend\n"
               "set machine ipl-source diskette\n"
               "set machine signon-use-router off\n"
               "set machine signon-router-key 17\n"
               "set machine ws-interactive on\n");
    ScratchFolder folder;
    checkReplays(s, folder.path);
}

TEST_CASE("save config: the host description is compared with the model's")
{
    ScratchFolder folder;
    SUBCASE("a hosted model's own host description is its default")
    {
        SimulatorSession s;
        s.execute("set machine model 9402-436");
        CHECK(replayOf(s) == "set machine model 9402-436\n");
        checkReplays(s, folder.path);
    }
    SUBCASE("the Advanced/36 host description differs from a 9402-236's")
    {
        SimulatorSession s;
        s.execute("set machine model 9402-236");
        s.execute("set machine host-model 150");
        s.execute("set machine host-processor-feature 2270");
        const std::string r = replayOf(s);
        CHECK(has(r, "set machine host-model 150"));
        CHECK(has(r, "set machine host-processor-feature 2270"));
        CHECK(r.find("host-processor-model") == std::string::npos);
        checkReplays(s, folder.path);
    }
    SUBCASE("an unhosted model keeps the host fields it was given")
    {
        // 9402-236 installs 236/2100; the 5360 has no host and keeps them,
        // but a replay selects the 5360 straight from the defaults.
        SimulatorSession s;
        s.execute("set machine model 9402-236");
        s.execute("set machine model 5360");
        const std::string r = replayOf(s);
        CHECK(has(r, "set machine model 5360"));
        CHECK(has(r, "set machine host-model 236"));
        CHECK(has(r, "set machine host-processor-feature 2100"));
        checkReplays(s, folder.path);
    }
    SUBCASE("an explicit advanced36 is still a choice")
    {
        SimulatorSession s;
        s.execute("set machine model advanced36");
        CHECK(replayOf(s) == "set machine model advanced36\n");
        checkReplays(s, folder.path);
    }
}

TEST_CASE("save config: storage the default model does not take is chosen with a model that does")
{
    EmulatorConfig c;
    c.model = "5364";
    c.modelOrigin = ModelOrigin::IplDiskette;
    c.mainStorageKb = 256;
    const std::string r = ConfigurationRenderer::renderReplay(c);
    CHECK(r == "set machine model 5364\nset machine storage 256K\nset machine model auto\n");

    c.mainStorageKb = 0;
    CHECK(ConfigurationRenderer::renderReplay(c) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");

    SimulatorSession s;
    s.execute("set machine model 5364");
    s.execute("set machine storage 256K");
    CHECK(replayOf(s) == "set machine model 5364\nset machine storage 256K\n");

    // `auto` keeps the size; the replay chooses it with the first model that
    // takes it and goes back to detection the same way.
    s.execute("set machine model auto");
    CHECK(replayOf(s) == "set machine model 5360\nset machine storage 256K\nset machine model auto\n");
    ScratchFolder folder;
    checkReplays(s, folder.path);
}

TEST_CASE("save config: a TWX1 bus is written and read back")
{
    SimulatorSession s;
    s.execute("set terminal twx1 2 listen 127.0.0.1:47251");
    CHECK(replayOf(s) == "set terminal twx1 2 listen 127.0.0.1:47251\n");
    s.execute("set terminal twx1 2 off");
    CHECK(replayOf(s) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
}

TEST_CASE("save config: the multiplex endpoint precedes the switch")
{
    SimulatorSession s;
    s.execute("set terminal multiplex listen 127.0.0.1:47231");
    CHECK(replayOf(s) == "set terminal multiplex listen 127.0.0.1:47231\n");
    s.execute("set terminal multiplex off");
    CHECK(replayOf(s) == "set terminal multiplex listen 127.0.0.1:47231\nset terminal multiplex off\n");
}

TEST_CASE("save config: media modes only when not the default, paths always")
{
    EmulatorConfig c;
    c.volumeReadOnly = true;
    c.volumeOverlay = true;
    CHECK(ConfigurationRenderer::renderReplay(c) == "set disk0 overlay\n");
    c.volumeOverlay = false;
    c.disketteReadOnly = true;
    c.tape = std::make_unique<TapeConfig>();
    c.tape->readOnly = true;
    CHECK(ConfigurationRenderer::renderReplay(c) == "set disk0 readonly\nset diskette0 readonly\nset tape0 readonly\n");

    // A path is never a default, so attach lines stay with their mode.
    c.volumeReadOnly = false;
    c.volumePath = "/media/ssp.img";
    c.diskettePath = "/media/d.img";
    c.disketteReadOnly = false;
    c.tape->path = "/media/t.tap";
    c.tape->readOnly = false;
    const std::string r = ConfigurationRenderer::renderReplay(c);
    // Paths are written absolute, which on Windows adds the current drive
    // and native separators, so expect what the renderer's quoting makes of
    // the host's absolute form.
    auto attached = [](const char* path) {
        return ConfigurationRenderer::quoteArgument(std::filesystem::absolute(path).lexically_normal().string());
    };
    CHECK(has(r, "attach disk0 " + attached("/media/ssp.img") + " writable"));
    CHECK(has(r, "attach diskette0 " + attached("/media/d.img") + " rw"));
    CHECK(has(r, "attach tape0 " + attached("/media/t.tap") + " rw"));

    // An empty writable tape drive is no tape configuration at all.
    EmulatorConfig empty;
    empty.tape = std::make_unique<TapeConfig>();
    CHECK(ConfigurationRenderer::renderReplay(empty) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
}

TEST_CASE("save config: communications lines")
{
    ScratchFolder folder;
    SimulatorSession s;
    s.execute("set line1 none");
    s.execute("set line3 sdlc");
    CHECK(replayOf(s) == "set line1 none\nset line3 sdlc\n");
    checkReplays(s, folder.path);

    s.execute("set line1 sdlc");
    CHECK(replayOf(s) == "set line3 sdlc\n");

    // snusnu: a credential source is saved, a typed credential never is.
    s.execute("set line1 snusnu on");
    s.execute("set line1 snusnu-token env:SIM36_TEST_TOKEN");
    s.execute("set line1 snusnu-partner NETA.PEER");
    CHECK(replayOf(s) == "set line3 sdlc\nset line1 snusnu on\nset line1 snusnu-token env:SIM36_TEST_TOKEN\n"
                         "set line1 snusnu-partner NETA.PEER\n");
    checkReplays(s, folder.path);
    s.execute("set line3 snusnu-token typed-secret");
    const std::string typed = replayOf(s);
    CHECK(typed.find("typed-secret") == std::string::npos);
    CHECK(has(typed, "# line3: the router credential was typed at the prompt and is not saved"));

    // A link switched off keeps its settings, and so does the replay.
    s.execute("set line1 snusnu off");
    CHECK(has(replayOf(s), "set line1 snusnu-partner NETA.PEER\nset line1 snusnu off"));
    s.execute("set line3 snusnu-token none");
    s.execute("set line3 snusnu off");
    checkReplays(s, folder.path);
}

TEST_CASE("save config: the snusnu partner is written unless it is the default")
{
    ScratchFolder folder;
    SimulatorSession s;
    const auto partner = [&] { return s.definition().findCommLine(1)->effectivePartner(); };
    const auto devices = [&] { return ConfigurationRenderer::renderDevices(s.definition()); };
    s.execute("set line1 snusnu on");
    CHECK(partner() == "SNUSNU.PING");
    CHECK(has(devices(), "    partner              SNUSNU.PING (default)"));
    CHECK(replayOf(s) == "set line1 snusnu on\n");

    s.execute("set line1 snusnu-partner NONE");
    CHECK(partner().empty());
    CHECK(has(devices(), "    partner              none (answer only)"));
    CHECK(replayOf(s) == "set line1 snusnu on\nset line1 snusnu-partner none\n");
    checkReplays(s, folder.path);

    // The default's name, given explicitly, is an explicit value.
    s.execute("set line1 snusnu-partner snusnu.ping");
    CHECK(replayOf(s) == "set line1 snusnu on\nset line1 snusnu-partner SNUSNU.PING\n");
    checkReplays(s, folder.path);

    s.execute("set line1 snusnu-partner default");
    CHECK(partner() == "SNUSNU.PING");
    CHECK(replayOf(s) == "set line1 snusnu on\n");

    // A snapshot carries no partner: the session's stays.
    s.execute("set terminal multiplex off");
    s.execute("create disk0 " + (folder.path / "disk.img").string() + " 30M --yes");
    const std::string snapshot = (folder.path / "line.ckpt").string();
    s.execute("save snapshot " + snapshot);
    for (const char* value : {"none", "NETA.PEER"}) {
        s.execute(std::string("set line1 snusnu-partner ") + value);
        s.execute("load snapshot " + snapshot);
        CHECK(s.definition().findCommLine(1)->snusnuPartner == value);
    }
}

TEST_CASE("save config: stations are written as changes to the default set")
{
    ScratchFolder folder;
    SimulatorSession s;
    s.execute("set station default");
    s.execute("set station 0.3 signon-at-ipl on");
    s.execute("set station 0.1 paper blue");
    s.execute("remove station 0.6");
    s.execute("set station 1.0 role display");
    s.execute("set station 0.2 device-code 05");
    CHECK(replayOf(s) == "set station default\n"
                         "remove station 0.6\n"
                         "set station 0.1 paper blue\n"
                         "set station 0.2 device-code 05\n"
                         "set station 0.3 signon-at-ipl on\n"
                         "set station 1.0 role display\n");
    checkReplays(s, folder.path);

    SUBCASE("the console can be removed too")
    {
        s.execute("remove station 0.0");
        CHECK(has(replayOf(s), "remove station 0.0"));
        checkReplays(s, folder.path);
    }
    SUBCASE("a printer's output and listener")
    {
        s.execute("set station 0.1 output tn5250");
        s.execute("set station 0.1 listen 127.0.0.1:47240");
        const std::string r = replayOf(s);
        CHECK(has(r, "set station 0.1 output tn5250\nset station 0.1 listen 127.0.0.1:47240"));
        checkReplays(s, folder.path);
        s.execute("set station 0.1 output file " + (folder.path / "print.out").string());
        checkReplays(s, folder.path);
    }
    SUBCASE("a display's listener turned off")
    {
        s.execute("set station 0.4 listen off");
        CHECK(has(replayOf(s), "set station 0.4 listen off"));
        checkReplays(s, folder.path);
    }
    SUBCASE("a display that was a printer keeps the printer's paper")
    {
        s.execute("set station 0.5 role printer");
        s.execute("set station 0.5 paper gray");
        s.execute("set station 0.5 role display");
        checkReplays(s, folder.path);
    }
    SUBCASE("a station set that is the default again is no difference")
    {
        s.execute("set station default");
        CHECK(replayOf(s) == std::string(ConfigurationRenderer::kAllDefaultsComment) + "\n");
    }
}

TEST_CASE("save config: set station default replaces the station set")
{
    SimulatorSession s;
    s.execute("set station 2.0 role display");
    REQUIRE(s.definition().stations.size() == 1);
    s.execute("set station default");
    CHECK(s.definition().stations == EmulatorConfig::defaultStations());
}

TEST_CASE("save config: station 0.0 can be made a printer before the IPL refuses it")
{
    // This used to treat the printer backend as the console's and crash.
    SimulatorSession s;
    s.execute("set station default");
    s.execute("set station 0.0 role printer");
    CHECK(s.definition().findStation(0, 0)->isPrinter());
    s.execute("set station 0.0 role console");
    CHECK(s.definition().findStation(0, 0)->isConsole());
}

TEST_CASE("save config: random definitions replay to the same definition")
{
    ScratchFolder folder;
    std::ofstream(folder.path / "ca.pem") << "not a certificate, only a path\n";
    const std::string ca = (folder.path / "ca.pem").string();
    const std::string file = (folder.path / "print.out").string();
    const std::string cache = (folder.path / "cache").string();

    std::mt19937 rng(20261217);
    auto pick = [&rng](const std::vector<std::string>& from) {
        return from[std::uniform_int_distribution<std::size_t>(0, from.size() - 1)(rng)];
    };
    const std::vector<std::string> stations = {"0.0", "0.1", "0.2", "0.3", "0.6", "1.0", "1.2"};
    const std::vector<std::string> commands = {
        "set machine model 9402-236", "set machine model 5360", "set machine model 5364",
        "set machine model advanced36", "set machine model auto", "set machine model 5363",
        "set machine storage 256K", "set machine storage 1024K", "set machine storage default",
        "set machine csp-type ADVANCED36", "set machine csp-type advanced36",
        "set machine csp-attachments none", "set machine csp-attachments default",
        "set machine task-work-area-sectors 61", "set machine task-work-area-sectors 60",
        "set machine host-model 150", "set machine host-model 23X", "set machine host-processor-feature 2100",
        "set machine host-processor-model 441", "set machine ipl-type attended", "set machine ipl-type unattend",
        "set machine ipl-source tape", "set machine ipl-source disk", "set machine listener-auto-signon on",
        "set machine signon-use-router off", "set machine signon-statement on", "set machine signon-request on",
        "set machine signon-router-key 14", "set machine signon-router-key 1A", "set machine ws-interactive on",
        "set terminal multiplex listen 127.0.0.1:47300", "set terminal multiplex listen 127.0.0.1:2300",
        "set disk0 overlay", "set disk0 readonly", "set disk0 writable", "set diskette0 ro", "set diskette0 rw",
        "set tape0 ro", "set tape0 rw", "set line1 none", "set line1 sdlc", "set line4 sdlc", "set line4 none",
        "set line2 snusnu on", "set line2 snusnu wss://example.invalid/router/v1/ws", "set line2 snusnu off",
        "set line1 snusnu-token env:SIM36_TEST_TOKEN", "set line1 snusnu-token none",
        "set line2 snusnu-ca-file " + ca, "set line2 snusnu-ca-file default", "set line1 snusnu-cp NETA.CPA",
        "set line1 snusnu-cp none", "set line2 snusnu-partner NETB.PEER",
        "set line2 snusnu-partner none", "set line2 snusnu-partner default", "set autoinstall cache " + cache,
        "set autoinstall cache default", "set station default",
    };
    const std::vector<std::string> properties = {
        "role display", "role printer", "role console", "role Display", "device-code 11", "device-code 05",
        "device-code PB", "listen 127.0.0.1:47310", "listen 0.0.0.0:47311", "listen off", "listen 127.0.0.1:0",
        "output console", "output tn5250", "output file " + file, "output txtout " + folder.path.string(),
        "output tray " + folder.path.string(),
        "paper blue", "paper green", "signon-at-ipl on", "signon-at-ipl off",
    };

    for (int round = 0; round < 100; round++) {
        CAPTURE(round);
        SimulatorSession s;
        s.execute("set station default");
        std::vector<std::string> applied;
        const int steps = std::uniform_int_distribution<int>(1, 25)(rng);
        for (int i = 0; i < steps; i++) {
            std::string command;
            const int kind = std::uniform_int_distribution<int>(0, 9)(rng);
            if (kind < 4) command = pick(commands);
            else if (kind < 9) command = "set station " + pick(stations) + " " + pick(properties);
            else command = "remove station " + pick(stations);
            try {
                s.execute(command);
                applied.push_back(command);
            } catch (const std::exception&) {
                // An invalid step (a printer setting on a display, say)
                // changes nothing; the definition stays reachable.
            }
        }
        std::string history;
        for (const std::string& c : applied) history += c + "\n";
        CAPTURE(history);
        checkReplays(s, folder.path);
    }
}
