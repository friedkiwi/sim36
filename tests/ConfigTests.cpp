#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include "Configuration/ConfigError.h"
#include "Configuration/EmulatorConfig.h"
#include "Configuration/IplSourceTable.h"
#include "Host/StationBackend.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"
#include "Monitor/Tracer.h"
#include "Storage/DiskBackend.h"
#include "TempPath.h"

using namespace sim36::configuration;
using sim36::monitor::ConfigurationRenderer;

namespace {

struct EmptyVolume {
    std::filesystem::path path;

    EmptyVolume()
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-media-default-" +
                sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> image(9000 * sim36::storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(image.data()),
                  static_cast<std::streamsize>(image.size()));
    }

    EmptyVolume(const EmptyVolume&) = delete;
    EmptyVolume& operator=(const EmptyVolume&) = delete;
    ~EmptyVolume() { std::filesystem::remove(path); }
};

}  // namespace

TEST_CASE("config: the default definition validates once a volume and console exist")
{
    EmulatorConfig c;
    CHECK_FALSE(c.volumeReadOnly);
    CHECK_FALSE(c.disketteReadOnly);
    CHECK_THROWS_AS(c.validate("t"), ConfigError);
    c.volumePath = "x.img";
    CHECK_THROWS_AS(c.validate("t"), ConfigError);   // no console
    c.applyDefaultStationsIfNoneDeclared();
    REQUIRE(c.stations.size() == 7);
    CHECK(c.stations[1].isPrinter());
    CHECK(c.stations[1].deviceCode == "PB");
    CHECK(c.stations[1].printerOutput == "console");
    CHECK(c.stations[1].listenPort == 0);
    CHECK(c.stations[6].listenPort == 2306);
    CHECK_NOTHROW(c.validate("t"));
    CHECK(c.maxMainStorageKb() == 8192);
}

TEST_CASE("media attach without a mode resets fixed disk and diskette to writable")
{
    EmptyVolume volume;
    sim36::monitor::SimulatorSession session;
    const std::string quotedPath = ConfigurationRenderer::quoteArgument(volume.path.string());

    session.execute("attach disk0 " + quotedPath + " ro");
    CHECK(session.definition().volumeReadOnly);
    session.execute("attach disk0 " + quotedPath);
    CHECK_FALSE(session.definition().volumeReadOnly);
    CHECK_FALSE(session.definition().volumeOverlay);
    session.execute("attach disk0 " + quotedPath + " overlay");
    CHECK(session.definition().volumeOverlay);
    session.execute("attach disk0 " + quotedPath);
    CHECK_FALSE(session.definition().volumeReadOnly);
    CHECK_FALSE(session.definition().volumeOverlay);

    session.execute("attach diskette0 " + quotedPath + " ro");
    CHECK(session.definition().disketteReadOnly);
    session.execute("attach diskette0 " + quotedPath);
    CHECK_FALSE(session.definition().disketteReadOnly);
}

TEST_CASE("config: machine identity is independent of the CSP implementation")
{
    EmulatorConfig c;
    c.volumePath = "x.img";
    c.applyDefaultStationsIfNoneDeclared();

    // The Advanced/36's own identity: the A/36 host's constant system-entry template.
    CHECK(c.systemCustomize1() == 0x89);

    c.model = "5363";
    c.cspType = "advanced36";
    CHECK(c.systemCustomize1() == 0x8B);
    CHECK(c.cspKind() == CspKind::Virtual);
    CHECK(c.maxMainStorageKb() == 8192);
    CHECK_NOTHROW(c.validate("t"));

    c.model = "5364";
    CHECK(c.systemCustomize1() == 0x8D);
    CHECK(c.maxMainStorageKb() == 1024);
    CHECK_NOTHROW(c.validate("t"));

    // The virtual CSP presents every machine type.
    c.model = "5360-s3";
    CHECK(c.systemCustomize1() == 0x8C);
    CHECK_NOTHROW(c.validate("t"));
}

