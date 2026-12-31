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
#include <initializer_list>
#include <set>
#include <utility>

#include <fmt/format.h>

#include "Configuration/ModelTable.h"
#include "Firmware/FirmwareTable.h"
#include "Install/ZipArchive.h"

namespace sim36::install {

namespace {

constexpr long long kMegabyte = 1024LL * 1024LL;
const char* const kNotConfirmed = "no confirmed installation on the microcode CSP yet";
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

// Microcode answers: each release keeps the answer its generation is known
// to complete with today (N for R4, R5 and 5.1; Y for R1-R3, whose
// generations end only after their microcode volume).  A virtual microcode
// load is being written that should make both answers behave as on real
// hardware; revisit these answers when it lands.
//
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

// The diskette comes out, the machine IPLs from the fixed disk, and the IPL
// sign-on is answered with `user`, the IPL date when the release needs one,
// and noon.
void iplAndSignOn(ReleaseDefinition& d, const std::string& user)
{
    d.steps.push_back(eject());
    d.steps.push_back(iplFromDisk());
    d.signOn = {wait("IPL SIGN ON", 600, "waiting for the IPL sign-on"), answer("User ID", user)};
    if (!d.iplDate.empty()) d.signOn.push_back(answer("Date", "{date}"));
    d.signOn.push_back(answer("Time", "120000"));
    d.signOn.push_back(press("Enter"));
    d.signOn.push_back(wait("Ready for option number or command", 600, "signing on"));
    d.steps.insert(d.steps.end(), d.signOn.begin(), d.signOn.end());
}

// The end of every installation: SSP has finished the reload (it stops the
// machine, or with `orWaitingAt` waits at that panel for the operator to
// press Load); the diskette comes out, the machine IPLs from the new disk,
// and the IPL sign-on is answered with `user`, the IPL date when the
// release needs one, and noon.
void finishInstallation(ReleaseDefinition& d, const std::string& user, const std::string& orWaitingAt = "")
{
    d.steps.push_back(stopped(3600, "restoring the SSP volumes", orWaitingAt));
    iplAndSignOn(d, user);
}

// Success checks: R1 and R2 have no STATUS USERS; their STATUS SESSION
// panel is the proof of a working command display.
void checkWithStatusSession(ReleaseDefinition& d)
{
    d.successCheck = {command("STATUS SESSION", "running STATUS SESSION"), press("Enter"), wait("SESSION STATUS", 300)};
    d.successDescription = "MAIN menu; STATUS SESSION shows SESSION STATUS - W1";
}
void checkWithStatusUsers(ReleaseDefinition& d)
{
    d.successCheck = {command("STATUS USERS", "running STATUS USERS"), press("Enter"), wait("SYS-5590", 300)};
    if (std::find(d.expectedMessages.begin(), d.expectedMessages.end(), "SYS-5590") == d.expectedMessages.end())
        d.expectedMessages.push_back("SYS-5590");
    d.successDescription = "MAIN menu; STATUS USERS answers SYS-5590 No user jobs currently active";
}

// One source member through SEU: `lines` entered at the cursor one by one,
// then F7, "End of job with no additional options", and the member saved
// with `subtype` ("" keeps the one SEU proposes).
void addSeuMember(std::vector<Step>& s, const std::string& member, const std::string& type,
                  const std::vector<std::string>& lines, const std::string& subtype, const std::string& what)
{
    const std::string ready = "Ready for option number or command";
    s.push_back(command(fmt::format("SEU {},{},,,SIM36CHK", member, type), what));
    s.push_back(press("Enter"));
    s.push_back(wait("Enter or update statement number", 300));
    for (std::size_t i = 0; i < lines.size(); ++i) {
        s.push_back(command(lines[i], ""));
        s.push_back(press("Enter"));
        s.push_back(wait(fmt::format("{:04}.00", i + 2), 60));
    }
    s.push_back(press("F7"));
    s.push_back(wait("END OF JOB OPTION MENU", 60));
    s.push_back(answer("Specify the option you want", "1"));
    s.push_back(press("Enter"));
    s.push_back(wait("Library member subtype", 60));
    if (!subtype.empty()) s.push_back(answer("Library member subtype", subtype));
    s.push_back(press("Enter"));
    s.push_back(wait(ready, 120));
}

// With COBOL, SEU enters a COBOL source member HELLOC (type S, subtype 33
// COB: SEU has no COBOL member type) that COBOLC compiles without
// diagnostics, and OCL runs it.  Release 3's COBOL wants SOURCE-COMPUTER
// and OBJECT-COMPUTER, a DATA DIVISION and a paragraph name.  COBOLC's
// members need SIM36CHK's 40 blocks and 4-sector directory.
void addCobolCheck(std::vector<Step>& s)
{
    addSeuMember(s, "HELLOC", "S",
                 {"       IDENTIFICATION DIVISION.", "       PROGRAM-ID. HELLOC.", "       ENVIRONMENT DIVISION.",
                  "       CONFIGURATION SECTION.", "       SOURCE-COMPUTER. IBM-S36.",
                  "       OBJECT-COMPUTER. IBM-S36.", "       DATA DIVISION.", "       PROCEDURE DIVISION.",
                  "       MAIN-PARA.", "           STOP RUN."},
                 "33", "checking COBOL: a COBOL member HELLOC, compiled with COBOLC, loaded and run");
    const std::vector<Step> cobol = {
        command("COBOLC HELLOC,SIM36CHK", ""),
        press("Enter"),
        command("// LOAD HELLOC,SIM36CHK", ""),
        press("Enter"),
        command("// RUN", ""),
        press("Enter"),
        wait("Ready for option number or command", 600),
    };
    s.insert(s.end(), cobol.begin(), cobol.end());
}

// `autoinstall --check`: start the main licensed programs the way an
// operator would.  SEU enters a two-statement RPG II member (an H
// specification naming the program, and SETON LR) in a new library
// SIM36CHK, RPGC compiles it and OCL loads and runs it; Query/36, IDDU and,
// where installed, BASIC (PRINT 6*7, and LOAD APING where it was saved)
// and DisplayWrite/36 (Work with documents, and the editor of a new
// document ended unsaved) are started and left.  An error on the way is an
// SSP message the definition does not expect, which stops the check.  The
// library stays on the disk.
void addProgramChecks(ReleaseDefinition& d, bool basic, bool displayWrite, bool aping = false, bool cobol = false)
{
    const std::string ready = "Ready for option number or command";
    const std::string h = fmt::format("{:5}H{:68}HELLO", "", "");
    const std::string c = fmt::format("{:5}C{:21}SETON{:21}LR", "", "", "");
    d.programChecks = {
        command(cobol ? "BLDLIBR SIM36CHK,40,4" : "BLDLIBR SIM36CHK,20",
                "checking SEU: an RPG II member HELLO in a new library SIM36CHK"),
        press("Enter"),
        wait(ready, 120),
        command("SEU HELLO,R,,,SIM36CHK", ""),
        press("Enter"),
        wait("Enter or update statement number", 300),
        command(h, ""),
        press("Enter"),
        wait("0002.00", 60),
        command(c, ""),
        press("Enter"),
        wait("0003.00", 60),
        press("F7"),
        wait("END OF JOB OPTION MENU", 60),
        answer("Specify the option you want", "1"),
        press("Enter"),
        wait("Library member subtype", 60),
        press("Enter"),
        wait(ready, 120),
        command("RPGC HELLO,SIM36CHK", "checking RPG II: compiling HELLO, then loading and running it"),
        press("Enter"),
        command("// LOAD HELLO,SIM36CHK", ""),
        press("Enter"),
        command("// RUN", ""),
        press("Enter"),
        wait(ready, 600),
    };
    if (cobol) addCobolCheck(d.programChecks);
    const std::vector<Step> query = {
        command("QRY", "checking Query/36"),
        press("Enter"),
        wait("WORK WITH QUERIES", 300),
        press("F7"),
        wait(ready, 120),
        command("IDDU", "checking IDDU"),
        press("Enter"),
        wait("Use the interactive data definition utility", 300),
    };
    d.programChecks.insert(d.programChecks.end(), query.begin(), query.end());
    if (basic) {
        const std::vector<Step> b = {
            command("BASIC", "checking BASIC"),
            press("Enter"),
            wait("BAS-0001", 300),
            command("PRINT 6*7", ""),
            press("Enter"),
            wait("42", 60),
        };
        d.programChecks.insert(d.programChecks.end(), b.begin(), b.end());
        if (aping) {
            const std::vector<Step> l = {
                command("LOAD APING", ""),
                press("Enter"),
                command("LIST 170", ""),
                press("Enter"),
                wait("0170 STOP", 60),
            };
            d.programChecks.insert(d.programChecks.end(), l.begin(), l.end());
        }
        const std::vector<Step> off = {
            command("OFF", ""),
            press("Enter"),
            wait(ready, 120),
        };
        d.programChecks.insert(d.programChecks.end(), off.begin(), off.end());
    }
    if (displayWrite) {
        // The DW/36 help menu (TEXT, office products option 1), then Work
        // with documents, which runs DW/36 itself.  Option 1 creates a
        // document SIM36CHK: its description panel, then the editor, whose
        // screen is the text support data stream (WP mode; the key legend
        // shows 7=End/Save).  Cmd7 ends the document unsaved and Cmd7 ends
        // DW/36.
        const std::vector<Step> w = {
            command("HELP TEXT", "checking DisplayWrite/36: Work with documents and a new document"),
            press("Enter"),
            wait("Use DisplayWrite/36 (DW/36)", 300),
            command("1", ""),
            press("Enter"),
            wait("WORK WITH DOCUMENTS", 300),
            answer("Option", "1"),
            answer("Document name", "SIM36CHK"),
            press("Enter"),
            wait("CREATE DOCUMENT DESCRIPTION", 300),
            press("Enter"),
            wait("7=End/Save", 300),
            press("F7"),
            wait("END A DOCUMENT", 120),
            answer("Save document", "2"),
            press("Enter"),
            wait("WORK WITH DOCUMENTS", 120),
            press("F7"),
            wait(ready, 120),
        };
        d.programChecks.insert(d.programChecks.end(), w.begin(), w.end());
    }
}

// The programs an 8-inch Release 1-4 installation has, for its checks.
struct OlderChecks {
    bool cobol = false;   // COBOL (R3)
    bool query = false;   // Query/36 (R3)
    bool iddu = false;    // IDDU (R3, R4)
    bool dw36 = false;    // DisplayWrite/36 (R3)
};

// `autoinstall --check` on Releases 1-4, as an operator of those releases
// starts the programs (each form taken from the release's own panels; see
// docs/autoinstall.md):
// - SEU enters the RPG II member HELLO in a new library SIM36CHK, RPGC
//   compiles it, and OCL loads and runs it, as on R5.  SIM36CHK gets 40
//   blocks and a 4-sector directory: COBOLC's members fill the R5 check's
//   20-block library ("SYS-2501 Directory is full").
// - With COBOL, SEU enters a COBOL source member HELLOC (type S, subtype 33
//   COB: SEU has no COBOL member type) that COBOLC compiles without
//   diagnostics, and OCL runs it.  Release 3's COBOL wants SOURCE-COMPUTER
//   and OBJECT-COMPUTER, a DATA DIVISION and a paragraph name.
// - SDA shows SDA MAIN OPTIONS, and Cmd7 ends it.
// - Query/36 (QRY) shows WORK WITH QUERIES.
// - IDDU: IDDUDFN, the procedure behind the IDDU menu's option 1, starts the
//   utility itself (SELECT DEFINITION TYPE); the IDDU menu alone is a help
//   menu.
// - DisplayWrite/36: TEXTDOC, the procedure behind the TEXT menu's "Work
//   with documents", shows WORK WITH DOCUMENTS.
// A compile error leaves the compiler's message (RPG-/CBL-nnnn) waiting
// instead of the menu, so the next wait for the menu fails.
void addOlderProgramChecks(ReleaseDefinition& d, const OlderChecks& p)
{
    const std::string ready = "Ready for option number or command";
    std::vector<Step> s = {
        command("BLDLIBR SIM36CHK,40,4", "checking SEU: an RPG II member HELLO in a new library SIM36CHK"),
        press("Enter"),
        wait(ready, 120),
    };
    addSeuMember(s, "HELLO", "R",
                 {fmt::format("{:5}H{:68}HELLO", "", ""), fmt::format("{:5}C{:21}SETON{:21}LR", "", "", "")}, "", "");
    const std::vector<Step> rpg = {
        command("RPGC HELLO,SIM36CHK", "checking RPG II: compiling HELLO, then loading and running it"),
        press("Enter"),
        command("// LOAD HELLO,SIM36CHK", ""),
        press("Enter"),
        command("// RUN", ""),
        press("Enter"),
        wait(ready, 600),
    };
    s.insert(s.end(), rpg.begin(), rpg.end());
    if (p.cobol) addCobolCheck(s);
    // A program started from the command line and ended with Cmd7.
    auto start = [&s, &ready](const std::string& cmd, const std::string& shows, const std::string& what) {
        const std::vector<Step> run = {command(cmd, what), press("Enter"), wait(shows, 300), press("F7"),
                                       wait(ready, 120)};
        s.insert(s.end(), run.begin(), run.end());
    };
    start("SDA", "SDA MAIN OPTIONS", "checking SDA");
    if (p.query) start("QRY", "WORK WITH QUERIES", "checking Query/36");
    if (p.iddu) start("IDDUDFN", "SELECT DEFINITION TYPE", "checking IDDU");
    if (p.dw36) start("TEXTDOC", "WORK WITH DOCUMENTS", "checking DisplayWrite/36");
    d.programChecks = s;
}

// After the licensed program checks: STATUS COMM still shows the line type
// SETCOMM set.  SSP keeps its copy of the line configuration in the task
// work area, where a swap area once overwrote it - QRY's was the one that
// did - so this follows QRY.
void addLineTypeCheck(ReleaseDefinition& d)
{
    const std::vector<Step> s = {
        command("STATUS COMM", "checking that line 1 is still nonswitched (STATUS COMM)"),
        press("Enter"),
        wait("NONSWITCHED", 120),
        press("F7"),
        wait("Ready for option number or command", 120),
    };
    d.programChecks.insert(d.programChecks.end(), s.begin(), s.end());
}

LicensedProgram program(const std::string& name, std::vector<std::string> items,
                        std::vector<std::string> installed)
{
    return LicensedProgram{name, std::move(items), std::move(installed), "", ""};
}
LicensedProgram skipped(const std::string& name, const std::string& why) { return LicensedProgram{name, {}, {}, why, ""}; }
// A program installed from other media than the release's own set: the
// first rung of the declared-workaround ladder, another verified copy of
// the product.  `from` says which copy, and why.
LicensedProgram substituted(LicensedProgram p, const std::string& from)
{
    p.substitution = from;
    return p;
}

// The volumes of one licensed program, keyed as SSP asks for them:
// "<label>, 1", "<label>, 2", ... from the given archive members.
void addSet(ReleaseDefinition& d, const std::string& label, const std::string& file,
            std::initializer_list<const char*> members)
{
    int n = 0;
    for (const char* m : members) d.volumes.push_back({label + ", " + std::to_string(++n), file, m, ""});
}

// "<label>, first..last" from consecutive bitsavers file numbers.
void addRange(ReleaseDefinition& d, const std::string& label, const std::string& zip, const std::string& dir,
              int first, int last, int firstVolume = 1)
{
    for (int n = first; n <= last; ++n)
        d.volumes.push_back({fmt::format("{}, {}", label, firstVolume + n - first), zip,
                             fmt::format("{}/S36_{:03}.IMD", dir, n), ""});
}

void addMessages(ReleaseDefinition& d, std::initializer_list<const char*> messages)
{
    for (const char* m : messages)
        if (std::find(d.expectedMessages.begin(), d.expectedMessages.end(), m) == d.expectedMessages.end())
            d.expectedMessages.push_back(m);
}

// The licensed programs, through CNFIGSSP, from the MAIN menu: a
// configuration member SYSCNFIG based on the master configuration record,
// every program the definition installs marked on the programming support
// panels, the member saved and applied as "additional programming support".
// SSP then asks for each diskette by label and volume (SYS-3725, answered by
// the engine with the diskette and option 0) and continues files on the
// next volume (SYS-1485).  After a media change the drive may report not
// ready once (SYS-2176); option 1 retries.  At the end SSP stops the machine
// for an IPL from the disk.
// The answers given on CNFIGSSP's 6.0 CONFIGURATION MEMBER DESCRIPTION,
// where a release's own default does not pass its range check.
using Answers = std::vector<std::pair<std::string, std::string>>;

void installPrograms(ReleaseDefinition& d, const std::string& user, const std::string& orWaitingAt = "",
                     const Answers& description = {}, bool asksForPtfDiskette = true)
{
    addMessages(d, {"SYS-3725", "SYS-1485", "SYS-1493", "SYS-1494", "SYS-2176"});
    d.responders.push_back({"SYS-2176  Options", "Enter", "1"});
    // Release 1 and 2 BLDLIBR asks before it restores SEU's format members
    // (later releases offer them as the CNFIGSSP item "Source formats for
    // SEU" instead).
    d.responders.push_back({"install the SEU format source members", "Enter", "Y", true});
    const std::vector<Step> s = {
        command("CNFIGSSP", "adding the licensed programs with CNFIGSSP"),
        press("Enter"),
        wait("CNFIGSSP  -  MAIN MENU", 300),
        command("2", ""),
        press("Enter"),
        wait("CONFIGURATION MEMBER DEFINITION", 300),
        answer("Option", "2"),
        press("Enter"),
        wait("CONFIGURATION MEMBER DEFINITION - NEW", 300),
        answer("Option", "2"),   // based on the master configuration record
        press("Enter"),
        wait("CONFIGURATION MEMBER DESCRIPTION", 300),
    };
    d.steps.insert(d.steps.end(), s.begin(), s.end());
    for (const auto& a : description) d.steps.push_back(answer(a.first, a.second));
    const std::vector<Step> rest = {
        press("Enter"),
        wait("CONFIGURATION MEMBER MENU", 300),
        answer("Option", "2"),   // program products, optional SSP and features
        press("Enter"),
        Step{StepKind::SelectPrograms, "CONFIGURATION MEMBER MENU", "", 0, "marking the licensed programs"},
        answer("Option", "5"),   // save the member
        press("Enter"),
        wait("Configuration member has been saved", 300),
        command("12", ""),       // apply it to the master configuration record
        press("Enter"),
        wait("CONFIGURATION MEMBER DEFINITION", 300),
        press("Enter"),
        wait("CHANGE MASTER CONFIGURATION", 300),
        answer("Specify area to be updated", "2"),
        press("Enter"),
        wait("Do you want a printout", 7200, "installing the licensed programs from their diskettes"),
        command("N", ""),
        press("Enter"),
        wait("special PTF diskette", 300),
        command("N", ""),
        press("Enter"),
        wait("IPL from disk", 300),
        press("Enter"),
        stopped(600, "the configuration is complete; SSP stops for the IPL", orWaitingAt),
    };
    d.steps.insert(d.steps.end(), rest.begin(), rest.end());
    // Release 1 goes from the printout question straight to "System
    // configuration complete ... Press the ENTER key - then IPL from disk".
    if (!asksForPtfDiskette) {
        auto ptf = std::find_if(d.steps.begin(), d.steps.end(),
                                [](const Step& st) { return st.text == "special PTF diskette"; });
        d.steps.erase(ptf, ptf + 3);
    }
    iplAndSignOn(d, user);
}

// Communications ready for snusnu (docs/snusnu-link.md): CNFIGICF writes an
// SNA/SDLC line member APPCLINE and an APPC subsystem member APPCSUBS in
// #CNFGLIB, with the values of snusnu's System/36 guide (docs/s36-ssp.md):
// the System/36 is the primary station on a nonswitched line, local XID
// 05D01; remote system SVC (snusnu's own services, a peer at station 01,
// node ID FFF12345); local location SIM36; remote location PING, activated
// at ENABLE, and its default session group *BLANK.  CNFIGICF's other
// prompts keep their defaults.  SETCOMM makes line 1 a nonswitched line.
// The members only describe the line: the user adds the line's snusnu
// settings and runs ENABLE.
void addSnusnuMembers(ReleaseDefinition& d, const std::string& user)
{
    const std::string ready = "Ready for option number or command";
    // The generation leaves line 1's line type NONE, and ENABLE then
    // answers SYS-7914 "Line is not configured on the system".  SETCOMM
    // sets it (EIA/CCITT, nonswitched, modem clocking), and takes effect at
    // the IPL below (syspass_research docs/s36/comms/mlca-ssp-interface.md
    // section 9).  --check does not run ENABLE (it needs a snusnu
    // concentrator); addLineTypeCheck shows the line type still holds after
    // the licensed programs have run.
    const std::vector<Step> setcomm = {
        command("SETCOMM 1,NONSWTCH,NOCLOCK", "setting line 1 nonswitched (SETCOMM)"),
        press("Enter"),
        wait("Communications personalization complete", 300),
        press("Enter"),
        wait(ready, 120),
    };
    d.steps.insert(d.steps.end(), setcomm.begin(), setcomm.end());
    const std::vector<Step> s = {
        command("CNFIGICF", "configuring communications: line member APPCLINE and APPC subsystem APPCSUBS"),
        press("Enter"),
        wait("SSP-ICF CONFIGURATION MEMBER DEFINITION", 300),
        answer("Configuration member name", "APPCLINE"),
        answer("Library name", "#CNFGLIB"),
        answer("Option . .", "1"),
        press("Enter"),
        wait("SSP-ICF CONFIGURATION MEMBER TYPE", 120),
        answer("Option:", "3"),   // SNA
        press("Enter"),
        wait("SNA CONFIGURATION MEMBER TYPE", 120),
        answer("1. SNA member type", "2"),   // SNA/SDLC line member
        press("Enter"),
        wait("Will APPC or APPN be used?", 120),
        answer("Will APPC or APPN be used?", "Y"),
        press("Enter"),
        wait("SNA LINE MEMBER ATTRIBUTES", 120),
        answer("Data link protocol", "1"),   // primary
        answer("Line type", "1"),            // nonswitched
        answer("Local system's station XID", "05D01"),
        press("Enter"),
        wait("REMOTE SYSTEM SELECTION", 120),
        answer("Remote system name", "SVC"),
        press("Enter"),
        wait("REMOTE SYSTEM ATTRIBUTES", 120),
        answer("Remote system type", "2"),   // peer
        answer("Remote system's station address", "01"),
        answer("Remote system's block ID", "FFF"),
        answer("Remote system's station XID", "12345"),
        press("Enter"),
        wait("Existing remote system name", 120),
        press("F7"),
        wait("SSP-ICF CONFIGURATION MEMBER DEFINITION", 120),
        answer("Configuration member name", "APPCSUBS"),
        answer("Option . .", "1"),
        press("Enter"),
        wait("SSP-ICF CONFIGURATION MEMBER TYPE", 120),
        answer("Option:", "3"),
        press("Enter"),
        wait("SNA CONFIGURATION MEMBER TYPE", 120),
        answer("1. SNA member type", "1"),   // SNA subsystem member
        press("Enter"),
        wait("SNA SUBSYSTEM MEMBER SELECTION", 120),
        answer("Option . .", "6"),   // APPC
        press("Enter"),
        wait("Line member name", 120),
        answer("Line member name", "APPCLINE"),
        press("Enter"),
        wait("SUBSYSTEM MEMBER DEFINITION", 120),
        answer("Local location name", "SIM36"),
        press("Enter"),
        wait("REMOTE LOCATION SELECTION", 120),
        answer("Remote location name", "PING"),
        answer("Remote system name", "SVC"),
        press("Enter"),
        wait("Existing location name", 120),
        press("F7"),
        wait("SSP-ICF CONFIGURATION MEMBER DEFINITION", 120),
        press("F7"),
        wait(ready, 120),
    };
    d.steps.insert(d.steps.end(), s.begin(), s.end());
    addMessages(d, {"SYS-5676"});
    const std::vector<Step> stop = {command("STOP SYSTEM", "STOP SYSTEM and IPL, for the line type"), press("Enter"),
                                    wait("5676", 120)};
    d.steps.insert(d.steps.end(), stop.begin(), stop.end());
    iplAndSignOn(d, user);
}

// APING for BASIC: our own program (syspass_research
// docs/s36/comms/aping-from-ssp-basic-2026-12-17.md), entered at the BASIC
// prompt and saved as member APING in #LIBRARY.  It opens a session to
// remote location PING (APPCSUBS), evokes APINGD, and echoes a record.
const std::vector<std::string>& apingProgram()
{
    static const std::vector<std::string> lines = {
        "0005 DIM R$*255,E$*255,D$*20",
        "0010 OPEN #1: \"SESSION,LOC=PING,RECL=255\" IOERR 900",
        "0020 WRITE #1, USING 30, FORMAT \"$$EVOKNI\": \"APINGD\",\"\",\"\",\"\" IOERR 900",
        "0030 FORM 4*C 8",
        "0040 WRITE #1, USING 50, FORMAT \"$$SEND\": \"VERSION\" IOERR 900",
        "0050 FORM C 7",
        "0060 READ #1, USING 70: R$ IOERR 900",
        "0070 FORM V 255",
        "0080 PRINT \"VERSION REPLY\";LEN(R$);\"BYTES RC \";RETCODE$",
        "0090 LET D$=(\"HELLO FROM SYSTEM/36\")",
        "0100 WRITE #1, USING 110, FORMAT \"$$SEND\": D$ IOERR 900",
        "0110 FORM C 20",
        "0120 READ #1, USING 70: E$ IOERR 900",
        "0130 PRINT \"ECHO \";E$;\" RC \";RETCODE$",
        "0140 IF E$=D$ THEN PRINT \"PING OK\";",
        "0145 IF E$<>D$ THEN PRINT \"ECHO MISMATCH\";",
        "0150 WRITE #1, FORMAT \"$$SENDET\": IOERR 900",
        "0160 CLOSE #1: IOERR 900",
        "0170 STOP",
        "0900 PRINT \"ERROR\";ERR;\"RC \";RETCODE$",
        "0910 STOP",
    };
    return lines;
}

void addApingMember(ReleaseDefinition& d)
{
    d.steps.push_back(command("BASIC", "saving the APING program for BASIC in #LIBRARY"));
    d.steps.push_back(press("Enter"));
    d.steps.push_back(wait("BAS-0001", 300));
    for (const std::string& line : apingProgram()) {
        d.steps.push_back(command(line, ""));
        d.steps.push_back(press("Enter"));
    }
    d.steps.push_back(command("SAVE APING", ""));
    d.steps.push_back(press("Enter"));
    d.steps.push_back(wait("BAS-4200", 120));  // Program has been saved
    d.steps.push_back(command("OFF", ""));
    d.steps.push_back(press("Enter"));
    d.steps.push_back(wait("Ready for option number or command", 120));
}

// The end state: STOP SYSTEM ends the job queue and the subsystems, and the
// machine is powered off.  SSP answers SYS-5676 "STOP SYSTEM command in
// progress" at once (SC21-8297 6.2) and SYS-5677 "STOP SYSTEM command has
// completed" when the system has stopped.  The operator presses Sys Req, SSP
// shows console mode, and STOP SYSTEM is typed on its command line; SYS-5677
// goes to the console's message log, lights the message-waiting light, and
// shows once the console is read again.  Jobs that still have to end put it
// off, so Enter is pressed when the light is on: an earlier one only repeats
// the command left on the command line (SYS-5668 "Requested STOP function
// already performed").  R1's damaged SSPMRI lacks these texts and shows
// SYS-5542 "MIC number 5676 (5677) not found" instead, which names the number.
void powerDown(ReleaseDefinition& d)
{
    addMessages(d, {"SYS-5676", "SYS-5677", "SYS-5668"});
    d.shutdown = {press("SysReq"), wait("CONSOLE", 300, "console mode"),
                  command("STOP SYSTEM", "STOP SYSTEM"), press("Enter"),
                  wait("5676", 300),
                  Step{StepKind::ReadMessages, "5677", "", 300, "SYS-5677 in console mode"},
                  Step{StepKind::PowerOff, "", "", 0, "powering the machine off"}};
}

// The same on the microcode CSP.  The controller holds Sys Req until Enter,
// which brings console mode up; STOP SYSTEM is typed there.  SYS-5677 comes
// after SYS-5676 with the message-waiting light, and only an Enter after that
// shows it.
void powerDownMicrocode(ReleaseDefinition& d)
{
    addMessages(d, {"SYS-5676", "SYS-5677", "SYS-5668"});
    d.shutdown = {press("SysReq"), press("Enter"), wait("CONSOLE", 300, "console mode"),
                  command("STOP SYSTEM", "STOP SYSTEM"), press("Enter"), wait("5676", 300),
                  Step{StepKind::ReadMessages, "5677", "", 300, "SYS-5677 in console mode"},
                  Step{StepKind::PowerOff, "", "", 0, "powering the machine off"}};
}

// ---- Release 1 (8-inch, 5727-SS1 R1 M0, 1983)
ReleaseDefinition release1()
{
    ReleaseDefinition d;
    d.id = "r1";
    d.title = "System/36 SSP Release 1 (5727-SS1 R1 M0, 8-inch)";
    d.release = "1";
    d.modification = "0";
    // R1 ran on the 5360: its microcode is the DIAG24 set, which links
    // with the 5360's attachments (0F 41 51, ModelTable.cpp).  R1 has no
    // machine-identity test, but the model also decides how the diskette
    // reports a change: on a System/36 the drive is not ready until a
    // recalibrate, which SSP needs to see a new diskette (an Advanced/36
    // reports it through the A/36 host's stamp, which a DA or DE drops).
    d.model = "5360";
    d.minimumDiskBytes = 200 * kMegabyte;
    d.stations = {{"0.1", "printer", "R1 stops the IPL with SYS-5902 when there is no system printer"}};
    d.status = ReleaseStatus::Works;
    // SYS-3901 "Wrong diskette--incorrect volume label" is the same for a
    // request made while the previous volume is still in the drive.
    // SYS-3904 "Wrong diskette--diskette out of sequence": while SSP
    // waits for the next volume it keeps reading the drive and repaints
    // the request with this message until the right one is inserted.
    d.files = {bits("System/S36_R01.zip", "f931fe7a6f3bb281f168404e79288ccd38351bd998f02f7f10d35af8149ff2ff", 5351854)};
    d.volumes = {
        {"1", "S36_R01.zip", "S36_R01/S36_063.IMD", ""},
        {"2", "S36_R01.zip", "S36_R01/S36_064.IMD",
         "S36_064 has 21 unreadable sectors in SSPMRI, zero-filled; some message texts are lost"},
        {"6", "S36_R01.zip", "S36_R01/S36_068.IMD", ""},
        {"7", "S36_R01.zip", "S36_R01/S36_069.IMD", ""},
        {"DIAG24", "S36_R01.zip", "S36_R01/S36_061.IMD", ""},
    };
    d.iplVolume = "1";
    d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3913"};
    // Volume 2's zero-filled sectors are inside SSPMRI: STOP SYSTEM's
    // SYS-5676 and SYS-5677 texts are among the lost ones.
    d.knownDamage = {{"2", "SYS-5542", "MIC number 5668 not found",
                      "SYS-5668 'Requested STOP function already performed' has no text on this system"},
                     {"2", "SYS-5542", "MIC number 5676 not found",
                      "SYS-5676 'STOP SYSTEM command in progress' has no text on this system"},
                     {"2", "SYS-5542", "MIC number 5677 not found",
                      "SYS-5677 'STOP SYSTEM command has completed' has no text on this system"}};
    d.damage = {"S36_064: some message texts are missing"};
    // R1 with "Load functional microcode? N" stops at "Relocating system
    // area" and never completes, so it loads DIAG24: SSP lists the
    // modules the virtual CSP does not resolve (SYS-3913, one Enter
    // each) and ends the generation.
    // Since SVC 06's error exit ends the failing task (PR #22) the
    // machine no longer stops at the end: SSP waits at "MSIPL from disk
    // required" for the operator to press Load.
    d.responders = {{"SYS-3913", "Enter"}};
    d.steps = generationStart(false, "Y");
    finishInstallation(d, "QSECOFR", "MSIPL from disk required");
    // SSP volumes 1-7 (063-069) and 8 (062, online problem
    // determination), the utilities, RPG II and the feature 6000
    // diskette.  Every one carries the deleted labels the diskette drive
    // must not read with D1 (see VirtualDiskette::readToDeletedLabel).
    addRange(d, "5727-SS1", "S36_R01.zip", "S36_R01", 63, 69);
    addRange(d, "5727-SS1", "S36_R01.zip", "S36_R01", 62, 62, 8);
    // Volume 2 (064) is the damaged SSPMRI diskette; HELPMRI is on it too.
    const auto damaged = std::find_if(d.volumes.begin(), d.volumes.end(), [](const VolumeSource& v) {
        return v.member == "S36_R01/S36_064.IMD" && !v.allowBadReason.empty();
    });
    const std::string damage = damaged != d.volumes.end() ? damaged->allowBadReason : std::string();
    for (VolumeSource& v : d.volumes)
        if (v.member == "S36_R01/S36_064.IMD") v.allowBadReason = damage;
    addRange(d, "5727-UT1", "S36_R01.zip", "S36_R01", 73, 73);
    addRange(d, "5727-RG1", "S36_R01.zip", "S36_R01", 72, 72);
    addRange(d, "5727-SS1/FEAT-6000", "S36_R01.zip", "S36_R01", 75, 75);
    d.programs = {
        program("Additional help text", {"Additional help text?"}, {}),
        program("Utilities: DFU, WSU, SEU, SDA (5727-UT1)", {"(DFU)?", "(WSU)?", "(SEU)?", "(SDA)?"}, {}),
        program("RPG II (5727-RG1)", {"RPG II?"}, {}),
        program("Extended SSP (feature 6000)", {"Extended SSP"}, {}),
        skipped("COBOL, BASIC, FORTRAN, Assembler", "no Release 1 diskettes on bitsavers"),
        skipped("Communications and extended communications (feature 6001)",
                "no Release 1 communications diskette on bitsavers"),
        skipped("PC file support utility (PRPQ 5799-BNY/BNZ)", "a PRPQ, not installed through CNFIGSSP"),
    };
    // 6.0 takes codes on Release 1: main storage 4 = 512K, disk 3 = 200Mb.
    // Release 1 does not stop for the IPL: after "System configuration
    // complete ... Press the ENTER key - then IPL from disk" it returns to
    // the MAIN menu, and the operator IPLs.
    installPrograms(d, "QSECOFR", "Ready for option number or command",
                    {{"Main storage size", "4"}, {"Disk storage size", "3"}}, false);
    checkWithStatusSession(d);
    addOlderProgramChecks(d, {});
    powerDown(d);
    return d;
}

// ---- Release 2 (8-inch, 5727-SS1 R2 M0, 1984)
ReleaseDefinition release2()
{
    ReleaseDefinition d;
    d.id = "r2";
    d.title = "System/36 SSP Release 2 (5727-SS1 R2 M0, 8-inch)";
    d.release = "2";
    d.modification = "0";
    // R2's microcode diskette is DSKT02, the 5362's 8F set (ModelTable.cpp:
    // R2 links with 0F 42 8F), so R2 runs as a 5362.  On a System/36 a
    // changed diskette is not ready until a recalibrate, which is how
    // SSP sees the next volume of a continued data set or a feature
    // diskette (see the R1 note).
    d.model = "5362";
    d.minimumDiskBytes = 200 * kMegabyte;
    d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
    d.status = ReleaseStatus::Works;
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
    finishInstallation(d, "QSECOFR", "MSIPL from disk required");
    // SSP volumes 1-11 (077-087), the utilities and RPG II, and the two
    // feature diskettes.  Every one of them carries the deleted labels
    // the diskette drive must not read with D1 (see
    // VirtualDiskette::readToDeletedLabel).
    addRange(d, "5727-SS1", "S36_R02.zip", "S36_R02", 77, 87);
    addRange(d, "5727-UT1", "S36_R02.zip", "S36_R02", 93, 93);
    addRange(d, "5727-RG1", "S36_R02.zip", "S36_R02", 92, 92);
    addRange(d, "5727-SS1/FEAT-6000", "S36_R02.zip", "S36_R02", 88, 88);
    addRange(d, "5727-SS1/FEAT-6001", "S36_R02.zip", "S36_R02", 89, 89);
    d.programs = {
        // HELPMRI runs on from SSP volume 2 onto 3 and WSUMRI from 5 onto 6:
        // SSP sees the next volume because the drive reports the change.
        program("Additional help text", {"Additional help text"}, {}),
        program("Utilities: DFU, WSU, SEU, SDA (5727-UT1)", {"(DFU)", "(WSU)", "(SEU)", "(SDA)"}, {}),
        program("RPG II (5727-RG1)", {"RPG II"}, {}),
        program("Extended SSP and tape support (feature 6000)", {"Extended SSP"}, {}),
        // Release 2's 21.0 panel calls base communications "Communications
        // feature".
        program("Communications, X.25 and extended communications (feature 6001)",
                {"Communications feature", "X.25", "Extended communications"}, {}),
        skipped("COBOL, BASIC, FORTRAN, Assembler", "no Release 2 diskettes on bitsavers"),
        skipped("SSP-ICF (S36_090)", "Release 2's CNFIGSSP panels offer no SSP-ICF item"),
    };
    // As on Release 1, SSP returns to the MAIN menu after "IPL from disk"
    // instead of stopping.
    installPrograms(d, "QSECOFR", "Ready for option number or command", {{"main storage size", "1024"}});
    checkWithStatusSession(d);
    addOlderProgramChecks(d, {});
    powerDown(d);
    return d;
}

// ---- Release 3 (8-inch, 5727-SS1 R3 M0, February 1985)
ReleaseDefinition release3()
{
    ReleaseDefinition d;
    d.id = "r3";
    d.title = "System/36 SSP Release 3 (5727-SS1 R3 M0, 8-inch)";
    d.release = "3";
    d.modification = "0";
    d.model = "5360";   // the 5360 identity asks for this set's DSKT24
    d.minimumDiskBytes = 200 * kMegabyte;
    d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
    d.status = ReleaseStatus::Works;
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
    finishInstallation(d, "QSECOFR", "MSIPL from disk required");
    addRange(d, "5727-SS1", "S36_R03.zip", "S36_R03", 31, 44);
    addRange(d, "5727-UT1", "S36_R03.zip", "S36_R03", 26, 26);
    addRange(d, "5727-RG1", "S36_R03.zip", "S36_R03", 8, 8);
    addRange(d, "5727-CB1", "S36_R03.zip", "S36_R03", 1, 1);
    addRange(d, "5727-WP1", "S36_R03.zip", "S36_R03", 48, 50);
    addRange(d, "5727-WP2/FEAT-6038", "S36_R03.zip", "S36_R03", 3, 4);
    addRange(d, "5727-QU1", "S36_R03.zip", "S36_R03", 55, 57);
    addRange(d, "5727-SS1/FEAT-6001", "S36_R03.zip", "S36_R03", 47, 47);
    d.programs = {
        program("Additional SSP help text", {"Additional SSP help text"}, {}),
        program("Online information support (viewing and printing)", {"Support for viewing", "Support for printing"},
                {}),
        program("IDDU and its online information", {"Interactive data definition", "Online information for IDDU"},
                {}),
        program("Utilities: DFU, WSU, SEU and its source formats, SDA (5727-UT1)",
                {"Data file utility", "Work station utility", "Source entry utility", "Source formats for SEU",
                 "Screen design aid"},
                {}),
        program("RPG II (5727-RG1)", {"RPG II"}, {}),
        program("COBOL (5727-CB1)", {"COBOL"}, {}),
        program("DisplayWrite/36 (5727-WP1)", {"DisplayWrite/36 (DW/36)"}, {}),
        program("DW/36 English dictionary (feature 6038)", {"Feature 6038 - English"}, {}),
        program("Query/36 (5727-QU1)", {"Query/36 ."}, {}),
        program("Communications: base, X.25, extended (feature 6001)",
                {"Base communications support", "X.25 support", "Extended communications support"}, {}),
        skipped("Extended SSP and tape support (feature 6000)", "no Release 3 feature 6000 diskette on bitsavers"),
        skipped("BASIC, FORTRAN, Assembler, Personal Services/36, PC Support/36",
                "no Release 3 diskettes on bitsavers"),
        skipped("3270 device emulation (feature 6003)", "Release 3's CNFIGSSP panels offer no item for it"),
    };
    // 6.0's main storage size takes 0128-1024 on Release 3; the 5360's
    // 7168K is refused.  As on R1 and R2, SSP returns to the MAIN menu
    // after "IPL from disk" instead of stopping.
    installPrograms(d, "QSECOFR", "Ready for option number or command", {{"main storage size", "1024"}});
    checkWithStatusUsers(d);
    OlderChecks r3;
    r3.cobol = r3.query = r3.iddu = r3.dw36 = true;
    addOlderProgramChecks(d, r3);
    powerDown(d);
    return d;
}

// ---- Release 4 (8-inch, 5727-SS1 R4 M0, November 1985)
ReleaseDefinition release4()
{
    ReleaseDefinition d;
    d.id = "r4";
    d.title = "System/36 SSP Release 4 (5727-SS1 R4 M0, 8-inch)";
    d.release = "4";
    d.modification = "0";
    d.model = "5362";   // this set's microcode is the 5362 DSKT01-03
    d.minimumDiskBytes = 200 * kMegabyte;
    d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
    d.status = ReleaseStatus::Works;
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
    finishInstallation(d, "QSECOFR", "MSIPL from disk required");
    addRange(d, "5727-SS1", "S36_R04.zip", "S36_R04", 109, 121);
    // Volume 13 (S36_121) holds online problem determination, which the
    // first CNFIGSSP apply installs whatever is marked (the apply procedure's
    // "IF ?L'71,1'?/Y INSTNCOP #ONLPD,OLPDILOD,5727-SS1,...,03").  Its
    // only capture has 30 unreadable sectors inside #ONLPD and PD3.COMM:
    // SSP reports SYS-2520 "#ONLPD --Invalid directory entry in this
    // file" and option 2 ends that step, after which the apply goes on
    // with the next program.
    d.volumes.back().allowBadReason =
        "the only capture of SSP volume 13 (S36_121) has 30 unreadable sectors, inside #ONLPD and PD3.COMM";
    d.knownDamage = {{"5727-SS1, 13", "SYS-2520", "#ONLPD  --Invalid directory entry",
                      "online problem determination (#ONLPD) is not installed"}};
    d.damage = {"S36_121: online problem determination is not installed"};
    d.responders.push_back({"#ONLPD  --Invalid directory entry", "Enter", "2"});
    addRange(d, "5727-UT1", "S36_R04.zip", "S36_R04", 24, 25);
    addRange(d, "5727-RG1", "S36_R04.zip", "S36_R04", 100, 100);
    addRange(d, "5727-WS1", "S36_R04.zip", "S36_R04", 99, 99);
    d.programs = {
        program("Additional SSP help text", {"Additional SSP help text"}, {}),
        program("Online information support (reading and printing)", {"Support for reading", "Support for printing"},
                {}),
        program("IDDU and its online information", {"Interactive data definition", "Online information for IDDU"},
                {}),
        program("Utilities: DFU, WSU, SEU and its source formats, SDA (5727-UT1)",
                {"Data file utility", "Work station utility", "Source entry utility", "Source formats for SEU",
                 "Screen design aid"},
                {}),
        program("RPG II (5727-RG1)", {"RPG II"}, {}),
        program("PC Support/36 (5727-WS1)", {"PC Support/36  ."}, {}),
        skipped("Communications (feature 6001)",
                "needs PD3.COMM from SSP volume 13 (S36_121), which has unreadable sectors"),
        skipped("COBOL, BASIC, FORTRAN, Assembler, DisplayWrite/36, Personal Services/36, Query/36, DSU, BGU/36",
                "no Release 4 diskettes on bitsavers"),
        skipped("Additional SSP support and tape support (features 6101, 6102)",
                "no Release 4 feature diskettes on bitsavers"),
    };
    // At "Press the ENTER key in order to IPL from disk" R4's #MSIPL
    // reads the control processor's task table (transient 03, +0 = 88)
    // and finds no other task, as R5 does, so it goes on to the IPL.
    installPrograms(d, "QSECOFR", "IPL from disk");
    checkWithStatusUsers(d);
    OlderChecks r4;
    r4.iddu = true;
    addOlderProgramChecks(d, r4);
    powerDown(d);
    return d;
}

// Release 5.0 and 5.1, 8-inch: one file holds both base sets.
MediaFile r05Zip()
{
    return bits("System/S36_R05.zip", "32ce0567d00d189019a19ada142af2ac7f82e704ee741e9c07c19c09537b7a75", 58855535);
}

// ---- Release 5 (8-inch, 5727-SS1 R5 M0, 1986)
ReleaseDefinition release5()
{
    ReleaseDefinition d;
    d.id = "r5";
    d.title = "System/36 SSP Release 5 (5727-SS1 R5 M0, 8-inch)";
    d.release = "5";
    d.modification = "0";
    // An 8-inch release for the 5360 and 5362.  On those models (and the
    // A/36) the generation ends at "MSIPL from disk required" and waits
    // for the operator; only on a 5364 does SSP IPL itself.  A 5364
    // identity would also make this SS1 media report SS6 features.
    d.model = "5360";
    d.minimumDiskBytes = 200 * kMegabyte;
    d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
    d.iplDate = "121687";
    d.status = ReleaseStatus::Works;
    d.files = {r05Zip()};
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
    finishInstallation(d, "QSECOFR", "MSIPL from disk required");
    // The licensed programs of the R5 M0 set (5727-xx1 R590 labels).
    const std::string z = "S36_R05.zip";
    addSet(d, "5727-SS1", z,
           {"S36_R05/S36_158.IMD", "S36_R05/S36_159.IMD", "S36_R05/S36_160.IMD", "S36_R05/S36_161.IMD",
            "S36_R05/S36_162.IMD", "S36_R05/S36_163.IMD", "S36_R05/S36_164.IMD", "S36_R05/S36_165.IMD",
            "S36_R05/S36_166.IMD", "S36_R05/S36_167.IMD", "S36_R05/S36_168.IMD", "S36_R05/S36_169.IMD",
            "S36_R05/S36_170.IMD", "S36_R05/S36_171.IMD"});
    addSet(d, "5727-UT1", z, {"S36_R05/S36_180.IMD", "S36_R05/S36_181.IMD"});
    addSet(d, "5727-RG1", z, {"S36_R05/S36_182.IMD"});
    addSet(d, "5727-CB1", z, {"S36_R05/S36_183.IMD"});
    addSet(d, "5727-WP1", z,
           {"S36_R05/S36_184.IMD", "S36_R05/S36_185.IMD", "S36_R05/S36_186.IMD", "S36_R05/S36_187.IMD"});
    addSet(d, "5727-WP2/FEAT-6038", z, {"S36_R05/S36_188.IMD", "S36_R05/S36_189.IMD"});
    addSet(d, "5727-QU1", z, {"S36_R05/S36_192_QUERY.IMD", "S36_R05/S36_193.IMD", "S36_R05/S36_194.IMD"});
    addSet(d, "5727-WS1", z, {"S36_R05/S36_218.IMD", "S36_R05/S36_219.IMD", "S36_R05/S36_220.IMD"});
    addSet(d, "5727-SS1/FEAT-6001", z, {"S36_R05/S36_190.IMD", "S36_R05/S36_191.IMD"});
    addSet(d, "5727-SS1/FEAT-6079", z, {"S36_R05/S36_195_DSPT.IMD"});
    addSet(d, "5727-SS1/FEAT-6004", z, {"S36_R05/S36_196_MSRJE.IMD"});
    d.files.push_back(bits("5360_stage_3/ssp_r5/ADDSSP.IMD",
                           "6d39387fba05f4cd2e863542e21bf0ace936f43315c9d54ebcfa94f1890d55a2", 173172));
    d.files.push_back(bits("5360_stage_3/ssp_r5/TAPESUP.IMD",
                           "e4d617fdb2935f373f32dbb1f040cce9bf273b77c3d53df4a1039c329847c79b", 295930));
    d.volumes.push_back({"5727-SS1/FEAT-6101, 1", "ADDSSP.IMD", "", ""});
    d.volumes.push_back({"5727-SS1/FEAT-6102, 1", "TAPESUP.IMD", "", ""});
    d.programs = {
        program("Additional SSP help text", {"Additional SSP help text"}, {"Additional SSP help text has been installed"}),
        program("Online information support (reading and printing)", {"Support for reading", "Support for printing"},
                {"Read online information support has been installed",
                 "Print online information support has been installed"}),
        program("IDDU and its online information", {"Interactive data definition", "Online information for IDDU"},
                {"IDDU has been installed", "IDDU online information has been installed"}),
        program("External disk support", {"External disk support"}, {}),
        program("Utilities: DFU, WSU, SEU and its source formats, SDA (5727-UT1)",
                {"Data file utility", "Work station utility", "Source entry utility", "Source formats for SEU",
                 "Screen design aid"},
                {"DFU has been installed", "WSU has been installed", "SEU has been installed",
                 "Source formats for SEU have been installed", "SDA has been installed"}),
        program("RPG II (5727-RG1)", {"RPG II"}, {"RPG has been installed"}),
        program("COBOL (5727-CB1)", {"COBOL"}, {"COBOL has been installed"}),
        program("DisplayWrite/36 and its online information (5727-WP1)",
                {"DisplayWrite/36 (DW/36)", "Online information for DW/36"},
                {"DW/36 has been installed", "DW/36 online information has been installed"}),
        program("DW/36 English dictionary (feature 6038)", {"Feature 6038 - English"}, {}),
        program("Query/36 and its online information (5727-QU1)", {"Query/36 .", "Online information for Query/36"},
                {}),
        program("PC Support/36: shared folders, their online information, organizer (5727-WS1)",
                {"PC Support/36  .", "Shared folders", "Online information for shared", "PC Support/36 organizer"},
                {}),
        program("Additional SSP support and the multinational character set help (feature 6101)",
                {"Additional SSP support", "Multinational character set conversion"}, {}),
        program("Tape support (feature 6102)", {"Tape support"}, {}),
        program("Communications: base, X.25, extended, asynchronous (feature 6001), with OLPD",
                {"Base communications support", "X.25 support", "Extended communications support",
                 "Asynchronous communications support"},
                {"OLPD for communications has been installed"}),
        program("Display station pass-through (feature 6079)", {"Display Station Pass-Through"}, {}),
        program("MSRJE (feature 6004)", {"MSRJE"}, {}),
        skipped("3270 device emulation (feature 6003)",
                "the only capture (5360_stage_3/ssp_r5/3270EM.IMD) has an unreadable sector inside EMBSC"),
        skipped("BASIC", "no 8-inch Release 5 BASIC diskette on bitsavers"),
        skipped("FORTRAN, Assembler, DSU, BGU/36, Personal Services/36", "no Release 5 diskettes on bitsavers"),
        skipped("SSP-ICF (features 6266-6272)", "no bitsavers set holds the SSP-ICF feature diskettes"),
        skipped("PC Support/36 expansion and 5250 emulation (EEMUL), POP (5799-BRJ), DW/36 Getting Acquainted",
                "not installed through CNFIGSSP, or no product label to install from"),
    };
    installPrograms(d, "QSECOFR", "IPL from disk");
    checkWithStatusUsers(d);
    addProgramChecks(d, false, true, false, true);
    powerDown(d);
    return d;
}

// ---- SSP 5.1 (5727-SS6 R5 M1, on a 5364), with every 5.1 licensed
// program bitsavers has: docs/autoinstall.md
ReleaseDefinition release51()
{
    ReleaseDefinition d;
    d.id = "r5.1";
    d.title = "System/36 SSP Release 5.1 (5727-SS6 R5 M1, 5.25-inch)";
    d.release = "5";
    d.modification = "1";
    // 5.1's MSPID refuses any identity but 5363 (8B) or 5364 (8D).
    d.model = "5364";
    d.minimumDiskBytes = 200 * kMegabyte;
    d.stations = {{"0.1", "printer", "CATALOG and the other listings print on the system printer"}};
    // SSP 5.1 reads two-digit years as 19xx and its own date is 031687.
    d.iplDate = "121687";
    d.status = ReleaseStatus::Works;
    d.files = {bits("5363/S36-5.25.zip", "cd78333bc930c5fb1f8d3b2273a9733d725fd38809d3172adf2d90a52d14c8e5", 10278755),
               bits("5_inch/IBM_System_36_5.1_Software1.zip",
                    "5b693eeb37f111a6bf0be88af8055001f744570d0854340d074a2ea89304351b", 7858022),
               bits("5_inch/IBM_System_36_5.1_Software2.zip",
                    "6f59ddf3b80c3a15a0b67f41a88085b1423274128a79f00cb08f22984fb52869", 6382105)};
    d.volumes = {
        {"01", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-01.IMD", ""},
        {"02", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-02.IMD", ""},
        {"05", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-05.IMD", ""},
        {"06", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-06.IMD", ""},
        {"07", "S36-5.25.zip", "S36-5.25/SSP-5.1/SSP51-07.IMD", ""},
        // Only asked for when "Load functional microcode?" is Y.
        {"DSKT12", "S36-5.25.zip", "S36-5.25/MCODE12.IMD", ""},
    };
    // The licensed programs, by the label and volume SSP asks for.  The
    // optional SSP volumes come from the second 5.25-inch set, whose
    // volume 11 reads cleanly (S36-5.25's copy has one unreadable label
    // sector).
    const std::string sw1 = "IBM_System_36_5.1_Software1.zip", sw2 = "IBM_System_36_5.1_Software2.zip";
    for (int v : {2, 3, 4, 7, 8, 9, 10, 11})
        d.volumes.push_back({"5727-SS6, " + std::to_string(v), sw1,
                             fmt::format("5727-SS1_R05M01_FEAT_6006_SSP_{:02}_OF_11.IMD", v), ""});
    const std::vector<VolumeSource> programs = {
        {"5727-UT6, 1", sw2, "5727-UT6_R05M01_FEAT_9049_UTILITIES_01_OF_02.IMD", ""},
        {"5727-UT6, 2", sw2, "5727-UT6_R05M01_FEAT_9049_UTILITIES_02_OF_02.IMD", ""},
        {"5727-RG6, 1", sw1, "5727-RG6_R05M01_RPG_II_01_OF_01.IMD", ""},
        // SSP 5.1 asks for 5727-CB6; the only 5.25-inch COBOL on
        // bitsavers is 5727-CB1 R5 M0, which SSP accepts and installs.
        {"5727-CB6, 1", sw1, "5727-CB1_R05M01_COBOL_01_OF_01.IMD", ""},
        // The copy with BASMRI; Software1's BASIC diskette lacks it.
        {"5727-BA6, 1", "S36-5.25.zip", "S36-5.25/PPBASC.IMD", ""},
        {"5727-WP6, 1", sw2, "5727-WP1_R05M01_FEAT_9049_DISPLAYWRITE36_01_OF_04.IMD", ""},
        {"5727-WP6, 2", sw2, "5727-WP1_R05M01_FEAT_9049_DISPLAYWRITE36_02_OF_04.IMD", ""},
        {"5727-WP6, 3", sw2, "5727-WP1_R05M01_FEAT_9049_DISPLAYWRITE36_03_OF_04.IMD", ""},
        {"5727-WP6, 4", sw2, "5727-WP1_R05M01_FEAT_9049_DISPLAYWRITE36_04_OF_04.IMD", ""},
        {"5727-WP7/FEAT-6067, 1", sw2, "5727-WP1_R05M01_FEAT_6067_ENGLISH_DICT_01_OF_02.IMD", ""},
        {"5727-WP7/FEAT-6067, 2", sw2, "5727-WP1_R05M01_FEAT_6067_ENGLISH_DICT_02_OF_02.IMD", ""},
        {"5727-QU6, 1", sw1, "5727-QU6_R05M01_FEAT_9049_QUERY_36_01_OF_03.IMD", ""},
        {"5727-QU6, 2", sw1, "5727-QU6_R05M01_FEAT_9049_QUERY_36_02_OF_03.IMD", ""},
        {"5727-QU6, 3", sw1, "5727-QU6_R05M01_FEAT_9049_QUERY_36_03_OF_03.IMD", ""},
        {"5727-WS6, 1", sw2, "5727-SS6_R05M01_FEAT_9049_PC_SUPPORT_01_OF_03.IMD", ""},
        {"5727-WS6, 2", sw2, "5727-SS6_R05M01_FEAT_9049_PC_SUPPORT_02_OF_03.IMD", ""},
        {"5727-WS6, 3", sw2, "5727-SS6_R05M01_FEAT_9049_PC_SUPPORT_03_OF_03.IMD", ""},
        {"5727-SS6/FEAT-6144, 1", sw2, "5727-SS1_R05M01_FEAT_6144_TAPE_SUPPORT_01_OF_01.IMD", ""},
        {"5727-SS6/FEAT-6047, 1", sw1, "5727-SS1_R05M01_FEAT_6001_BASE_COMM_01_OF_02.IMD", ""},
        {"5727-SS6/FEAT-6047, 2", sw1, "5727-SS1_R05M01_FEAT_6001_BASE_COMM_02_OF_02.IMD", ""},
    };
    d.volumes.insert(d.volumes.end(), programs.begin(), programs.end());
    // Features with no 5.25-inch diskette, from the 8-inch R5 M0 set.
    // SSP reads both formats; CNFIGSSP checks the volume ID and the
    // files, not the owner field that names the set.
    const std::string z = "S36_R05.zip";
    d.files.push_back(r05Zip());
    d.volumes.push_back({"5727-SS6/FEAT-6090, 1", z, "S36_R05/S36_195_DSPT.IMD", ""});
    d.volumes.push_back({"5727-SS6/FEAT-6050, 1", z, "S36_R05/S36_196_MSRJE.IMD", ""});
    const std::string m0 = "the 8-inch R5 M0 diskette";
    d.programs = {
        program("Additional SSP help text", {"Additional SSP help text"}, {}),
        program("Online information support (reading and printing)", {"Support for reading", "Support for printing"},
                {"Read online information support has been installed",
                 "Print online information support has been installed"}),
        program("IDDU and its online information", {"Interactive data definition", "Online information for IDDU"},
                {"IDDU has been installed", "IDDU online information has been installed"}),
        program("External disk support", {"External disk support"}, {}),
        program("Utilities: DFU, WSU, SEU and its source formats, SDA (5727-UT6)",
                {"Data file utility", "Work station utility", "Source entry utility", "Source formats for SEU",
                 "Screen design aid"},
                {"DFU has been installed", "WSU has been installed", "SEU has been installed",
                 "Source formats for SEU have been installed", "SDA has been installed"}),
        program("RPG II (5727-RG6)", {"RPG II"}, {"RPG has been installed"}),
        substituted(program("COBOL", {"COBOL"}, {"COBOL has been installed"}),
                    "5727-CB1 R5 M0 (owner 5727CB1R590, a 5.25-inch copy in Software1): no R5 M1 COBOL is on bitsavers"),
        program("BASIC and its help facility", {"BASIC  .", "BASIC help facility"},
                {"BASIC has been installed", "BASIC help facility has been installed"}),
        program("DisplayWrite/36 and its online information", {"DisplayWrite/36 (DW/36)", "Online information for DW/36"},
                {"DW/36 has been installed", "DW/36 online information has been installed"}),
        program("DW/36 English dictionary (feature 6067)", {"Feature 6067 - English"}, {}),
        program("Query/36 and its online information (5727-QU6)", {"Query/36 .", "Online information for Query/36"},
                {}),
        program("PC Support/36: shared folders, their online information, organizer (5727-WS6)",
                {"PC Support/36  .", "Shared folders", "Online information for shared", "PC Support/36 organizer"},
                {}),
        program("Tape support (feature 6144)", {"Feature 6144 - Tape support"}, {}),
        program("Communications: base, X.25, extended, asynchronous (feature 6047), with OLPD",
                {"Base communications support", "X.25 support", "Extended communications support",
                 "Asynchronous communications support"},
                {"OLPD for communications has been installed"}),
        substituted(program("MSRJE (feature 6050)", {"MSRJE"}, {}),
                    m0 + " (feature 6004, owner 6004SS1R590): no 5.25-inch copy exists"),
        substituted(program("Display station pass-through (feature 6090)", {"Display Station Pass-Through"}, {}),
                    m0 + " (feature 6079, owner 6079SS1R590): no 5.25-inch copy exists"),
        skipped("Additional SSP support and the multinational character set help (feature 6101)",
                "no 5.25-inch copy; SSP 5.1 does not install the 8-inch R5 M0 one (5360_stage_3/ssp_r5/ADDSSP.IMD)"),
        skipped("3270 device emulation (feature 6003)",
                "no 5.25-inch copy, and the only 8-inch capture (5360_stage_3/ssp_r5/3270EM.IMD) has an "
                "unreadable sector inside EMBSC"),
        skipped("FORTRAN, Assembler, DSU", "bitsavers has them only at Release 7.5, for SSP 7.5"),
        skipped("Business Graphics Utilities/36 (5727-BG1)",
                "bitsavers has only the 1984 8-inch PRPQ 5799-BNW; its MENU BGU fails with SYS-2704"),
        skipped("Personal Services/36", "no bitsavers set holds it"),
        skipped("SSP-ICF (features 6268, 6270, 6272)", "no bitsavers set holds the SSP-ICF feature diskettes"),
        skipped("C&SM, DDM, LAN, PC Support token-ring, Software Distribution Support",
                "no bitsavers set holds them"),
        skipped("POP (5799-BRJ), VASP (feature 6095), 5250 emulation (EEMUL), DW/36 Getting Acquainted",
                "not installed through CNFIGSSP, or no product label to install from"),
    };
    d.iplVolume = "01";
    d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922", "SYS-5518", "SYS-5519", "SYS-5590"};
    d.responders = {{"SYS-5518", "Enter"}, {"SYS-5519", "Enter"}};
    d.steps = generationStart(true);
    // SSP asks for 02, 05, 06 and 07, then stops the machine itself to
    // ask for the IPL from disk.
    finishInstallation(d, "OPER");
    installPrograms(d, "OPER");
    addSnusnuMembers(d, "OPER");
    addApingMember(d);
    checkWithStatusUsers(d);
    addProgramChecks(d, true, true, true, true);
    addLineTypeCheck(d);
    powerDown(d);
    return d;
}

// ---- SSP 5.1 for the 5360 and 5362 (8-inch, 5727-SS1 R5 M1)

// The licensed programs of r5.1-csp: those of r5, whose items and labels SSP
// 5.1 uses on a 5362.  Utilities, RPG II, PC Support/36 and communications are
// at R5 M1; the others exist in 8-inch only at R5 M0.  To leave one out, name
// it in release5Route()'s skips.
void addEightInch51Programs(ReleaseDefinition& d)
{
    const ReleaseDefinition m0 = release5();
    const std::string z = "S36_R05.zip";
    d.files = m0.files;
    d.programs = m0.programs;
    addRange(d, "5727-SS1", z, "S36_R05", 144, 154);
    addRange(d, "5727-UT1", z, "S36_R05", 234, 235);
    addRange(d, "5727-RG1", z, "S36_R05", 236, 236);
    addSet(d, "5727-WS1", z, {"S36_R05/S36_239.IMD", "S36_R05/S36_238.IMD", "S36_R05/S36_237.IMD"});
    addRange(d, "5727-SS1/FEAT-6001", z, "S36_R05", 240, 241);
    for (const char* label : {"5727-CB1", "5727-QU1", "5727-SS1/FEAT-6079",
                              "5727-SS1/FEAT-6004", "5727-SS1/FEAT-6101", "5727-SS1/FEAT-6102"})
        for (const VolumeSource& v : m0.volumes)
            if (v.key.rfind(std::string(label) + ",", 0) == 0) d.volumes.push_back(v);
    for (const char* name : {"COBOL", "Query/36", "Additional SSP support", "Tape support",
                             "Display station pass-through", "MSRJE"})
        for (LicensedProgram& p : d.programs)
            if (p.skipped.empty() && p.name.rfind(name, 0) == 0)
                p.substitution = "the 8-inch R5 M0 diskettes: no 8-inch R5 M1 copy is on bitsavers";
    // CNFIGSSP adds DW/36's online information by itself, and that fails.
    for (LicensedProgram& p : d.programs) {
        if (p.name.rfind("DisplayWrite/36", 0) == 0)
            p = skipped(p.name, "SSP 5.1 stops at SYS-1305 (procedure WPOPMRI not found) with the R5 M0 diskettes");
        else if (p.name.rfind("DW/36", 0) == 0)
            p = skipped(p.name, "needs DisplayWrite/36");
        else if (p.name.rfind("PC Support/36:", 0) == 0) {
            p.name = "PC Support/36: shared folders, their online information, organizer, pass-through (5727-WS1)";
            p.items.push_back("PC Support/36 pass-through");
            p.installedMessages = {"PC Support/36 pass-through has been installed"};
        }
    }
    d.programs.push_back(skipped("PC Support/36 IBM Token-Ring Network support",
                                 "needs LAN communications (5727-LC1), which is not on bitsavers"));
}

// The base of r5.1-csp.  Only the microcode CSP uses it: the native r5.1 is
// the 5.25-inch 5727-SS6 set, which a 5362 does not run.
ReleaseDefinition release51EightInch()
{
    ReleaseDefinition d;
    d.id = "r5.1";
    d.title = "System/36 SSP Release 5.1 (5727-SS1 R5 M1, 8-inch)";
    d.release = "5";
    d.modification = "1";
    d.model = "5362";
    d.minimumDiskBytes = 60 * kMegabyte;
    d.stations = {{"0.1", "printer", "the 8-inch releases print to a system printer at IPL"}};
    d.iplDate = "121687";
    d.volumes = {
        {"01", "S36_R05.zip", "S36_R05/S36_144.IMD", ""},
        {"02", "S36_R05.zip", "S36_R05/S36_145.IMD", ""},
        {"05", "S36_R05.zip", "S36_R05/S36_148.IMD", ""},
        {"06", "S36_R05.zip", "S36_R05/S36_149.IMD", ""},
        {"07", "S36_R05.zip", "S36_R05/S36_150.IMD", ""},
    };
    d.iplVolume = "01";
    d.expectedMessages = {"SYS-3901", "SYS-3904", "SYS-3908", "SYS-3922", "SYS-5518", "SYS-5519", "SYS-5590"};
    d.responders = {{"SYS-5518", "Enter"}, {"SYS-5519", "Enter"}};
    d.steps = generationStart(true);
    finishInstallation(d, "OPER", "MSIPL from disk required");
    addEightInch51Programs(d);
    installPrograms(d, "OPER", "IPL from disk");
    checkWithStatusUsers(d);
    addProgramChecks(d, false, false, false, true);
    return d;
}

// What the menus of a release's customer setup differ in: text on the menu
// and the option chosen.
struct SetupMenu {
    std::string menu;
    std::string option;
};
struct SetupMenus {
    std::string keyboard = "23";   // United States
    std::vector<SetupMenu> beforeLocation;
    std::vector<SetupMenu> afterLocation;
    std::string features = "Configuration Verification - Features Installed";   // empty: not shown
    std::string volumePrefix;      // before DSKT01-03 in the setup diskettes' keys
};

// The 5362's customer setup, answered as a US customer: United States for
// the documentation, the keyboard and the location, the configuration
// confirmed, no feature to install, then the end of the checkout.  The
// setup asks for diskettes 2 and 3 twice, and for diskette 1 at the end.
CspSetup customerSetup(const SetupMenus& menus = {})
{
    CspSetup c;
    c.volume = menus.volumePrefix + "DSKT01";
    c.option = "1000";
    auto choose = [&c](const std::string& menu, const std::string& option, int seconds, const std::string& what) {
        c.steps.push_back(wait(menu, seconds, what));
        c.steps.push_back(command(option, ""));
        c.steps.push_back(press("Enter"));
    };
    auto diskette = [&c, &menus](const std::string& request, const std::string& volume, const std::string& what) {
        c.steps.push_back(wait(request, 1200, what));
        c.steps.push_back(Step{StepKind::InsertVolume, menus.volumePrefix + volume, "", 0, ""});
        c.steps.push_back(press("Enter"));
    };
    choose("DOCUMENTATION GROUP SELECTION MENU", "18", 1800, "testing the 5362 and loading its customer setup");
    choose("Keyboard Character Set Selection", menus.keyboard, 300, "answering Configure-Customize");
    for (const SetupMenu& m : menus.beforeLocation) choose(m.menu, m.option, 300, "");
    choose("Computer Location", "3", 300, "");
    for (const SetupMenu& m : menus.afterLocation) choose(m.menu, m.option, 300, "");
    choose("Is the following configuration list correct", "1", 300, "");
    if (!menus.features.empty()) choose(menus.features, "1", 300, "");
    choose("No Feature will be installed", "1", 300, "");
    diskette("Insert diskette 2.", "DSKT02", "writing the CSP microcode to the fixed disk");
    diskette("Insert diskette 3.", "DSKT03", "");
    diskette("Insert diskette 2.", "DSKT02", "");
    diskette("Insert diskette 3.", "DSKT03", "");
    diskette("Insert diskette 1.", "DSKT01", "ending the customer setup");
    // With a tape drive option 2 is the tape's checkout: no such panel then.
    choose("2. End checkout", "2", 1200, "");
    c.steps.push_back(wait("This ends the SYSTEM/36 Checkout Program", 300));
    return c;
}

// Release 5 and 5.1: the setup diskettes of Release 5.10 (S36_130-132).  The
// zip holds only the first two of Release 5.00.
CspRoute release5Route()
{
    CspRoute r;
    r.volumes = {
        {"DSKT01", "S36_R05.zip", "S36_R05/S36_130_DKST01_1.IMD", ""},
        {"DSKT02", "S36_R05.zip", "S36_R05/S36_131_DSKT02_2.IMD", ""},
        {"DSKT03", "S36_R05.zip", "S36_R05/S36_132_DKT03_3.IMD", ""},
    };
    r.setup = customerSetup();
    r.skips = {{"External disk support", "a 5362 asks for feature 6267, whose diskette is not on bitsavers"}};
    r.diskSizes = {60 * kMegabyte, 120 * kMegabyte};
    return r;
}

// Release 4: its own setup diskettes (S36_094-096), whose storage test takes
// no more than 1024K.  They write the microcode SSP needs, so the Reload does
// not ask about it at the sign-on.
CspRoute release4Route()
{
    CspRoute r;
    r.volumes = {
        {"DSKT01", "S36_R04.zip", "S36_R04/S36_094.IMD", ""},
        {"DSKT02", "S36_R04.zip", "S36_R04/S36_095.IMD", ""},
        {"DSKT03", "S36_R04.zip", "S36_R04/S36_096.IMD", ""},
    };
    SetupMenus menus;
    menus.keyboard = "21";
    menus.beforeLocation = {{"Multinational Character Set Selection", "2"}};
    menus.afterLocation = {{"Extended Input Fields", "1"}};
    menus.features = "Main Storage size";
    r.setup = customerSetup(menus);
    r.microcodeQuestion = false;
    r.mainStorageKb = 1024;
    r.diskSizes = {60 * kMegabyte, 120 * kMegabyte};
    return r;
}

// The setup diskettes of Release 3.00 (S36_028-030), for Releases 3 and 2.
// Their self-test and Release 2's run with at most 1024K.  `prefix` tells
// them from a release's own DSKT02.  With their microcode on the disk the
// Reload does not ask about it at the sign-on.
CspRoute release3Setup(const std::string& prefix)
{
    CspRoute r;
    r.volumes = {
        {prefix + "DSKT01", "S36_R03.zip", "S36_R03/S36_028.IMD", ""},
        {prefix + "DSKT02", "S36_R03.zip", "S36_R03/S36_029.IMD", ""},
        {prefix + "DSKT03", "S36_R03.zip", "S36_R03/S36_030.IMD", ""},
    };
    SetupMenus menus;
    menus.keyboard = "21";
    menus.beforeLocation = {{"Multinational Character Set Selection", "2"}};
    menus.features.clear();
    menus.volumePrefix = prefix;
    r.setup = customerSetup(menus);
    r.mainStorageKb = 1024;
    r.diskSizes = {60 * kMegabyte, 120 * kMegabyte};
    r.microcodeQuestion = false;
    return r;
}

// Release 3 on the 5362: the Reload asks for DSKT02, not the 5360's DSKT24.
ReleaseDefinition release3Csp()
{
    ReleaseDefinition d = release3();
    d.volumes.erase(std::remove_if(d.volumes.begin(), d.volumes.end(),
                                   [](const VolumeSource& v) { return v.key == "DSKT24"; }),
                    d.volumes.end());
    d.files.erase(std::remove_if(d.files.begin(), d.files.end(),
                                 [](const MediaFile& f) { return f.name == "S36_MCODE_DISKT24.IMD"; }),
                  d.files.end());
    CspRoute route = release3Setup("");
    route.status = ReleaseStatus::Blocked;
    route.blockedBy = "a rare stop with SRC 0083 in COBOLC is unexplained";
    return withCsp(d, route);
}

// Release 2 on the 5362: its own setup diskettes offer no customer setup, so
// Release 3's prepare the disk.  SSP reports the two levels (SYS-3922) and
// loads its own DSKT02: S36_1016, the 5362's; S36_1013 is the 5360's.
ReleaseDefinition release2Csp()
{
    ReleaseDefinition d = release2();
    for (MediaFile& f : d.files)
        if (f.name == "S36_1013.IMD")
            f = bits("System/DSKT/S36_1016.IMD", "e85f2c8b70af029b1290a57e6b964c589007998775e58662d26e07ff8377d927",
                     925523);
    for (VolumeSource& v : d.volumes)
        if (v.key == "DSKT02") v.file = "S36_1016.IMD";
    CspRoute r = release3Setup("setup ");
    r.files = {release3().files.front()};   // S36_R03.zip
    r.levelMessage = true;
    return withCsp(d, r);
}

std::vector<ReleaseDefinition> build()
{
    CspRoute r4 = release4Route();
    r4.status = ReleaseStatus::Blocked;
    r4.blockedBy = kNotConfirmed;
    return {release1(),
            release2(),
            release3(),
            release4(),
            release5(),
            release51(),
            release2Csp(),
            release3Csp(),
            withCsp(release4(), r4),
            withCsp(release5(), release5Route()),
            withCsp(release51EightInch(), release5Route())};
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

ReleaseDefinition withCsp(ReleaseDefinition d, const CspRoute& route)
{
    d.id += "-csp";
    d.title += ", microcode 5362";
    d.model = "5362";
    d.cspType = "microcode";
    d.firmware = {"5362"};
    d.mainStorageKb = route.mainStorageKb;
    d.diskSizes = route.diskSizes;
    if (!route.diskSizes.empty())
        d.minimumDiskBytes = *std::min_element(route.diskSizes.begin(), route.diskSizes.end());
    d.setup = route.setup;
    d.status = route.status;
    d.blockedBy = route.blockedBy;
    // A file or volume the base has already is shared.  One that only has the
    // same name is added, and checkDefinition reports it.
    for (const MediaFile& f : route.files) {
        const MediaFile* have = d.file(f.name);
        if (have == nullptr || have->url != f.url || have->sha256 != f.sha256 || have->bytes != f.bytes)
            d.files.push_back(f);
    }
    for (const VolumeSource& v : route.volumes) {
        const VolumeSource* have = d.volume(v.key);
        if (have == nullptr || have->file != v.file || have->member != v.member) d.volumes.push_back(v);
    }
    if (!route.microcodeAnswer.empty())
        for (Step& s : d.steps)
            if (s.kind == StepKind::Answer && s.text == "functional microcode") s.value = route.microcodeAnswer;
    if (!route.microcodeQuestion)
        d.steps.erase(std::remove_if(d.steps.begin(), d.steps.end(),
                                     [](const Step& s) {
                                         return s.kind == StepKind::Answer && s.text == "functional microcode";
                                     }),
                      d.steps.end());
    // The setup wrote microcode, so SSP reports a microcode level error only
    // when that microcode is another release's.
    const auto level = std::find_if(d.steps.begin(), d.steps.end(),
                                    [](const Step& s) { return s.kind == StepKind::WaitScreen && s.text == "SYS-3922"; });
    if (level != d.steps.end() && !route.levelMessage) d.steps.erase(level, level + 2);
    // Enter at the end of CNFIGSSP IPLs the machine from the disk, also where
    // the native CSP returns to the MAIN menu instead (Releases 2 and 3).
    const auto stop = std::find_if(d.steps.begin(), d.steps.end(), [](const Step& s) {
        return s.kind == StepKind::WaitStopped &&
               (s.text == "IPL from disk" || s.text == "Ready for option number or command");
    });
    if (stop != d.steps.end()) {
        d.steps.erase(std::find_if(stop, d.steps.end(), [](const Step& s) { return s.kind == StepKind::IplFromDisk; }));
        d.steps.erase(stop);
    }
    for (const auto& skip : route.skips) {
        const auto p = std::find_if(d.programs.begin(), d.programs.end(),
                                    [&skip](const LicensedProgram& l) { return l.name == skip.first; });
        if (p != d.programs.end()) *p = skipped(skip.first, skip.second);
        else d.programs.push_back(skipped(skip.first, skip.second));
    }
    powerDownMicrocode(d);
    // The microcode CSP runs SSP several times slower than the native one.
    for (std::vector<Step>* steps : {&d.steps, &d.signOn, &d.successCheck, &d.programChecks, &d.shutdown})
        for (Step& s : *steps) s.timeoutSeconds *= 3;
    return d;
}

std::vector<MediaFile> requiredFiles(const ReleaseDefinition& d)
{
    std::vector<MediaFile> files = d.files;
    for (const std::string& item : d.firmware) {
        const firmware::RosImage* image = firmware::findFirmwareItem(item);
        if (image != nullptr && d.file(image->download.name) == nullptr) files.push_back(image->download);
    }
    return files;
}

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

std::vector<const ReleaseDefinition*> workingReleases()
{
    std::vector<const ReleaseDefinition*> working;
    for (const ReleaseDefinition& d : releases())
        if (d.status == ReleaseStatus::Works) working.push_back(&d);
    return working;
}

const char* statusName(ReleaseStatus s) { return s == ReleaseStatus::Works ? "works" : "blocked"; }

const std::vector<std::string>& definitionModels()
{
    static const std::vector<std::string> names = {"5360", "5360-s3", "5362", "5363", "5364", "advanced36"};
    return names;
}

namespace {

// "5727-UT6, 1" -> {"5727-UT6", "1"}; {key, ""} when the key is not of that form.
std::pair<std::string, std::string> splitProgramKey(const std::string& key)
{
    const std::size_t comma = key.rfind(',');
    if (comma == std::string::npos) return {key, ""};
    std::string number = key.substr(comma + 1);
    while (!number.empty() && number.front() == ' ') number.erase(0, 1);
    if (!allDigits(number)) return {key, ""};
    return {key.substr(0, comma), number};
}

// Four hex digits as the engine compares and keys them: upper case.
bool fourHexDigits(const std::string& s)
{
    return s.size() == 4 && s.find_first_not_of("0123456789ABCDEF") == std::string::npos;
}

}  // namespace

bool sameVolumeKey(const std::string& a, const std::string& b)
{
    if (allDigits(a) && allDigits(b)) return std::stol(a) == std::stol(b);
    const auto pa = splitProgramKey(a), pb = splitProgramKey(b);
    if (!pa.second.empty() && !pb.second.empty())
        return lower(pa.first) == lower(pb.first) && std::stol(pa.second) == std::stol(pb.second);
    return lower(a) == lower(b);
}

std::string nextVolumeKey(const std::string& key)
{
    if (allDigits(key)) {
        std::string next = std::to_string(std::stol(key) + 1);
        while (next.size() < key.size()) next.insert(0, "0");
        return next;
    }
    const auto p = splitProgramKey(key);
    if (p.second.empty()) return "";
    return p.first + ", " + std::to_string(std::stol(p.second) + 1);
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
    using configuration::CspTypeTable;
    const bool cspKnown = CspTypeTable::isKnown(d.cspType);
    const bool microcode = cspKnown && CspTypeTable::kindOf(d.cspType) == configuration::CspKind::Microcode;
    if (!cspKnown) problem("unknown csp-type '" + d.cspType + "'");
    else if (!CspTypeTable::supportsModel(d.cspType, d.model))
        problem("csp-type " + d.cspType + " does not run model " + d.model);
    if (d.mainStorageKb != 0 && configuration::ModelTable::isKnown(d.model) &&
        !configuration::ModelTable::isStorageSize(d.model, d.mainStorageKb))
        problem(fmt::format("main storage {}K is not a {} size", d.mainStorageKb, d.model));
    std::set<long long> sizes;
    for (const long long size : d.diskSizes) {
        if (size <= 0 || size < d.minimumDiskBytes) problem(fmt::format("disk size {} is below the minimum", size));
        if (!sizes.insert(size).second) problem(fmt::format("disk size {} is listed twice", size));
    }
    std::set<std::string> items;
    for (const std::string& item : d.firmware) {
        if (firmware::findFirmwareItem(item) == nullptr) problem("unknown firmware item '" + item + "'");
        if (!items.insert(lower(item)).second) problem("firmware item " + item + " is listed twice");
    }
    if (microcode) {
        if (d.diskSizes.empty()) problem("the microcode CSP needs exact disk sizes");
        for (const long long size : d.diskSizes)
            if (size != 30 * kMegabyte && size != 60 * kMegabyte && size != 120 * kMegabyte)
                problem(fmt::format("disk size {} is not 30M, 60M or 120M, the 5362's", size));
        if (d.firmware.empty()) problem("the microcode CSP needs a firmware item");
        if (d.setup.empty() && d.status != ReleaseStatus::Blocked) problem("the microcode CSP needs a setup");
    } else {
        if (!d.firmware.empty()) problem("firmware is for the microcode CSP only");
        if (!d.setup.empty()) problem("a setup is for the microcode CSP only");
    }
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
            if (s.kind == StepKind::PanelLoad || s.kind == StepKind::WaitSrc) {
                if (!microcode) problem(std::string(where) + " needs the microcode CSP");
                if (s.kind == StepKind::PanelLoad && s.text != "1" && s.text != "2" && s.text != "3")
                    problem(std::string(where) + " presses Load with function '" + s.text + "', not 1, 2 or 3");
                if (!fourHexDigits(s.kind == StepKind::PanelLoad ? s.value : s.text))
                    problem(std::string(where) + " needs four upper-case hex digits");
            }
            if ((s.kind == StepKind::WaitScreen || s.kind == StepKind::WaitStopped || s.kind == StepKind::WaitSrc ||
                 s.kind == StepKind::ReadMessages) &&
                s.timeoutSeconds <= 0)
                problem(std::string(where) + " waits without a timeout");
            if ((s.kind == StepKind::WaitScreen || s.kind == StepKind::Answer || s.kind == StepKind::Send ||
                 s.kind == StepKind::TypeAtCursor || s.kind == StepKind::SelectPrograms ||
                 s.kind == StepKind::ReadMessages) && s.text.empty())
                problem(std::string(where) + " has a step with no text");
            if (s.value.find("{date}") != std::string::npos && d.iplDate.empty())
                problem(std::string(where) + " types {date} but the definition has no IPL date");
            // A step that waits for a SYS message would otherwise abort on it.
            if (s.kind == StepKind::WaitScreen && s.text.rfind("SYS-", 0) == 0 &&
                std::find(d.expectedMessages.begin(), d.expectedMessages.end(), s.text) == d.expectedMessages.end())
                problem(std::string(where) + " waits for " + s.text + ", which is not an expected message");
        }
    };
    if (!d.setup.empty()) {
        if (d.volume(d.setup.volume) == nullptr) problem("the setup volume '" + d.setup.volume + "' has no source");
        if (!fourHexDigits(d.setup.option)) problem("the setup option needs four upper-case hex digits");
        if (d.setup.steps.empty()) problem("the setup has no steps");
        checkSteps(d.setup.steps, "the setup");
    }
    checkSteps(d.steps, "a step");
    checkSteps(d.successCheck, "the success check");
    checkSteps(d.signOn, "the sign-on");
    checkSteps(d.programChecks, "the licensed program checks");
    for (const KnownDamage& k : d.knownDamage) {
        const VolumeSource* v = d.volume(k.volume);
        if (v == nullptr || v->allowBadReason.empty())
            problem("known damage on volume " + k.volume + ", which is not a volume with accepted bad sectors");
        if (k.message.empty() || k.text.empty() || k.consequence.empty())
            problem("known damage on volume " + k.volume + " needs a message, a text and a consequence");
    }
    const bool accepted = std::any_of(d.volumes.begin(), d.volumes.end(),
                                      [](const VolumeSource& v) { return !v.allowBadReason.empty(); });
    if (accepted == d.damage.empty()) problem("the summary's damage and the volumes with accepted bad sectors do not agree");
    checkSteps(d.shutdown, "the shutdown");
    bool selects = false;
    for (const Step& s : d.steps) selects = selects || s.kind == StepKind::SelectPrograms;
    std::set<std::string> programNames;
    for (const LicensedProgram& p : d.programs) {
        if (p.name.empty()) problem("a licensed program has no name");
        if (!programNames.insert(p.name).second) problem("licensed program " + p.name + " is listed twice");
        if (p.skipped.empty() && p.items.empty()) problem("licensed program " + p.name + " selects no CNFIGSSP item");
        if (p.skipped.empty() && !selects) problem("licensed program " + p.name + " is installed by no step");
        if (!p.skipped.empty() && !p.substitution.empty())
            problem("licensed program " + p.name + " is skipped but declares a substitution");
    }
    if (d.successCheck.empty()) problem("no success check");
    for (const std::string& m : d.expectedMessages)
        if (m.size() != 8 || m.rfind("SYS-", 0) != 0) problem("expected message '" + m + "' is not SYS-nnnn");
    return problems;
}

}  // namespace sim36::install
