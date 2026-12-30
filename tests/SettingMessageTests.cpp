// What the command line says about a setting it refuses.  The rules behind
// these messages are shared with the configuration draft
// (Configuration/ConfigCheck.h); the words here are the command's own.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/ConfigError.h"
#include "Configuration/EmulatorConfig.h"
#include "Host/PrinterPdf.h"
#include "Monitor/SimulatorSession.h"
#include "TempPath.h"

using namespace sim36::configuration;
using sim36::monitor::MonitorError;
using sim36::monitor::SimulatorSession;

namespace {

struct Refusal {
    std::vector<std::string> before;
    std::string command;
    std::string message;
};

std::string refusalOf(SimulatorSession& s, const std::string& command)
{
    try {
        s.execute(command);
    } catch (const MonitorError& e) {
        return e.what();
    }
    return "(accepted)";
}

const std::string kStationId = "station needs port.address, with port 0-7 and address 0-6";
const std::string kSnaParts = ", each part 1-8 characters A-Z 0-9 @ # $";

std::string validateMessage(EmulatorConfig c)
{
    try {
        c.validate("t");
    } catch (const ConfigError& e) {
        return e.what();
    }
    return "(valid)";
}

EmulatorConfig validConfig()
{
    EmulatorConfig c;
    c.volumePath = "x.img";
    c.applyDefaultStationsIfNoneDeclared();
    return c;
}

}  // namespace

TEST_CASE("settings: every refused value keeps its message")
{
    const std::vector<Refusal> refusals = {
        {{}, "set machine model 5361",
         "unknown model '5361'; known models are advanced36, 9402-236, 9402-436, 5360, 5360-s3, 5362, 5363, 5364, or auto"},
        {{"set machine model 5364"}, "set machine storage 512K",
         "model 5364 does not take 512K of main storage; it takes 256K or 1024K"},
        {{"set machine model 5363"}, "set machine storage 9000K",
         "model 5363 does not take 9000K of main storage; it takes any multiple of 2K from 128K to 8192K"},
        {{"set machine model 5364"}, "set machine storage 0K",
         "model 5364 does not take 0K of main storage; it takes 256K or 1024K"},
        {{}, "set machine storage lots", "main storage is a size in K, such as 1024K, or 'default'"},
        {{}, "set machine csp-type z80", "unknown CSP type 'z80'"},
        {{}, "set machine csp-attachments c0", "csp-attachments must be default, slca-e or none, not 'c0'"},
        {{}, "set machine ipl-type maybe", "IPL type must be attend/attended or unattend/unattended"},
        {{}, "set machine ipl-source tape-04", "IPL source must be 'disk', 'diskette', or 'tape'"},
        {{}, "set machine ipl-option 10000", "IPL option is four hex digits, 0000 to FFFF"},
        {{}, "set machine ipl-option xyz", "'xyz' is not a hexadecimal number"},
        {{}, "set machine ws-interactive maybe", "boolean value is on or off"},
        {{}, "set machine speed 9", "unknown machine property 'speed'"},
        {{}, "set disk0 fast", "device mode is readonly or writable (disk0 also accepts overlay)"},
        {{}, "set station 8.0 role display", kStationId},
        {{}, "set station 0.7 role display", kStationId},
        {{}, "set station 01 role display", kStationId},
        {{}, "set station 0.2 role plotter", "station role is console, display, or printer"},
        {{}, "set station 0.2 listen 127.0.0.1", "listen needs host:port or off"},
        {{}, "set station 0.2 listen :2302", "listen needs host:port or off"},
        {{}, "set station 0.2 listen 127.0.0.1:70000", "listen needs host:port or off"},
        {{}, "set station 0.2 listen 127.0.0.1:-1", "listen needs host:port or off"},
        {{"set station 0.2 role printer", "set station 0.2 output console"}, "set station 0.2 listen 127.0.0.1:2399",
         "printer 0.2 uses console output; set its output to tn5250 before assigning a listener"},
        {{}, "set station 0.2 output console", "station 0.2 is not a printer"},
        {{"set station 0.2 role printer"}, "set station 0.2 output lpt1",
         "printer output is tn5250, console, file <path>, txtout <folder>, pdfout <folder>, or tray <folder>"},
        {{"set station 0.2 role printer"}, "set station 0.2 output txtout",
         "set station <port.address> output <file|txtout|pdfout|tray> <path>"},
        {{}, "set station 0.2 paper blue", "station 0.2 is not a printer"},
        {{"set station 0.2 role printer"}, "set station 0.2 paper purple",
         "printer paper is green, blue, gray, orange, or white"},
        {{}, "set station 0.2 colour red",
         "station property is role, device-code, access, listen, output, paper, or signon-at-ipl"},
        {{}, "set terminal multiplex listen 127.0.0.1:0", "set terminal multiplex listen needs host:port"},
        {{}, "set terminal multiplex listen 2300", "set terminal multiplex listen needs host:port"},
        {{}, "set terminal twx1 8 off", "twx1: bus must be 0-7"},
        {{}, "set terminal twx1 0 listen 127.0.0.1:0", "twx1: listen needs host:port"},
        {{}, "set terminal twx1 0 listen 127.0.0.1:65536", "twx1: listen needs host:port"},
        {{}, "set line1 bsc", "line protocol must be 'sdlc', or 'none' to remove the line"},
        {{}, "set line1 snusnu http://x", "line1: the URL must start with wss://, or ws:// to a loopback address"},
        {{}, "set line1 snusnu wss://u:p@x/", "line1: the URL must not carry a user name or password"},
        {{}, "set line1 snusnu ws://example.org/",
         "line1: an unencrypted URL is allowed only to a loopback address; use wss://"},
        {{}, "set line2 snusnu-token env:", "line2: snusnu-token env: needs a variable name"},
        {{}, "set line2 snusnu-token file:", "line2: snusnu-token file: needs a path"},
        {{}, "set line2 snusnu-ca-file /nonexistent/ca.pem", "line2: CA file /nonexistent/ca.pem not found"},
        {{}, "set line2 snusnu-cp TOO.MANY.PARTS", "line2: snusnu-cp needs NETID.NAME or NAME" + kSnaParts},
        {{}, "set line2 snusnu-partner NAME", "line2: snusnu-partner needs NETID.NAME" + kSnaParts},
        {{}, "set firmware 5361 x.bin",
         "no firmware file is known for '5361'; the known ones are 5362, 5362-panel, 5363, 5364"},
        {{}, "set firmware 5362 none", "the 5362 ROS is required; 'none' is only for an optional file"},
    };
    for (const Refusal& r : refusals) {
        SimulatorSession s;
        for (const std::string& command : r.before) s.execute(command);
        CAPTURE(r.command);
#ifdef _WIN32
        if (r.command.find("ca-file") != std::string::npos) continue;   // the path is made absolute
#endif
        CHECK(refusalOf(s, r.command) == r.message);
    }
}