TEST_CASE("config: every machine model carries a complete, distinct identity")
{
    struct Expect { const char* name; uint8_t identity; bool hosted; };
    const Expect expected[] = {
        {"advanced36", 0x89, true}, {"9402-236", 0x89, true}, {"9402-436", 0x89, true},
        {"5360", 0x8E, false},      {"5360-s3", 0x8C, false}, {"5362", 0x8F, false},
        {"5363", 0x8B, false},      {"5364", 0x8D, false},
    };
    REQUIRE(ModelTable::all().size() == sizeof expected / sizeof expected[0]);
    for (const Expect& e : expected) {
        CAPTURE(e.name);
        const std::string name = e.name;
        const MachineModel& m = ModelTable::get(name);
        CHECK(m.systemIdentity == e.identity);
        CHECK(m.hostedM36 == e.hosted);
        CHECK(m.maxStorageKb > 0);
        CHECK(std::string(m.machineType).size() > 0);
        CHECK(std::string(m.microcodeVolumes).size() > 0);
        CHECK(std::string(m.diskette).size() > 0);
        if (e.hosted) CHECK(std::string(m.hostModel).size() == 3);
        CHECK(CspTypeTable::supportsModel("advanced36", e.name));
    }
    // Names users already have in configurations keep working.
    CHECK(ModelTable::canonicalName("5360-S1") == "5360");
    CHECK(ModelTable::canonicalName("5360-d") == "5360");
    CHECK(ModelTable::canonicalName("436") == "9402-436");
    CHECK_FALSE(ModelTable::isKnown("5361"));
    CHECK_THROWS_AS(ModelTable::get("5361"), ConfigError);
    // The SSP microcode-volume select maps these to the media held.
    CHECK(std::string(ModelTable::get("5362").microcodeVolumes).find("DSKT02") != std::string::npos);
    CHECK(std::string(ModelTable::get("5364").microcodeVolumes).find("DSKT12") != std::string::npos);

    // The attachment selectors the control storage IPL marks at 0E00, never
    // for an Advanced/36: SSP 7.5 loads #SVQLK where that map would go.
    CHECK(ModelTable::get("advanced36").microcodeSelectors.empty());
    CHECK(ModelTable::get("9402-436").microcodeSelectors.empty());
    CHECK(ModelTable::get("5360").microcodeSelectors == std::vector<uint8_t>{0x0F, 0x41, 0x51});
    CHECK(ModelTable::get("5360-s3").microcodeSelectors == std::vector<uint8_t>{0x0F, 0x41, 0x51});
    CHECK(ModelTable::get("5362").microcodeSelectors == std::vector<uint8_t>{0x0F, 0x42});
    CHECK(ModelTable::get("5363").microcodeSelectors == std::vector<uint8_t>{0x0F, 0x44});
    CHECK(ModelTable::get("5364").microcodeSelectors == std::vector<uint8_t>{0x0F, 0x44});
}

TEST_CASE("config: every System/36 model answers the MLCA form of SVC 44; an Advanced/36 does not")
{
    // 5363/5364 SSP 5.1 has the same #SDIT/#SDLC as R5.1, so the same IOBs.
    for (const char* name : {"5360", "5360-s1", "5360-s3", "5362", "5363", "5364"}) {
        CAPTURE(name);
        CHECK(ModelTable::hasMlca(name));
    }
    for (const char* name : {"advanced36", "9402-236", "436", "5361"}) {
        CAPTURE(name);
        CHECK_FALSE(ModelTable::hasMlca(name));
    }
}

TEST_CASE("config: set machine model selects the identity and its host defaults")
{
    sim36::monitor::SimulatorSession session;
    session.execute("set machine model 9402-436");
    CHECK(session.definition().model == "9402-436");
    CHECK(session.definition().hostModel == "436");
    CHECK(session.definition().hostProcessorFeature == 0x2102);

    // An explicit host setting after the model wins, and the replay keeps it.
    session.execute("set machine host-processor-feature 2106");
    CHECK(session.definition().hostProcessorFeature == 0x2106);

    session.execute("set machine model 5362");
    CHECK(session.definition().model == "5362");
    CHECK(session.definition().systemCustomize1() == 0x8F);
    CHECK_FALSE(session.definition().machineModel().hostedM36);

    session.execute("set machine model 5360-s1");   // an alias
    CHECK(session.definition().model == "5360");
    CHECK_THROWS(session.execute("set machine model 5361"));
    CHECK(session.definition().model == "5360");
}

TEST_CASE("config: the machine model round-trips through save config")
{
    sim36::monitor::SimulatorSession first;
    first.execute("set machine model 9402-236");
    first.execute("set machine host-model 23X");
    const std::string replay = ConfigurationRenderer::renderReplay(first.definition());
    CHECK(replay.find("set machine model 9402-236\n") != std::string::npos);

    sim36::monitor::SimulatorSession second;
    std::size_t at = 0;
    while (at < replay.size()) {
        std::size_t nl = replay.find('\n', at);
        std::string cmd = replay.substr(at, nl - at);
        at = nl + 1;
        if (cmd.rfind("set machine", 0) == 0) second.execute(cmd);
    }
    CHECK(second.definition().model == "9402-236");
    CHECK(second.definition().hostModel == "23X");
    CHECK(second.definition().hostProcessorFeature == 0x2100);
    CHECK(ConfigurationRenderer::renderReplay(second.definition()).find("set machine model 9402-236\n") !=
          std::string::npos);
}

TEST_CASE("config: show machine describes the selected model and lists the others")
{
    EmulatorConfig c;
    c.model = "5362";
    const std::string text = ConfigurationRenderer::renderMachine(c);
    CHECK(text.find("machine model 5362: IBM 5362 System Unit\n") != std::string::npos);
    CHECK(text.find("  system identity        8F ") != std::string::npos);
    CHECK(text.find("  hosted M36             no (08E0 bit 80 clear)\n") != std::string::npos);
    CHECK(text.find("  microcode volumes      DSKT01, DSKT02, DSKT03\n") != std::string::npos);
    CHECK(text.find("  9402-436   89  ") != std::string::npos);
    CHECK(text.find("  5360       8E  IBM 5360 System Unit (also 5360-s1, 5360-s2, 5360-d)\n") !=
          std::string::npos);

    c.model = "advanced36";
    const std::string a36 = ConfigurationRenderer::renderMachine(c);
    CHECK(a36.find("  host processor         model 150, feature 2270, 440") != std::string::npos);
}

