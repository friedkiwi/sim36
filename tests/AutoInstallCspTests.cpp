// The monitor side of `autoinstall` and the CSP: which CSP an installation
// runs on, and what is checked before the disk is erased.  The definitions
// and media are synthetic: no IBM media.
#include <doctest/doctest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Host/Sockets.h"
#include "Install/InstallEngine.h"
#include "Install/ReleaseDefinition.h"
#include "Install/Sha256.h"
#include "Machine/Machine.h"
#include "Machine/TwinaxDisplayHost.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Storage/BlankMedia.h"

using namespace sim36;
namespace fs = std::filesystem;

namespace sim36::monitor {

struct AutoInstallTestAccess {
    static AutoInstallResult install(SimulatorSession& s, const install::ReleaseDefinition& d,
                                     const AutoInstallRequest& request)
    {
        s.checkInstallable(d, request.disk, request.force);
        return s.installRelease(d, request);
    }
    static std::unique_ptr<install::InstallTarget> target(SimulatorSession& s) { return s.autoInstallTarget(); }
    static machine::Machine& machine(SimulatorSession& s) { return *s.machine_; }
};

}  // namespace sim36::monitor

namespace {

using Access = monitor::AutoInstallTestAccess;

struct Scratch {
    fs::path path;
    Scratch() : path(host::HostFile::temporaryDirectory() / ("sim36-autoinstall-csp-" + host::HostFile::randomHex(12)))
    {
        fs::create_directories(path / "cache" / "downloads");
    }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    std::string file(const std::string& name) const { return (path / name).u8string(); }
};

class QuietIo : public host::OperatorIo {
public:
    QuietIo() { use(this); }
    ~QuietIo() override { use(nullptr); }
    void write(std::string_view t) override { text += t; }
    std::optional<std::string> ask(const std::string&) override { return std::nullopt; }
    bool confirm(const std::string&) override { return false; }
    void taskAdvanced(const host::TaskProgress& p) override
    {
        if (cancelAtStep > 0 && p.step >= cancelAtStep) cancellation().cancel();
    }
    std::string text;
    int cancelAtStep = 0;
};

// The user's firmware folder, somewhere empty.
class NoSavedFirmware {
public:
    explicit NoSavedFirmware(const Scratch& dir)
    {
        const std::string home = dir.file("home");
        for (Variable& v : variables_) {
            if (const char* old = std::getenv(v.name)) {
                v.was = old;
                v.had = true;
            }
            set(v.name, home.c_str());
        }
    }
    ~NoSavedFirmware()
    {
        for (const Variable& v : variables_) set(v.name, v.had ? v.was.c_str() : nullptr);
    }
    NoSavedFirmware(const NoSavedFirmware&) = delete;
    NoSavedFirmware& operator=(const NoSavedFirmware&) = delete;

private:
    struct Variable {
        const char* name;
        std::string was = {};
        bool had = false;
    };
    static void set(const char* name, const char* value)
    {
#ifdef _WIN32
        _putenv_s(name, value == nullptr ? "" : value);
#else
        if (value == nullptr) unsetenv(name);
        else setenv(name, value, 1);
#endif
    }
#ifdef _WIN32
    Variable variables_[1] = {{"LOCALAPPDATA"}};
#else
    Variable variables_[2] = {{"HOME"}, {"XDG_DATA_HOME"}};
#endif
};

void writeFile(const fs::path& p, const std::string& bytes)
{
    std::ofstream out(p, std::ios::binary);
    out << bytes;
}

// A blank initialized diskette as an ImageDisk capture.
std::string blankCapture()
{
    std::string imd = "IMD 1.18: synthetic\r\n\x1A";
    const auto format = storage::BlankMedia::parseDisketteType("8", "256");
    const std::vector<uint8_t> zero = storage::BlankMedia::disketteCylinderZero(format);
    std::size_t at = 0;
    for (int cylinder = 0; cylinder < storage::BlankMedia::DisketteFormat::kCylinders; ++cylinder)
        for (int head = 0; head < format.heads(); ++head) {
            const int code = cylinder == 0 && head == 0 ? 0 : 1;   // 128 or 256 bytes
            for (int b : {3, cylinder, head, 26, code}) imd.push_back(static_cast<char>(b));
            for (int id = 1; id <= 26; ++id) imd.push_back(static_cast<char>(id));
            const std::size_t size = std::size_t{128} << code;
            for (int id = 1; id <= 26; ++id) {
                if (cylinder > 0) {
                    imd += std::string("\x02\x00", 2);   // every byte zero
                    continue;
                }
                imd.push_back('\x01');
                imd.append(zero.begin() + static_cast<std::ptrdiff_t>(at),
                           zero.begin() + static_cast<std::ptrdiff_t>(at + size));
                at += size;
            }
        }
    return imd;
}

// A native release of the 5362 with a diskette that holds no SSP.
install::ReleaseDefinition nativeRelease(const Scratch& dir)
{
    const std::string imd = blankCapture();
    writeFile(dir.path / "cache" / "downloads" / "T.IMD", imd);
    install::ReleaseDefinition d;
    d.id = "t1";
    d.title = "test";
    d.model = "5362";
    d.minimumDiskBytes = 60LL << 20;
    d.files = {{"T.IMD", "https://example.invalid/T.IMD", install::Sha256::hex(imd), static_cast<long long>(imd.size())}};
    d.volumes = {{"01", "T.IMD", "", ""}};
    d.iplVolume = "01";
    d.steps = {{install::StepKind::WaitScreen, "NEVER SHOWN", "", 1, ""}};
    return d;
}

// The same on the microcode CSP: its setup waits for a screen that never comes.
install::ReleaseDefinition microcodeRelease(const Scratch& dir)
{
    install::ReleaseDefinition d = nativeRelease(dir);
    d.id = "t1-csp";
    d.cspType = "microcode";
    d.diskSizes = {60LL << 20, 120LL << 20};
    d.firmware = {"5362"};
    d.volumes.push_back({"DSKT01", "T.IMD", "", ""});
    d.setup = {"DSKT01", "1000", {{install::StepKind::WaitScreen, "NEVER SHOWN", "", 1, ""}}};
    return d;
}

std::string first4(const fs::path& p)
{
    std::string s(4, '\0');
    std::ifstream(p, std::ios::binary).read(&s[0], 4);
    return s;
}

std::string errorOf(const std::function<void()>& work)
{
    try {
        work();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

// A disk holding "data" at its start.
void dataDisk(const fs::path& p, long long bytes)
{
    writeFile(p, "data");
    fs::resize_file(p, static_cast<std::uintmax_t>(bytes));
}

// A session with a console and no listeners.
struct Session {
    monitor::SimulatorSession s;
    explicit Session(const Scratch& dir)
    {
        s.execute("set terminal multiplex off");
        s.execute("set station 0.0 role console");
        s.execute("set station 0.1 role printer");
        s.execute("set autoinstall cache \"" + dir.file("cache") + "\"");
    }
};

monitor::AutoInstallRequest requestFor(const std::string& disk)
{
    monitor::AutoInstallRequest r;
    r.disk = disk;
    r.eraseDisk = r.resetMachine = r.offline = true;
    return r;
}

// A port that can be listened on now: Windows reserves ranges of them.
int freePort()
{
    std::string error;
    REQUIRE(host::Sockets::initialize(error));
    for (int attempt = 0; attempt < 50; ++attempt) {
        const int port = 20000 + static_cast<int>(std::stoul(host::HostFile::randomHex(4), nullptr, 16) % 40000);
        const host::SocketHandle s = host::Sockets::listenOn("127.0.0.1", port, error);
        if (s == host::kInvalidSocket) continue;
        host::Sockets::close(s);
        return port;
    }
    FAIL("no free port: " << error);
    return 0;
}

}  // namespace

TEST_CASE("autoinstall: a plain release on a session set to the microcode CSP installs on the native one")
{
    Scratch dir;
    QuietIo io;
    const install::ReleaseDefinition d = nativeRelease(dir);
    const fs::path disk = dir.path / "disk.img";
    dataDisk(disk, d.minimumDiskBytes);
    Session session(dir);
    monitor::SimulatorSession& s = session.s;
    s.execute("set machine csp-type microcode");
    // Every release can be planned, not only those of a 5362.
    for (const char* id : {"r2", "r4", "r5"}) CHECK(s.planAutoInstall(id, dir.file("new.img")).problem == "");

    std::string error;
    try {
        Access::install(s, d, requestFor(disk.u8string()));
    } catch (const std::exception& e) {
        error = e.what();
    }
    // It got to the native CSP's IPL, which finds no SSP on the diskette.
    INFO(error);
    CHECK(error.find("#IPLBOOT") != std::string::npos);
    CHECK(s.definition().cspType == "advanced36");
    CHECK(s.definition().model == "5362");
    CHECK(io.text.find("csp type microcode -> advanced36") != std::string::npos);
}

TEST_CASE("autoinstall on the microcode CSP: nothing changes until the media, ROS and settings are checked")
{
    Scratch dir;
    QuietIo io;
    NoSavedFirmware home(dir);
    install::ReleaseDefinition d = microcodeRelease(dir);
    const fs::path disk = dir.path / "disk.img";
    dataDisk(disk, d.diskSizes[1]);
    Session session(dir);
    monitor::SimulatorSession& s = session.s;
    const auto refused = [&] {
        monitor::AutoInstallRequest request = requestFor(disk.u8string());
        request.force = true;
        const std::string e = errorOf([&] { Access::install(s, d, request); });
        CHECK(first4(disk) == "data");
        CHECK(s.definition().cspType == "advanced36");
        CHECK(s.definition().volumePath.empty());
        return e;
    };
    // Blocked, its setup not known: --force does not help.
    const install::CspSetup setup = d.setup;
    d.setup = {};
    d.status = install::ReleaseStatus::Blocked;
    CHECK(refused() == "t1-csp has no CSP setup steps yet and cannot be installed");
    d.setup = setup;
    d.status = install::ReleaseStatus::Works;

    // Offline with no ROS anywhere.
    CHECK(refused().find("8264791.bin is not in the cache") != std::string::npos);

    // A configured ROS is the only one looked at.
    s.execute("set firmware 5362 \"" + dir.file("gone.bin") + "\"");
    CHECK(refused().find("is not there") != std::string::npos);
    s.execute("set firmware 5362 default");

    // On a TWX1 cable the console is not SIM/36's.
    const int port = freePort();
    s.execute("set terminal twx1 0 listen 127.0.0.1:" + std::to_string(port));
    CHECK(refused().find("set terminal twx1 0 off") != std::string::npos);
    s.execute("set terminal twx1 0 off");

    // The drive type comes from the size, so only the listed ones will do.
    fs::resize_file(disk, 200U << 20);
    CHECK(refused() == "disk0 is 200M; t1-csp needs 60M or 120M; create disk0 <file> 60M");
}

TEST_CASE("autoinstall on the microcode CSP: a stopped installation leaves a machine that IPLs from disk")
{
    for (const bool cancel : {false, true}) {
        Scratch dir;
        QuietIo io;
        NoSavedFirmware home(dir);
        install::ReleaseDefinition d = microcodeRelease(dir);
        d.mainStorageKb = 1024;
        // Not IBM's ROS: the CSP does not get far with it.
        writeFile(dir.path / "ros.bin", std::string(8192, '\0'));
        const fs::path disk = dir.path / "new.img";
        Session session(dir);
        monitor::SimulatorSession& s = session.s;
        s.execute("set firmware 5362 \"" + dir.file("ros.bin") + "\"");
        s.execute("set machine csp-attachments none");
        s.execute("set machine ipl-option 1234");
        if (cancel) io.cancelAtStep = 1;
        const std::string error = errorOf([&] { Access::install(s, d, requestFor(disk.u8string())); });
        INFO(error);
        CHECK(error.find("at step 1 of ") != std::string::npos);
        CHECK(io.text.find("csp type advanced36 -> microcode") != std::string::npos);
        CHECK(io.text.find("function 3 (IPL diagnostic diskette)") != std::string::npos);
        CHECK(io.text.find("option 1000") != std::string::npos);
        CHECK(fs::file_size(disk) == static_cast<std::uintmax_t>(d.diskSizes[0]));
        const configuration::EmulatorConfig& c = s.definition();
        CHECK(c.cspType == "microcode");
        CHECK(c.model == "5362");
        CHECK(c.cspAttachments == "default");
        CHECK(c.mainStorageKb == 1024);
        CHECK(io.text.find("main storage 1024K") != std::string::npos);
        s.execute("save config \"" + dir.file("saved.sim") + "\"");
        std::ifstream saved(dir.path / "saved.sim");
        const std::string text((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
        CHECK(text.find("set machine storage 1024K") != std::string::npos);
        CHECK(c.iplSourceName == "disk");
        CHECK(c.iplOption == 0);
        CHECK_FALSE(c.disketteReadOnly);
        CHECK(c.volumePath == disk.u8string());
        CHECK(c.firmwarePaths.at("5362") == fs::u8path(dir.file("ros.bin")).lexically_normal().u8string());
        if (cancel) CHECK(c.diskettePath.empty());
    }
}

TEST_CASE("autoinstall on the microcode CSP: a key's echo is no invitation, and a Load keeps the SRC readable")
{
    Scratch dir;
    QuietIo io;
    writeFile(dir.path / "ros.bin", std::string(8192, '\0'));
    Session session(dir);
    monitor::SimulatorSession& s = session.s;
    s.execute("set machine csp-type microcode");
    s.execute("set firmware 5362 \"" + dir.file("ros.bin") + "\"");
    s.execute("create disk0 \"" + dir.file("disk.img") + "\" 60M");
    const std::unique_ptr<install::InstallTarget> target = Access::target(s);
    CHECK(target->condition().src.empty());   // no machine yet
    s.execute("ipl pause");
    CHECK(target->condition().src.size() == 4);

    machine::Machine& m = Access::machine(s);
    machine::TwinaxDisplayHost& host = *m.twinaxConsoleHost();
    host.repaintAll();
    CHECK(target->inputInvited());
    target->sendKey("Enter");
    CHECK_FALSE(target->inputInvited());
    host.takeInput();
    host.repaintAll();   // the echo
    REQUIRE(m.twinaxConsole()->pendingKeys() > 0);
    CHECK_FALSE(target->inputInvited());

    for (int function : {3, 2, 1}) {
        target->panelLoad(function, function == 3 ? "1000" : "0000");
        CHECK(target->condition().src.size() == 4);
        CHECK(target->condition().constructed);
    }
    s.execute("stop");
    s.execute("reset --yes");
    s.execute("set machine csp-type advanced36");
    s.execute("set machine ipl-source disk");
    CHECK_THROWS_AS(target->panelLoad(1, "0000"), monitor::MonitorError);
}

TEST_CASE("autoinstall: the message-waiting light of the console on either CSP")
{
    using Station = processors::microcode::TwinaxDisplayStation;
    Scratch dir;
    QuietIo io;
    writeFile(dir.path / "ros.bin", std::string(8192, '\0'));
    Session session(dir);
    monitor::SimulatorSession& s = session.s;
    s.execute("create disk0 \"" + dir.file("disk.img") + "\" 60M");
    const std::unique_ptr<install::InstallTarget> target = Access::target(s);
    SUBCASE("microcode: the display station's indicator")
    {
        s.execute("set machine csp-type microcode");
        s.execute("set firmware 5362 \"" + dir.file("ros.bin") + "\"");
        s.execute("ipl pause");
        Station* console = Access::machine(s).twinaxConsole();
        REQUIRE(console != nullptr);
        CHECK_FALSE(target->messageWaiting());
        console->receive({Station::kWriteControlDataIndicators, 0x80});
        CHECK(target->messageWaiting());
        console->receive({Station::kWriteControlDataIndicators, 0x02});   // another light
        CHECK_FALSE(target->messageWaiting());
    }
    SUBCASE("advanced36: the console's own")
    {
        s.execute("ipl pause");
        machine::Machine& m = Access::machine(s);
        REQUIRE(m.twinaxConsole() == nullptr);
        CHECK_FALSE(target->messageWaiting());
        for (const auto& station : m.stations())
            if (station->backend().isConsoleAttachment()) station->backend().setMessageWaiting(true);
        CHECK(target->messageWaiting());
    }
}

TEST_CASE("autoinstall plan: a microcode release's ROS, disk size and CSP change")
{
    Scratch dir;
    NoSavedFirmware home(dir);
    Session session(dir);
    monitor::SimulatorSession& s = session.s;
    bool any = false;
    for (const install::ReleaseDefinition* release : install::workingReleases()) {
        const install::ReleaseDefinition& d = *release;
        const monitor::AutoInstallPlan plan = s.planAutoInstall(d.id, dir.file("new.img"));
        const bool csp = d.cspType == "microcode";
        any = any || csp;
        INFO(d.id);
        CHECK(plan.files.size() == d.files.size() + d.firmware.size());
        CHECK(plan.diskBytes == (csp ? d.diskSizes.front() : d.minimumDiskBytes));
        CHECK(plan.cspChange == (csp ? "csp type advanced36 -> microcode" : ""));
    }
    if (!any) MESSAGE("no release uses the microcode CSP yet");
}

TEST_CASE("autoinstall shows and installs an unproven release only with --force")
{
    Scratch dir;
    Session session(dir);
    monitor::SimulatorSession& s = session.s;
    QuietIo io;
    s.execute("autoinstall list");
    const std::string list = io.text;
    const std::vector<std::string> offered = monitor::CommandRegistry::complete({"autoinstall"}).words;
    CHECK(list.find("status") == std::string::npos);
    CHECK(list.find("blocked") == std::string::npos);
    for (const install::ReleaseDefinition& d : install::releases()) {
        CAPTURE(d.id);
        const bool works = d.status == install::ReleaseStatus::Works;
        CHECK((list.find("\n" + d.id + " ") != std::string::npos) == works);
        CHECK((std::find(offered.begin(), offered.end(), d.id) != offered.end()) == works);
        if (works) continue;
        for (const char* verb : {"", "media ", "programs ", "check "}) {
            const std::string e = errorOf([&] { s.execute("autoinstall " + std::string(verb) + d.id); });
            CHECK(e.rfind("unknown release '" + d.id + "'", 0) == 0);
            CHECK(e.find(d.id, d.id.size() + 18) == std::string::npos);
        }
        CHECK(errorOf([&] { s.execute("autoinstall media " + d.id + " --force"); }).empty());
    }
    const std::string e = errorOf([&] { s.execute("autoinstall nothing"); });
    CHECK(e.rfind("unknown release 'nothing'", 0) == 0);
}
