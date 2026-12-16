// The release definitions.  See ReleaseDefinition.h for the shape and
// docs/autoinstall.md for how each one was established.
//
// Every SHA-256 and size below was computed from the file as bitsavers
// serves it (December 2026).  The volume keys, prompt texts and message
// numbers come from the releases' own installation panels, as recorded in
// the release surveys and docs/installing-ssp-5.1.md.
#include "Install/ReleaseDefinition.h"

#include <algorithm>
#include <cctype>
#include <set>

#include "Install/ZipArchive.h"

namespace sim36::install {

namespace {

constexpr long long kMegabyte = 1024LL * 1024LL;
const char* const kBits = "https://www.bitsavers.org/bits/IBM/System_36/";

MediaFile bits(const std::string& path, const std::string& sha256, long long bytes)
{
    const std::string name = path.substr(path.rfind('/') + 1);
    return MediaFile{name, kBits + path, sha256, bytes};
}

Step wait(const std::string& text, int seconds, const std::string& what = "")
{
    return Step{StepKind::WaitScreen, text, "", seconds, what};
}
Step stopped(int seconds, const std::string& what, const std::string& orWaitingAt = "")
{
    return Step{StepKind::WaitStopped, orWaitingAt, "", seconds, what};
}
Step press(const std::string& key) { return Step{StepKind::Send, key, "", 0, ""}; }
Step answer(const std::string& label, const std::string& value) { return Step{StepKind::Answer, label, value, 0, ""}; }
Step command(const std::string& text, const std::string& what)
{
    return Step{StepKind::TypeAtCursor, text, "", 0, what};
}
Step eject() { return Step{StepKind::EjectDiskette, "", "", 0, ""}; }
Step iplFromDisk() { return Step{StepKind::IplFromDisk, "", "", 0, "IPL from the fixed disk"}; }

// The attended reload's opening panels: the generation sign-on (Enter keeps
// SYSSSP and the defaults; "Load functional microcode?" is answered N
// because the virtual control storage processor loads no physical
// microcode).  From Release 2 on, SSP then holds the MESSAGES panel for one
// Enter per diagnostic about the empty system area (SYS-3908, then
// SYS-3922); Release 1 shows SYS-3908 and goes straight on to the reload.
std::vector<Step> generationStart(bool levelMessage, const std::string& microcode = "N")
{
    std::vector<Step> s = {
        wait("SSP GENERATION AND RELOAD - SIGN ON", 300, "waiting for the generation sign-on"),
        answer("functional microcode", microcode),
        press("Enter"),
    };
    if (levelMessage) {
        s.push_back(wait("SSP GENERATION AND RELOAD - MESSAGES", 300));
        s.push_back(press("Enter"));
        s.push_back(wait("SYS-3922", 300));
        s.push_back(press("Enter"));
    }
    return s;
}

std::vector<ReleaseDefinition> build()
{
    std::vector<ReleaseDefinition> all;

    // ---- Release 1 (8-inch, 5727-SS1 R1 M0, 1983)
    {
        ReleaseDefinition d;
        d.id = "r1";
        d.title = "System/36 SSP Release 1 (5727-SS1 R1 M0, 8-inch)";
        d.release = "1";
        d.modification = "0";
        d.model = "advanced36";   // R1 has no machine-identity test
        d.minimumDiskBytes = 200 * kMegabyte;
        d.stations = {{"0.1", "printer", "R1 stops the IPL with SYS-5902 when there is no system printer"}};
        d.status = ReleaseStatus::Blocked;
        d.blockedBy = "transient 18 at the first disk IPL (PR #24, fix/ssp51-install), then transient 0E request 46 "
                      "from #MSTR (PR #29 or #35)";
        // SYS-3901 "Wrong diskette--incorrect volume label" is the same for a
        // request made while the previous volume is still in the drive.
        // SYS-3904 "Wrong diskette--diskette out of sequence": while SSP
        // waits for the next volume it keeps reading the drive and repaints
        // the request with this message until the right one is inserted.
        d.files = {bits("System/S36_R01.zip", "f931fe7a6f3bb281f168404e79288ccd38351bd998f02f7f10d35af8149ff2ff", 5351854)};
        d.volumes = {
            {"1", "S36_R01.zip", "S36_R01/S36_063.IMD", ""},
            {"2", "S36_R01.zip", "S36_R01/S36_064.IMD",
             "the only surviving capture of SS1R1M0 volume 2 has 21 unreadable sectors (cylinders 1-3, head 0) "
             "inside SSPMRI; they are zero-filled, which damages some message texts but not the installation"},
            {"6", "S36_R01.zip", "S36_R01/S36_068.IMD", ""},
            {"7", "S36_R01.zip", "S36_R01/S36_069.IMD", ""},
            {"DIAG24", "S36_R01.zip", "S36_R01/S36_061.IMD", ""},
        };
        d.iplVolume = "1";
        d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3913"};
        // R1 with "Load functional microcode? N" stops at "Relocating system
        // area" and never completes, so it loads DIAG24: SSP lists the
        // modules the virtual CSP does not resolve (SYS-3913, one Enter
        // each) and ends the generation.
        // Since SVC 06's error exit ends the failing task (PR #22) the
        // machine no longer stops at the end: SSP waits at "MSIPL from disk
        // required" for the operator to press Load.
        d.responders = {{"SYS-3913", "Enter"}};
        d.steps = generationStart(false, "Y");
        d.steps.push_back(stopped(3600, "restoring the SSP volumes", "MSIPL from disk required"));
        d.steps.push_back(eject());
        d.steps.push_back(iplFromDisk());
        d.steps.push_back(wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"));
        d.steps.push_back(answer("User ID", "QSECOFR"));
        d.steps.push_back(answer("Time", "120000"));
        d.steps.push_back(press("Enter"));
        d.steps.push_back(wait("Ready for option number or command", 600, "signing on"));
        d.successCheck = {command("STATUS SESSION", "running STATUS SESSION"), press("Enter"),
                          wait("SESSION STATUS", 300)};
        d.successDescription = "MAIN menu; STATUS SESSION shows SESSION STATUS - W1";
        all.push_back(d);
    }

    // ---- Release 2 (8-inch, 5727-SS1 R2 M0, 1984)
    {
        ReleaseDefinition d;
        d.id = "r2";
        d.title = "System/36 SSP Release 2 (5727-SS1 R2 M0, 8-inch)";
        d.release = "2";
        d.modification = "0";
        d.model = "advanced36";   // R2 uses the identity only for panel defaults
        d.minimumDiskBytes = 200 * kMegabyte;
        d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
        d.status = ReleaseStatus::Blocked;
        // PR #23 (device SVC Q bit 7) is merged; with PR #24 as well R2
        // reaches the success check in about a minute and a half.
        d.blockedBy = "transient 18 at the first disk IPL (PR #24, fix/ssp51-install)";
        d.files = {bits("System/S36_R02.zip", "c9afd088ecc8428effb76aaad9255832f9d92efb81c5cdab45b9f60155214ba3", 6069959),
                   bits("System/DSKT/S36_1013.IMD", "4c5626ff4649cca35b8303e5768ef718d48f4aca9d766c1209f65b2a4cf38ef7", 989014)};
        d.volumes = {
            {"1", "S36_R02.zip", "S36_R02/S36_077.IMD", ""},
            {"2", "S36_R02.zip", "S36_R02/S36_078.IMD", ""},
            {"7", "S36_R02.zip", "S36_R02/S36_083.IMD", ""},
            {"8", "S36_R02.zip", "S36_R02/S36_084.IMD", ""},
            {"DSKT02", "S36_1013.IMD", "", ""},
        };
        d.iplVolume = "1";
        d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922", "SYS-3913"};
        // As R1: "Load functional microcode?" stays Y, the generation asks
        // for DSKT02 and lists the modules the virtual CSP leaves unresolved.
        d.responders = {{"SYS-3913", "Enter"}};
        d.steps = generationStart(true, "Y");
        d.steps.push_back(stopped(3600, "restoring the SSP volumes", "MSIPL from disk required"));
        d.steps.push_back(eject());
        d.steps.push_back(iplFromDisk());
        d.steps.push_back(wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"));
        d.steps.push_back(answer("User ID", "QSECOFR"));
        d.steps.push_back(answer("Time", "120000"));
        d.steps.push_back(press("Enter"));
        d.steps.push_back(wait("Ready for option number or command", 600, "signing on"));
        d.successCheck = {command("STATUS SESSION", "running STATUS SESSION"), press("Enter"),
                          wait("SESSION STATUS", 300)};
        d.successDescription = "MAIN menu; STATUS SESSION shows SESSION STATUS - W1";
        all.push_back(d);
    }

    // ---- Release 3 (8-inch, 5727-SS1 R3 M0, February 1985)
    {
        ReleaseDefinition d;
        d.id = "r3";
        d.title = "System/36 SSP Release 3 (5727-SS1 R3 M0, 8-inch)";
        d.release = "3";
        d.modification = "0";
        d.model = "5360";   // the 5360 identity asks for this set's DSKT24
        d.minimumDiskBytes = 200 * kMegabyte;
        d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
        d.status = ReleaseStatus::Blocked;
        // With PRs #24 and #25 merged it reaches the success check in about
        // a minute and a half.
        d.blockedBy = "transient 18 at the first disk IPL (PR #24, fix/ssp51-install), and machine model 5360 "
                      "(PR #25, fix/machine-identity)";
        d.files = {bits("System/S36_R03.zip", "11c69e5b1a228fcb86b32348738a7c5115922db917cbcd77f6e7e3e167351c1d", 24567700),
                   bits("System/R03M00_Features/S36_MCODE_DISKT24.IMD",
                        "05629ca2ad7d24e627580c7bcfb4975b5337f1440267ba78b81e016a9c0fd7ee", 1147935)};
        d.volumes = {
            {"01", "S36_R03.zip", "S36_R03/S36_031.IMD", ""},
            {"02", "S36_R03.zip", "S36_R03/S36_032.IMD", ""},
            {"03", "S36_R03.zip", "S36_R03/S36_033.IMD", ""},
            {"09", "S36_R03.zip", "S36_R03/S36_039.IMD", ""},
            {"10", "S36_R03.zip", "S36_R03/S36_040.IMD", ""},
            {"11", "S36_R03.zip", "S36_R03/S36_041.IMD", ""},
            {"DSKT24", "S36_MCODE_DISKT24.IMD", "", ""},
        };
        d.iplVolume = "01";
        d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922", "SYS-3913"};
        // As R1: "Load functional microcode?" stays Y, the generation asks
        // for DSKT02 and lists the modules the virtual CSP leaves unresolved.
        d.responders = {{"SYS-3913", "Enter"}};
        d.steps = generationStart(true, "Y");
        d.steps.push_back(stopped(3600, "restoring the SSP volumes", "MSIPL from disk required"));
        d.steps.push_back(eject());
        d.steps.push_back(iplFromDisk());
        d.steps.push_back(wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"));
        d.steps.push_back(answer("User ID", "QSECOFR"));
        d.steps.push_back(answer("Time", "120000"));
        d.steps.push_back(press("Enter"));
        d.steps.push_back(wait("Ready for option number or command", 600, "signing on"));
        d.successCheck = {command("STATUS USERS", "running STATUS USERS"), press("Enter"), wait("SYS-5590", 300)};
        d.expectedMessages.push_back("SYS-5590");
        d.successDescription = "MAIN menu; STATUS USERS answers SYS-5590 No user jobs currently active";
        all.push_back(d);
    }

    // ---- Release 4 (8-inch, 5727-SS1 R4 M0, November 1985)
    {
        ReleaseDefinition d;
        d.id = "r4";
        d.title = "System/36 SSP Release 4 (5727-SS1 R4 M0, 8-inch)";
        d.release = "4";
        d.modification = "0";
        d.model = "5362";   // this set's microcode is the 5362 DSKT01-03
        d.minimumDiskBytes = 200 * kMegabyte;
        d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
        d.status = ReleaseStatus::Blocked;
        // With PRs #24 and #25 merged it reaches the success check in about
        // a minute (microcode N avoids the C-1 microcode-load errors).
        d.blockedBy = "transient 18 at the first disk IPL (PR #24, fix/ssp51-install), and machine model 5362 "
                      "(PR #25, fix/machine-identity)";
        d.files = {bits("System/S36_R04.zip", "e1e0fceaf341c5cdadd8f6f11ab7dcc1a80fb74b2c4b0550c713487ed8e2fd14", 17793726)};
        d.volumes = {
            {"01", "S36_R04.zip", "S36_R04/S36_109.IMD", ""},
            {"02", "S36_R04.zip", "S36_R04/S36_110.IMD", ""},
            {"03", "S36_R04.zip", "S36_R04/S36_111.IMD", ""},
            {"07", "S36_R04.zip", "S36_R04/S36_115.IMD", ""},
            {"08", "S36_R04.zip", "S36_R04/S36_116.IMD", ""},
            {"09", "S36_R04.zip", "S36_R04/S36_117.IMD", ""},
            {"DSKT02", "S36_R04.zip", "S36_R04/S36_095.IMD", ""},
        };
        d.iplVolume = "01";
        d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922",
                              "SYS-3913", "SYS-5518", "SYS-5519", "SYS-5590"};
        // The sign-on keeps the volume's own date and says so: Enter goes on.
        d.responders = {{"SYS-3913", "Enter"}, {"SYS-5518", "Enter"}, {"SYS-5519", "Enter"}};
        d.steps = generationStart(true);
        d.steps.push_back(stopped(3600, "restoring the SSP volumes", "MSIPL from disk required"));
        d.steps.push_back(eject());
        d.steps.push_back(iplFromDisk());
        d.steps.push_back(wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"));
        d.steps.push_back(answer("User ID", "QSECOFR"));
        d.steps.push_back(answer("Time", "120000"));
        d.steps.push_back(press("Enter"));
        d.steps.push_back(wait("Ready for option number or command", 600, "signing on"));
        d.successCheck = {command("STATUS USERS", "running STATUS USERS"), press("Enter"), wait("SYS-5590", 300)};
        d.successDescription = "MAIN menu; STATUS USERS answers SYS-5590 No user jobs currently active";
        all.push_back(d);
    }

    // ---- Release 5.0 and 5.1 (8-inch, S36_R05.zip holds both base sets)
    const MediaFile r05 =
        bits("System/S36_R05.zip", "32ce0567d00d189019a19ada142af2ac7f82e704ee741e9c07c19c09537b7a75", 58855535);
    {
        ReleaseDefinition d;
        d.id = "r5";
        d.title = "System/36 SSP Release 5 (5727-SS1 R5 M0, 8-inch)";
        d.release = "5";
        d.modification = "0";
        // The generation (microcode N) ends with its pseudo-IPL only on the 8D
        // identity, which is 5364 here and on fix/machine-identity; under 5362
        // (8F) or that branch's advanced36 (89) it never stops.
        d.model = "5364";
        d.minimumDiskBytes = 200 * kMegabyte;
        d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
        d.iplDate = "121687";
        d.status = ReleaseStatus::Blocked;
        // With PR #24 merged, R5 and R5.1 reach the success check in about 40
        // seconds each; flip this to Works when #24 is on main.
        d.blockedBy = "transient 18 at the first disk IPL (PR #24, fix/ssp51-install)";
        d.files = {r05};
        d.volumes = {
            {"01", "S36_R05.zip", "S36_R05/S36_158.IMD", ""},
            {"02", "S36_R05.zip", "S36_R05/S36_159.IMD", ""},
            {"03", "S36_R05.zip", "S36_R05/S36_160.IMD", ""},
            {"08", "S36_R05.zip", "S36_R05/S36_165.IMD", ""},
            {"09", "S36_R05.zip", "S36_R05/S36_166.IMD", ""},
            {"10", "S36_R05.zip", "S36_R05/S36_167.IMD", ""},
        };
        d.iplVolume = "01";
        d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922", "SYS-5518", "SYS-5519", "SYS-5590"};
        d.responders = {{"SYS-5518", "Enter"}, {"SYS-5519", "Enter"}};
        d.steps = generationStart(true);
        d.steps.push_back(stopped(3600, "restoring the SSP volumes"));
        d.steps.push_back(eject());
        d.steps.push_back(iplFromDisk());
        d.steps.push_back(wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"));
        d.steps.push_back(answer("User ID", "QSECOFR"));
        d.steps.push_back(answer("Date", "{date}"));
        d.steps.push_back(answer("Time", "120000"));
        d.steps.push_back(press("Enter"));
        d.steps.push_back(wait("Ready for option number or command", 600, "signing on"));
        d.successCheck = {command("STATUS USERS", "running STATUS USERS"), press("Enter"), wait("SYS-5590", 300)};
        d.successDescription = "MAIN menu; STATUS USERS answers SYS-5590 No user jobs currently active";
        all.push_back(d);

        d.id = "r5.1";
        d.title = "System/36 SSP Release 5.1 (5727-SS1 R5 M1, 8-inch)";
        d.modification = "1";
        d.volumes = {
            {"01", "S36_R05.zip", "S36_R05/S36_144.IMD", ""},
            {"02", "S36_R05.zip", "S36_R05/S36_145.IMD", ""},
            {"05", "S36_R05.zip", "S36_R05/S36_148.IMD", ""},
            {"06", "S36_R05.zip", "S36_R05/S36_149.IMD", ""},
            {"07", "S36_R05.zip", "S36_R05/S36_150.IMD", ""},
        };
        all.push_back(d);
    }

    // ---- SSP 5.1 (5.25-inch, 5727-SS6 R5 M1, 5363/5364): docs/installing-ssp-5.1.md
    {
        ReleaseDefinition d;
        d.id = "51";
        d.title = "System/36 SSP 5.1 (5727-SS6 R5 M1, 5.25-inch, 5363/5364)";
        d.release = "5";
        d.modification = "1";
        // 5.1's MSPID refuses any identity but 5363 (8B) or 5364 (8D).
        d.model = "5364";
        d.minimumDiskBytes = 200 * kMegabyte;
        d.stations = {{"0.1", "printer", "CATALOG and the other listings print on the system printer"}};
        // SSP 5.1 reads two-digit years as 19xx and its own date is 031687.
        d.iplDate = "121687";
        d.status = ReleaseStatus::Blocked;
        // With PR #24 merged it reaches the success check in about 40 seconds;
        // flip this to Works when #24 is on main.
        d.blockedBy = "transient 18 at the first disk IPL (PR #24, fix/ssp51-install)";
        d.files = {bits("5363/S36-5.25.zip", "cd78333bc930c5fb1f8d3b2273a9733d725fd38809d3172adf2d90a52d14c8e5", 10278755)};
        d.volumes = {
            {"01", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-01.IMD", ""},
            {"02", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-02.IMD", ""},
            {"05", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-05.IMD", ""},
            {"06", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-06.IMD", ""},
            {"07", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-07.IMD", ""},
            // Only asked for when "Load functional microcode?" is Y.
            {"DSKT12", "S36-5.25.zip", "S36-5.25/MCODE12.IMD", ""},
        };
        d.iplVolume = "01";
        d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922", "SYS-5518", "SYS-5519", "SYS-5590"};
        d.responders = {{"SYS-5518", "Enter"}, {"SYS-5519", "Enter"}};
        d.steps = generationStart(true);
        // SSP asks for 02, 05, 06 and 07, then stops the machine itself to
        // ask for the IPL from disk.
        d.steps.push_back(stopped(3600, "restoring the SSP volumes"));
        d.steps.push_back(eject());
        d.steps.push_back(iplFromDisk());
        d.steps.push_back(wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"));
        d.steps.push_back(answer("User ID", "OPER"));
        d.steps.push_back(answer("Date", "{date}"));
        d.steps.push_back(answer("Time", "120000"));
        d.steps.push_back(press("Enter"));
        d.steps.push_back(wait("Ready for option number or command", 600, "signing on"));
        d.successCheck = {command("STATUS USERS", "running STATUS USERS"), press("Enter"), wait("SYS-5590", 300)};
        d.successDescription = "MAIN menu; STATUS USERS answers SYS-5590 No user jobs currently active";
        all.push_back(d);
    }
    return all;
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool allDigits(const std::string& s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

const std::vector<ReleaseDefinition>& releases()
{
    static const std::vector<ReleaseDefinition> all = build();
    return all;
}

const ReleaseDefinition* findRelease(const std::string& id)
{
    for (const ReleaseDefinition& d : releases())
        if (lower(d.id) == lower(id)) return &d;
    return nullptr;
}

const char* statusName(ReleaseStatus s) { return s == ReleaseStatus::Works ? "works" : "blocked"; }

const std::vector<std::string>& definitionModels()
{
    static const std::vector<std::string> names = {"5360", "5360-s3", "5362", "5363", "5364", "advanced36"};
    return names;
}

bool sameVolumeKey(const std::string& a, const std::string& b)
{
    if (allDigits(a) && allDigits(b)) return std::stol(a) == std::stol(b);
    return lower(a) == lower(b);
}

const VolumeSource* ReleaseDefinition::volume(const std::string& key) const
{
    for (const VolumeSource& v : volumes)
        if (sameVolumeKey(v.key, key)) return &v;
    return nullptr;
}

const MediaFile* ReleaseDefinition::file(const std::string& name) const
{
    for (const MediaFile& f : files)
        if (f.name == name) return &f;
    return nullptr;
}

std::vector<std::string> checkDefinition(const ReleaseDefinition& d)
{
    std::vector<std::string> problems;
    auto problem = [&](const std::string& p) { problems.push_back(d.id + ": " + p); };
    if (d.id.empty() || d.title.empty()) problem("no id or title");
    const auto& models = definitionModels();
    if (std::find(models.begin(), models.end(), d.model) == models.end()) problem("unknown model '" + d.model + "'");
    if (d.status == ReleaseStatus::Blocked && d.blockedBy.empty()) problem("blocked without a reason");
    if (d.minimumDiskBytes <= 0) problem("no minimum disk size");
    std::set<std::string> names;
    for (const MediaFile& f : d.files) {
        if (!names.insert(f.name).second) problem("file " + f.name + " is listed twice");
        if (f.url.rfind("https://", 0) != 0) problem("file " + f.name + " is not fetched over https");
        if (f.sha256.size() != 64 ||
            !std::all_of(f.sha256.begin(), f.sha256.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) && !std::isupper(static_cast<unsigned char>(c)); }))
            problem("file " + f.name + " has no well-formed SHA-256");
        if (f.bytes <= 0) problem("file " + f.name + " has no size");
        if (f.name.empty() || f.name.find_first_of("/\\:") != std::string::npos) problem("file name '" + f.name + "' is unsafe");
    }
    for (std::size_t i = 0; i < d.volumes.size(); ++i) {
        const VolumeSource& v = d.volumes[i];
        for (std::size_t j = 0; j < i; ++j)
            if (sameVolumeKey(d.volumes[j].key, v.key)) problem("volume " + v.key + " is listed twice");
        if (d.file(v.file) == nullptr) problem("volume " + v.key + " comes from " + v.file + ", which is not listed");
        if (!v.member.empty()) {
            try {
                ZipArchive::safeRelativePath(v.member);
            } catch (const ZipError& e) {
                problem("volume " + v.key + ": " + e.what());
            }
        }
        if (v.member.empty() && lower(v.file).find(".imd") == std::string::npos)
            problem("volume " + v.key + " names no ImageDisk member of " + v.file);
    }
    if (d.volume(d.iplVolume) == nullptr) problem("the IPL volume " + d.iplVolume + " has no source");
    auto checkSteps = [&](const std::vector<Step>& steps, const char* where) {
        for (const Step& s : steps) {
            if (s.kind == StepKind::InsertVolume && d.volume(s.text) == nullptr)
                problem(std::string(where) + " inserts volume " + s.text + ", which has no source");
            if ((s.kind == StepKind::WaitScreen || s.kind == StepKind::WaitStopped) && s.timeoutSeconds <= 0)
                problem(std::string(where) + " waits without a timeout");
            if ((s.kind == StepKind::WaitScreen || s.kind == StepKind::Answer || s.kind == StepKind::Send ||
                 s.kind == StepKind::TypeAtCursor) && s.text.empty())
                problem(std::string(where) + " has a step with no text");
            if (s.value.find("{date}") != std::string::npos && d.iplDate.empty())
                problem(std::string(where) + " types {date} but the definition has no IPL date");
        }
    };
    checkSteps(d.steps, "a step");
    checkSteps(d.successCheck, "the success check");
    if (d.successCheck.empty()) problem("no success check");
    for (const std::string& m : d.expectedMessages)
        if (m.size() != 8 || m.rfind("SYS-", 0) != 0) problem("expected message '" + m + "' is not SYS-nnnn");
    return problems;
}

}  // namespace sim36::install