TEST_CASE("config: each model offers the main storage sizes it was sold with")
{
    // SA21-9436-5 Figure 1-1; the Advanced/36 presents the 8192K its host's IPL code sets.  The
    // 5363's sizes are unknown (no source found).
    struct Expect { const char* name; int max; int smallest; std::size_t count; };
    const Expect expected[] = {
        {"advanced36", 8192, 8192, 1}, {"9402-236", 8192, 8192, 1}, {"9402-436", 8192, 8192, 1},
        {"5360", 7168, 128, 12},       {"5360-s3", 7168, 128, 12},  {"5362", 2048, 128, 7},
        {"5364", 1024, 256, 2},
    };
    for (const Expect& e : expected) {
        CAPTURE(e.name);
        const std::string name = e.name;
        const std::vector<int>& sizes = ModelTable::storageSizesKb(name);
        REQUIRE(sizes.size() == e.count);
        CHECK(sizes.front() == e.smallest);
        CHECK(sizes.back() == e.max);
        CHECK(ModelTable::maxStorageKb(name) == e.max);
        for (std::size_t i = 1; i < sizes.size(); i++) CHECK(sizes[i - 1] < sizes[i]);
    }
    CHECK(ModelTable::isStorageSize("5364", 256));
    CHECK_FALSE(ModelTable::isStorageSize("5364", 512));
    CHECK(ModelTable::storageSizesText("5364") == "256K or 1024K");

    // The 5363: unknown, so its pre-existing 8192K and any 2K-page multiple
    // from the smallest System/36 storage up to that.
    CHECK_FALSE(ModelTable::storageSizesKnown("5363"));
    CHECK(ModelTable::storageSizesKb("5363").empty());
    CHECK(ModelTable::maxStorageKb("5363") == 8192);
    CHECK(ModelTable::isStorageSize("5363", 128));
    CHECK(ModelTable::isStorageSize("5363", 1538));
    CHECK(ModelTable::isStorageSize("5363", 8192));
    CHECK_FALSE(ModelTable::isStorageSize("5363", 1537));
    CHECK_FALSE(ModelTable::isStorageSize("5363", 126));
    CHECK_FALSE(ModelTable::isStorageSize("5363", 8194));
    CHECK(ModelTable::storageSizesText("5363") == "any multiple of 2K from 128K to 8192K");
}

TEST_CASE("config: set machine storage takes a size the model was sold with")
{
    sim36::monitor::SimulatorSession session;
    CHECK(session.definition().installedStorageKb() == 8192);
    CHECK_THROWS(session.execute("set machine memory 512K"));
    CHECK_THROWS_WITH(session.execute("set machine storage 512K"),
                      "model advanced36 does not take 512K of main storage; it takes 8192K");

    session.execute("set machine model 5364");
    CHECK(session.definition().installedStorageKb() == 1024);
    CHECK_THROWS_WITH(session.execute("set machine storage 2048K"),
                      "model 5364 does not take 2048K of main storage; it takes 256K or 1024K");
    CHECK_THROWS_WITH(session.execute("set machine storage lots"),
                      "main storage is a size in K, such as 1024K, or 'default'");
    session.execute("set machine storage 256K");
    CHECK(session.definition().installedStorageKb() == 256);
    CHECK(ConfigurationRenderer::renderReplay(session.definition()).find("set machine storage 256K\n") !=
          std::string::npos);

    // 256K is a 5360 size too, so a model change keeps it; a 5362 was never
    // sold with 7168K, so that change drops back to the model's largest.
    session.execute("set machine model 5360");
    CHECK(session.definition().installedStorageKb() == 256);
    session.execute("set machine storage 7168K");
    session.execute("set machine model 5362");
    CHECK(session.definition().mainStorageKb == 0);
    CHECK(session.definition().installedStorageKb() == 2048);
    CHECK(ConfigurationRenderer::renderReplay(session.definition()).find("set machine storage") ==
          std::string::npos);

    session.execute("set machine storage 1024");
    CHECK(session.definition().installedStorageKb() == 1024);

    // The 5363's sizes are unknown: any 2K-page multiple up to 8192K.
    session.execute("set machine model 5363");
    CHECK(session.definition().installedStorageKb() == 1024);
    session.execute("set machine storage 1538K");
    CHECK(session.definition().installedStorageKb() == 1538);
    CHECK_THROWS_WITH(session.execute("set machine storage 9000K"),
                      doctest::Contains("it takes any multiple of 2K from 128K to 8192K"));
    session.execute("set machine storage default");
    CHECK(session.definition().installedStorageKb() == 8192);
    session.execute("set machine storage default");
    CHECK(session.definition().mainStorageKb == 0);
}

TEST_CASE("config: a stored size the model lacks is refused at validation")
{
    EmulatorConfig c;
    c.volumePath = "x.img";
    c.applyDefaultStationsIfNoneDeclared();
    c.model = "5362";
    c.mainStorageKb = 7168;
    CHECK_THROWS_WITH_AS(c.validate("t"), doctest::Contains("model 5362 does not take 7168K"), ConfigError);
    c.mainStorageKb = 768;
    CHECK_NOTHROW(c.validate("t"));
    CHECK(c.installedStorageKb() == 768);
}