TEST_CASE("settings: pdfout names where it looked for its font")
{
    std::string searched;
    if (!sim36::host::findPrinterFont(searched).empty()) return;
    SimulatorSession s;
    s.execute("set station 0.2 role printer");
    CHECK(refusalOf(s, "set station 0.2 output pdfout out") ==
          "pdfout needs fonts/IBMPlexMono-Regular.ttf, not found (looked in " + searched + ")");
}

TEST_CASE("validate: every problem keeps its message, and the first one is reported")
{
    CHECK(validateMessage(validConfig()) == "(valid)");
    CHECK(validateMessage(EmulatorConfig()) == "t: [machine] volume is required");

    EmulatorConfig c = validConfig();
    c.model = "5362";
    c.mainStorageKb = 7168;
    CHECK(validateMessage(c) ==
          "t: model 5362 does not take 7168K of main storage; it takes 128K, 256K, 384K, 512K, 768K, 1024K or 2048K");
    c = validConfig();
    c.cspType = "microcode";
    CHECK(validateMessage(c) == "t: CSP type microcode does not support machine model advanced36");
    c.stations.clear();   // the CSP comes before the stations
    CHECK(validateMessage(c) == "t: CSP type microcode does not support machine model advanced36");
    c = validConfig();
    c.iplType = "maybe";
    CHECK(validateMessage(c) == "t: IPL type must be attend/attended or unattend/unattended");
    c = validConfig();
    c.stations.erase(c.stations.begin());
    CHECK(validateMessage(c) == "t: a console is required at station 0.0");
    c = validConfig();
    c.stations[0].role = "printer";
    CHECK(validateMessage(c) == "t: station 0.0 cannot be a printer; it is the system console");
    c = validConfig();
    c.stations[1].deviceCode = "PD";
    c.stations[1].deviceCodeGiven = true;
    CHECK(validateMessage(c) == "t: station 0.1: a printer's device_code must be PB, not PD");
    // A later station's device code is checked before any station's output.
    c.stations[1].deviceCode = "PB";
    c.stations[1].printerOutput = "lpt1";
    CHECK(validateMessage(c) ==
          "t: station 0.1 printer output must be tn5250, console, file, txtout, pdfout, or tray");
    c.stations[2].role = "printer";
    c.stations[2].deviceCode = "11";
    c.stations[2].deviceCodeGiven = true;
    CHECK(validateMessage(c) == "t: station 0.2: a printer's device_code must be PB, not 11");
    c = validConfig();
    c.stations[2].printerOutput = "console";
    CHECK(validateMessage(c) == "t: station 0.2 is not a printer but has printer output configured");
    c = validConfig();
    c.stations[1].printerOutput = "txtout";
    CHECK(validateMessage(c) == "t: station 0.1 txtout output needs a path");
    c.stations[1].printerOutput = "console";
    c.stations[1].printerOutputPath = "x";
    CHECK(validateMessage(c) == "t: station 0.1 has an output path but does not use a file output");
    c.stations[1].printerOutputPath.clear();
    c.stations[1].listenPort = 2301;
    CHECK(validateMessage(c) == "t: station 0.1 cannot have both a local printer output and a TN5250 listener");
    c = validConfig();
    c.stations[2].printerPaper = "purple";
    CHECK(validateMessage(c) == "t: station 0.2 printer paper must be green, blue, gray, orange, or white");
    c = validConfig();
    c.stations[2].deviceCode = "PB";
    CHECK(validateMessage(c) == "t: station 0.2 is a display but device_code PB is a printer code");
    c.stations[2].deviceCode = "ZZ";
    CHECK(validateMessage(c).rfind("t: station 0.2: SSP does not know device_code ZZ; display codes: 01 00 10", 0) == 0);
    c = validConfig();
    c.stations.push_back(c.stations[3]);
    CHECK(validateMessage(c) == "t: duplicate station 0.3");
    c = validConfig();
    c.stations[3].listenPort = c.stations[2].listenPort;
    CHECK(validateMessage(c) == "t: two stations share TCP port 2302");
}
