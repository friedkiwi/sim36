// The monitor side of `autoinstall` and the CSP: which CSP an installation
// runs on, and what is checked before the disk is erased.  The definitions
// and media are synthetic: no IBM media.
#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Host/HostFile.h"
#include "Host/OperatorIo.h"
#include "Install/ReleaseDefinition.h"
#include "Install/Sha256.h"
#include "Monitor/SimulatorSession.h"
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
    std::string text;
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