TEST_CASE("config: IPL source selects both phase 1 and its reload medium")
{
    sim36::monitor::SimulatorSession session;
    session.execute("set machine ipl-source tape");
    session.execute("set machine ipl-type attended");
    CHECK(session.definition().loadsFromTape());
    CHECK_FALSE(session.definition().loadsFromDiskette());
    CHECK(session.definition().iplRequestsReload());
    CHECK(session.definition().iplSource() == 0x88);
    CHECK_THROWS_WITH(session.execute("set machine load-source disk"),
                      "'set machine load-source' has been removed; use 'set machine ipl-source disk|diskette|tape'");
    CHECK_THROWS(session.execute("set machine ipl-source tape-04"));
}

TEST_CASE("config: the panel's IPL option is four hex digits, 0000 by default")
{
    sim36::monitor::SimulatorSession session;
    CHECK(session.definition().iplOption == 0x0000);
    session.execute("set machine ipl-option 1000");
    CHECK(session.definition().iplOption == 0x1000);
    CHECK_THROWS(session.execute("set machine ipl-option 10000"));
    CHECK(session.definition().iplOption == 0x1000);
    // The machine is built from a copy of the definition.
    sim36::configuration::EmulatorConfig copy;
    copy = session.definition();
    CHECK(copy.iplOption == 0x1000);
}

TEST_CASE("config: obsolete load_source aliases IPL source and cannot conflict")
{
    namespace fs = std::filesystem;
    int marker = 0;
    const fs::path path = fs::temp_directory_path() /
        ("sim36-ipl-source-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&marker)) + ".conf");
    auto write = [&](const std::string& sources) {
        std::ofstream out(path);
        out << "[machine]\nvolume = x.img\n" << sources
            << "[station 0.0]\nrole = console\ndevice_code = 11\n";
    };

    write("load_source = tape\n");
    EmulatorConfig legacy = EmulatorConfig::load(path.string());
    CHECK(legacy.iplSourceName == "tape");
    CHECK(legacy.loadsFromTape());

    write("ipl_source = diskette\nload_source = tape\n");
    CHECK_THROWS_WITH_AS(EmulatorConfig::load(path.string()),
                         doctest::Contains("conflicts with ipl_source"), ConfigError);
    fs::remove(path);
}

namespace {

// A legacy INI definition in a temporary file, removed on scope exit.
struct IniFile {
    std::filesystem::path path;
    explicit IniFile(const void* tag)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-ini-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(tag)) + ".conf");
    }
    IniFile(const IniFile&) = delete;
    IniFile& operator=(const IniFile&) = delete;
    ~IniFile() { std::filesystem::remove(path); }
    // A valid machine with `machine` added to [machine] and `extra` appended.
    EmulatorConfig load(const std::string& machine, const std::string& extra = "")
    {
        {
            std::ofstream out(path);
            out << "[machine]\nvolume = x.img\n" << machine
                << "[station 0.0]\nrole = console\ndevice_code = 11\n" << extra;
        }
        return EmulatorConfig::load(path.string());
    }
};

}  // namespace

TEST_CASE("config ini: a model installs its host defaults unless host keys are given")
{
    int tag = 0;
    IniFile ini(&tag);
    EmulatorConfig a = ini.load("model = 436\n", "");
    CHECK(a.model == "9402-436");
    CHECK(a.hostModel == "436");
    CHECK(a.hostProcessorFeature == 0x2102);

    EmulatorConfig b = ini.load("host_model = 999\nmodel = 9402-436\n", "");
    CHECK(b.hostModel == "999");

    EmulatorConfig c = ini.load("model = 5364\n", "");
    CHECK(c.systemCustomize1() == 0x8D);
}

TEST_CASE("config ini: ports are range-checked instead of narrowing at the socket")
{
    int tag = 0;
    IniFile ini(&tag);
    EmulatorConfig ok = ini.load("station_multiplex_listen = 127.0.0.1:2300\n",
                                 "[station 0.2]\nrole = display\nlisten = 127.0.0.1:65535\n");
    CHECK(ok.multiplexPort == 2300);
    CHECK(ok.findStation(0, 2)->listenPort == 65535);

    CHECK_THROWS_WITH_AS(ini.load("station_multiplex_listen = 127.0.0.1:70000\n"),
        doctest::Contains("station_multiplex_listen port = '70000' is not a decimal number from 1 to 65535"),
        ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 0.2]\nrole = display\nlisten = 127.0.0.1:0\n"),
        doctest::Contains("listen port = '0' is not a decimal number from 1 to 65535"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 0.2]\nrole = display\nlisten = 127.0.0.1:-1\n"),
        doctest::Contains("listen port = '-1'"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 0.2]\nrole = display\nlisten = 127.0.0.1:23x\n"),
        doctest::Contains("listen port = '23x'"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 0.2]\nrole = display\nlisten = 2302\n"),
        doctest::Contains("listen = '2302' needs host:port"), ConfigError);
}

TEST_CASE("config ini: numbers name the key and the value they refuse")
{
    int tag = 0;
    IniFile ini(&tag);
    EmulatorConfig ok = ini.load("task_work_area_sectors = 61\nhost_processor_feature = 2270\n");
    CHECK(ok.taskWorkAreaSectors == 61);
    CHECK(ok.hostProcessorFeature == 0x2270);

    CHECK_THROWS_WITH_AS(ini.load("task_work_area_sectors = lots\n"),
        doctest::Contains("task_work_area_sectors = 'lots' is not a decimal number from 0 to 65535"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("task_work_area_sectors = 65536\n"),
        doctest::Contains("task_work_area_sectors = '65536'"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("host_processor_feature = 12345\n"),
        doctest::Contains("host_processor_feature = '12345' is not a hexadecimal number from 0 to FFFF"),
        ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 0.x]\nrole = display\n"),
        doctest::Contains("[station 0.x] address = 'x' is not a decimal number"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 9.1]\nrole = display\n"),
        doctest::Contains("port must be 0-7"), ConfigError);
}

TEST_CASE("config ini: a boolean typo is refused rather than read as no")
{
    int tag = 0;
    IniFile ini(&tag);
    CHECK(ini.load("volume_readonly = yes\n").volumeReadOnly);
    CHECK(ini.load("volume_readonly = ON\n").volumeReadOnly);
    CHECK_FALSE(ini.load("volume_readonly = off\n").volumeReadOnly);
    CHECK_FALSE(ini.load("volume_readonly = 0\n").volumeReadOnly);
    CHECK_THROWS_WITH_AS(ini.load("volume_readonly = ture\n"),
        doctest::Contains("volume_readonly = 'ture' is not a boolean"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("", "[station 0.1]\nrole = display\nsignon_at_ipl = maybe\n"),
        doctest::Contains("signon_at_ipl = 'maybe' is not a boolean"), ConfigError);
}

TEST_CASE("config ini: the sign-on router key is hexadecimal and fits its 24-bit field")
{
    int tag = 0;
    IniFile ini(&tag);
    CHECK(ini.load("signon_router_key = 14\n").consoleSignOnRouterKey == 0x14);
    CHECK(ini.load("signon_router_key = 0xFFFFFF\n").consoleSignOnRouterKey == 0xFFFFFF);
    CHECK_THROWS_WITH_AS(ini.load("signon_router_key = 1000000\n"),
        doctest::Contains("signon_router_key = '1000000' is not a hexadecimal number from 0 to FFFFFF"),
        ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("signon_router_key = 14z\n"),
        doctest::Contains("signon_router_key = '14z'"), ConfigError);
    CHECK_THROWS_WITH_AS(ini.load("signon_router_key = \n"),
        doctest::Contains("signon_router_key = ''"), ConfigError);
}

TEST_CASE("monitor: malformed numbers name the value instead of a runtime message")
{
    sim36::monitor::SimulatorSession session;
    CHECK_THROWS_WITH(session.execute("set machine task-work-area lots"), "'lots' is not a decimal number");
    CHECK_THROWS_WITH(session.execute("set machine signon-router-key zz"), "'zz' is not a hexadecimal number");
    CHECK_THROWS_WITH(session.execute("set machine task-work-area 99999999999"),
                      "'99999999999' is outside the 32-bit integer range");
}

TEST_CASE("config: the printer role implies the single PB virtual printer personality")
{
    EmulatorConfig c;
    c.volumePath = "x.img";
    c.applyDefaultStationsIfNoneDeclared();
    StationConfig p;
    p.port = 1; p.address = 0; p.role = "printer";
    c.stations.push_back(p);
    CHECK_NOTHROW(c.validate("t"));
    CHECK(c.stations.back().deviceCode == "PB");
    c.stations.back().deviceCode = "11";
    c.stations.back().deviceCodeGiven = true;
    CHECK_THROWS_AS(c.validate("t"), ConfigError);   // a display's code
    c.stations.back().deviceCode = "PD";
    CHECK_THROWS_AS(c.validate("t"), ConfigError);   // an unemulated printer personality
    c.stations.back().deviceCode = "pb";             // legacy explicit PB remains accepted
    CHECK_NOTHROW(c.validate("t"));
    CHECK(c.stations.back().deviceCode == "PB");
}

TEST_CASE("config: a printer has exactly one host output attachment")
{
    sim36::monitor::SimulatorSession session;
    session.execute("set station 1.0 role printer");
    CHECK(session.definition().findStation(1, 0)->deviceCode == "PB");
    session.execute("set station 1.0 output console");
    CHECK(session.definition().findStation(1, 0)->listenPort == 0);
    CHECK_THROWS(session.execute("set station 1.0 listen 127.0.0.1:2399"));
    session.execute("set station 1.0 output tn5250");
    CHECK_NOTHROW(session.execute("set station 1.0 listen 127.0.0.1:2399"));
    session.execute("set station 1.0 output file printer.out");
    const StationConfig* p = session.definition().findStation(1, 0);
    REQUIRE(p != nullptr);
    CHECK(p->printerOutput == "file");
    CHECK(p->printerOutputPath == "printer.out");
    CHECK(p->listenPort == 0);
    session.execute("set station 1.0 output txtout printer-jobs");
    p = session.definition().findStation(1, 0);
    REQUIRE(p != nullptr);
    CHECK(p->printerOutput == "txtout");
    CHECK(p->printerOutputPath == "printer-jobs");
    session.execute("set station 1.0 output pdfout printer-pdfs");
    session.execute("set station 1.0 paper blue");
    p = session.definition().findStation(1, 0);
    REQUIRE(p != nullptr);
    CHECK(p->printerOutput == "pdfout");
    CHECK(p->printerPaper == "blue");
    CHECK_THROWS(session.execute("set station 1.0 paper purple"));
    CHECK_THROWS(session.execute("set station 1.0 output tray"));
    session.execute("set station 1.0 output tray printer-tray");
    p = session.definition().findStation(1, 0);
    REQUIRE(p != nullptr);
    CHECK(p->printerOutput == "tray");
    CHECK(p->printerOutputPath == "printer-tray");
    CHECK(p->printerPaper == "blue");
}

TEST_CASE("the display multiplexer uses only port.address station ids")
{
    sim36::monitor::SimulatorSession session;
    session.execute("set station 0.0 role console");
    session.execute("set station 0.1 role printer");
    CHECK(session.definition().findStation(0, 1)->deviceCode == "PB");
    session.execute("set station 0.1 output console");
    session.execute("set station 0.2 role display");
    std::vector<sim36::host::MultiplexStationView> stations = session.multiplexStations();
    bool sawPrinterAddress = false;
    bool sawStation02 = false;
    for (const auto& station : stations) {
        if (station.id == "0.1") sawPrinterAddress = true;
        if (station.id == "0.2") sawStation02 = true;
    }
    CHECK_FALSE(sawPrinterAddress);
    CHECK(sawStation02);
    std::string id;
    CHECK(sim36::host::StationMultiplexer::tryParseSelection("0.2", id));
    CHECK(id == "0.2");
    CHECK_FALSE(sim36::host::StationMultiplexer::tryParseSelection("W3", id));
    CHECK_FALSE(sim36::host::StationMultiplexer::tryParseSelection("0.7", id));
}

TEST_CASE("printer file output appends the guest byte stream verbatim")
{
    namespace fs = std::filesystem;
    sim36::monitor::Tracer trace;
    const fs::path path = fs::temp_directory_path() /
        ("sim36-printer-output-test-" +
         sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&trace)) + ".bin");
    fs::remove(path);
    sim36::host::PrinterBackend printer("127.0.0.1", 0, "printer test", &trace, [] {}, "file", path.string());
    const uint8_t first[] = {0xC8, 0xC5, 0xD3, 0xD3, 0xD6};
    const uint8_t second[] = {0xF1, 0xF2};
    CHECK(printer.attached());
    CHECK(printer.ready());
    CHECK(printer.sendDataStream(first, 0, 5));
    CHECK(printer.endJob());
    CHECK(printer.sendDataStream(second, 0, 2));
    CHECK(printer.endJob());
    std::vector<uint8_t> actual;
    {
        std::ifstream in(path, std::ios::binary);
        actual.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(actual == std::vector<uint8_t>{0xC8, 0xC5, 0xD3, 0xD3, 0xD6, 0xF1, 0xF2});
    fs::remove(path);
}

TEST_CASE("printer txtout creates one numbered decoded file per non-empty job")
{
    namespace fs = std::filesystem;
    sim36::monitor::Tracer trace;
    const fs::path directory = fs::temp_directory_path() /
        ("sim36-printer-txtout-test-" +
         sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&trace)));
    fs::remove_all(directory);
    fs::create_directories(directory);
    {
        std::ofstream occupied(directory / "job-000001.txt");
        occupied << "keep\n";
    }
    sim36::host::PrinterBackend printer("127.0.0.1", 0, "printer test", &trace, [] {},
                                        "txtout", directory.string());
    const uint8_t first[] = {0xC8, 0xC5};
    const uint8_t second[] = {0xD3, 0xD3, 0xD6, 0x0D, 0x0C,
                              0x34, 0xC4, 0x03, 0xF1, 0xF2, 0x0D};
    CHECK(printer.sendDataStream(first, 0, 2));
    CHECK(printer.sendDataStream(second, 0, static_cast<int>(sizeof second)));
    CHECK(printer.endJob());
    CHECK(printer.endJob());

    std::string actual;
    {
        std::ifstream in(directory / "job-000002.txt", std::ios::binary);
        actual.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(actual == "HELLO\n\f\n\n\n12\n");
    CHECK_FALSE(fs::exists(directory / "job-000003.txt"));
    CHECK_FALSE(fs::exists(directory / "job-000002.txt.part"));
    CHECK_FALSE(fs::exists(directory / "job-000002.txt.lock"));
    fs::remove_all(directory);
}

TEST_CASE("printer pdfout creates a numbered PDF with every supported paper colour")
{
    namespace fs = std::filesystem;
    sim36::monitor::Tracer trace;
    const fs::path directory = fs::temp_directory_path() /
        ("sim36-printer-pdfout-test-" +
         sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&trace)));
    fs::remove_all(directory);
    const uint8_t text[] = {0xC8, 0xC5, 0xD3, 0xD3, 0xD6, 0x0D};
    const std::vector<std::string> papers = {"green", "blue", "gray", "orange", "white"};
    for (std::size_t i = 0; i < papers.size(); ++i) {
        sim36::host::PrinterBackend printer("127.0.0.1", 0, "printer test", &trace, [] {},
                                            "pdfout", directory.string(), papers[i]);
        CHECK(printer.sendDataStream(text, 0, static_cast<int>(sizeof text)));
        CHECK(printer.endJob());
        const fs::path output = directory / ("job-00000" + std::to_string(i + 1) + ".pdf");
        std::ifstream in(output, std::ios::binary);
        std::string signature(5, '\0');
        in.read(signature.data(), static_cast<std::streamsize>(signature.size()));
        CHECK(signature == "%PDF-");
    }
    CHECK_FALSE(fs::exists(directory / "job-000005.pdf.part"));
    CHECK_FALSE(fs::exists(directory / "job-000005.pdf.lock"));
    fs::remove_all(directory);
}

TEST_CASE("printer console output interprets SVC 26 SCS controls")
{
    const uint8_t stream[] = {
        0x2B, 0xC8, 0x03, 0x40, 0x01,             // set graphic error action
        0x34, 0xC4, 0x01,                         // position to line 1
        0x2B, 0xC2, 0x02, 0x42,                   // set vertical format
        0x0D, 0x0D,                               // CRs move left; neither is a blank line
        0xC8, 0xC9,                               // HI
        0x34, 0xC8, 0x03,                         // three spaces
        0xE3, 0xC8, 0xC5, 0xD9, 0xC5, 0x0D,     // THERE, end line
        0x0C,                                     // new form
        0xC2, 0xC1, 0xC4, 0xFF, 0x0D             // BAD?, end line
    };
    CHECK(sim36::host::PrinterBackend::renderConsoleDataStream(
              stream, 0, static_cast<int>(sizeof stream)) ==
          std::vector<std::string>{"[set graphic error action: 40 01]",
                                   "[set vertical format: 42]",
                                   "HI   THERE", "[page break]", "BAD?"});
}

TEST_CASE("ipl source: disk requests no reload; attended sets bit 0x80")
{
    CHECK_FALSE(IplSourceTable::requestsReload("disk"));
    CHECK(IplSourceTable::requestsReload("tape"));
    CHECK(IplSourceTable::encode("disk", "unattend") == 0x00);
    CHECK(IplSourceTable::encode("tape", "attended") == 0x88);
    CHECK(IplSourceTable::encode("0x14", "unattend") == 0x14);
    CHECK_THROWS_AS(IplSourceTable::encode("cassette", "unattend"), ConfigError);
    std::string n;
    CHECK(IplSourceTable::tryNormalizeType("Attended", n));
    CHECK(n == "attend");
    CHECK_FALSE(IplSourceTable::tryNormalizeType("mystery", n));
}

TEST_CASE("renderer: replay quoting")
{
    CHECK(ConfigurationRenderer::quoteArgument("plain") == "plain");
    CHECK(ConfigurationRenderer::quoteArgument("") == "\"\"");
    CHECK(ConfigurationRenderer::quoteArgument("a b") == "\"a b\"");
    CHECK(ConfigurationRenderer::quoteArgument("x\\y") == "\"x\\\\y\"");
    CHECK(ConfigurationRenderer::quoteArgument("say \"hi\"") == "\"say \\\"hi\\\"\"");
}

TEST_CASE("renderer: replay is sorted by station and puts the endpoint before enable")
{
    EmulatorConfig c;
    StationConfig s2; s2.port = 0; s2.address = 2;
    StationConfig s0; s0.port = 0; s0.address = 0; s0.role = "console";
    StationConfig printer; printer.port = 0; printer.address = 1; printer.role = "printer";
    printer.deviceCode = "PB"; printer.printerOutput = "console";
    c.stations = {s2, printer, s0};
    c.multiplexPort = 2400;
    c.stationMultiplex = false;
    std::string replay = ConfigurationRenderer::renderReplay(c);
    CHECK(replay.find("set terminal multiplex listen 127.0.0.1:2400\nset terminal multiplex off\n") != std::string::npos);
    // 0.2 here has no listener, unlike the default 0.2.
    CHECK(replay.find("set terminal multiplex off") < replay.find("set station default"));
    CHECK(replay.find("remove station 0.3") < replay.find("set station 0.2 listen off"));
    CHECK(replay.find("set station 0.1") == std::string::npos);
}

TEST_CASE("renderer: human output contains only active operator-facing configuration")
{
    EmulatorConfig c;
    c.consoleSignOnUseRouter = false;
    c.consoleSignOnStatement = true;
    c.consoleSignOnRequest = true;
    c.consoleSignOnRouterKey = 0x17;
    c.wsInteractive = true;
    c.listenerAutoSignOn = true;

    StationConfig console;
    console.port = 0;
    console.address = 0;
    console.role = "console";
    console.signOnAtIpl = true;
    StationConfig printer;
    printer.port = 0;
    printer.address = 1;
    printer.role = "printer";
    printer.deviceCode = "PB";
    printer.printerOutput = "console";
    StationConfig display;
    display.port = 0;
    display.address = 2;
    display.listenPort = 2302;
    c.stations = {display, printer, console};

    const std::string human = ConfigurationRenderer::renderHuman(c, false);
    CHECK(human.find("load source") == std::string::npos);
    CHECK(human.find("csp type") == std::string::npos);
    CHECK(human.find("host model") == std::string::npos);
    CHECK(human.find("host processor") == std::string::npos);
    CHECK(human.find("session policy") == std::string::npos);
    CHECK(human.find("signon use router") == std::string::npos);
    CHECK(human.find("signon statement") == std::string::npos);
    CHECK(human.find("signon request") == std::string::npos);
    CHECK(human.find("signon router key") == std::string::npos);
    CHECK(human.find("workstation interactive") == std::string::npos);
    CHECK(human.find("  auto-signon            on\n") != std::string::npos);
    CHECK(human.find("  diskette0              (none)\n") != std::string::npos);
    CHECK(human.find("  tape0                  (none)\n") != std::string::npos);
    CHECK(human.find("signon-at-ipl") == std::string::npos);
    CHECK(human.find("output=-") == std::string::npos);
    CHECK(human.find("listen=operator") == std::string::npos);
    CHECK(human.find("listen=off") == std::string::npos);
    CHECK(human.find("  0.1 role=printer device-code=PB output=console\n") != std::string::npos);
    CHECK(human.find("listen=127.0.0.1:2302") == std::string::npos);

    c.model = "5363";
    const std::string distinctCsp = ConfigurationRenderer::renderHuman(c, false);
    CHECK(distinctCsp.find("  csp type               advanced36 (virtual)\n") != std::string::npos);

    c.stationMultiplex = false;
    const std::string listeners = ConfigurationRenderer::renderHuman(c, false);
    CHECK(listeners.find("  0.2 role=display device-code=11 listen=127.0.0.1:2302\n") !=
          std::string::npos);

    const std::string replay = ConfigurationRenderer::renderReplay(c);
    CHECK(replay.find("load-source") == std::string::npos);
    CHECK(replay.find("set machine csp-type") == std::string::npos);
    CHECK(replay.find("set machine signon-request on\n") != std::string::npos);
    CHECK(replay.find("set station 0.0 signon-at-ipl on\n") != std::string::npos);
}

TEST_CASE("trace flags: parse and render as comma-separated class names")
{
    using namespace sim36::monitor;
    CHECK(traceFlagsToString(0) == "None");
    CHECK(traceFlagsToString(parseTraceFlags("msp,svc")) == "Msp, Svc");
    CHECK(traceFlagsToString(parseTraceFlags("all,defer")) == "All, Defer");
    CHECK(traceFlagsToString(parseTraceFlags("all")) == "All");
    CHECK(parseTraceFlags("assist") == TraceAssist);
    CHECK(parseTraceFlags("assist basic") == TraceAssistBasic);
    CHECK(parseTraceFlags("assist,fortran") == TraceAssistFortran);
    CHECK(parseTraceFlags("basic") == TraceAssistBasic);
    CHECK(traceFlagsToString(TraceAssist) == "Assist");
    CHECK(traceFlagsToString(TraceAssistBasic) == "AssistBasic");
    CHECK((TraceAll & TraceDefer) == 0);
    CHECK((TraceAll & TraceAssist) == TraceAssist);
    CHECK(traceFlagsToString(TraceDisk | TraceAce) == "Disk, Ace");
    CHECK_THROWS(parseTraceFlags("bogus"));
    // Communications: each more verbose level turns on the one it details.
    CHECK(parseTraceFlags("comm") == TraceComm);
    CHECK(parseTraceFlags("svc44") == TraceComm);
    CHECK(parseTraceFlags("comm-data") == (TraceComm | TraceCommData));
    CHECK(parseTraceFlags("snusnu") == TraceSnusnu);
    CHECK(parseTraceFlags("snusnu-frames") == (TraceSnusnu | TraceSnusnuFrames));
    CHECK(traceFlagsToString(TraceComm | TraceSnusnu) == "Comm, Snusnu");
    CHECK((TraceAll & (TraceComm | TraceSnusnu | TraceSnusnuFrames | TraceCommData)) ==
          (TraceComm | TraceSnusnu | TraceSnusnuFrames | TraceCommData));
}

TEST_CASE("ordinary trace toggles are host controls but guest-owned trace forms are not")
{
    using sim36::monitor::CommandRegistry;
    CHECK(CommandRegistry::isHostControl({"trace"}));
    CHECK(CommandRegistry::isHostControl({"trace", "ws"}));
    CHECK(CommandRegistry::isHostControl({"trace", "off"}));
    CHECK_FALSE(CommandRegistry::isHostControl({"trace", "member", "MSPID"}));
    CHECK_FALSE(CommandRegistry::isHostControl({"trace", "workstation", "W1", "lifecycle", "on"}));
}

TEST_CASE("csp kind: the backing behind main storage is the kind's to say")
{
    // The virtual CSP backs 16 MB whatever is installed: the host's CSP
    // address space and translated-page store sit above main storage.
    CHECK(backingStorageBytes(CspKind::Virtual, 8 * 1024 * 1024) == 16 * 1024 * 1024);
    CHECK(backingStorageBytes(CspKind::Virtual, 256 * 1024) == 16 * 1024 * 1024);
    // A microcode CSP backs main storage exactly as installed.
    CHECK(backingStorageBytes(CspKind::Microcode, 256 * 1024) == 256 * 1024);
}
