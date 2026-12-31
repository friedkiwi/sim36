#include "Monitor/CommandRegistry.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <utility>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Configuration/IplSourceTable.h"
#include "Configuration/SettingRules.h"
#include "Firmware/FirmwareTable.h"
#include "Host/OperatorIo.h"
#include "Install/ReleaseDefinition.h"
#include "Monitor/CommandLine.h"
#include "Storage/BlankMedia.h"

namespace sim36::monitor {

bool equalsIgnoreCase(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

std::string toLower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

namespace {

// Every command is a verb; the object it acts on comes next, its parameters
// last (docs/command-syntax.md).
const std::vector<Command>& table()
{
    using L = Lifecycle;
    static const std::vector<Command> commands = {
        {"help", L::Any, "session", "help", "show this command list", {"?"}},
        {"quit", L::Any, "session", "quit", "leave the emulator", {"exit"}},
        {"panic", L::Any, "session", "panic", "capture diagnostics and leave the emulator", {}},
        {"do", L::Any, "session", "do <file>", "execute a command file", {}},
        {"show", L::Any, "session", "show <object> ...", "show configuration, devices or machine state (objects below)", {}},
        {"get", L::Any, "session", "get terminal", "show terminal listener settings", {}},
        {"set", L::Any, "session",
         "set machine|station|terminal|line<n>|disk0|diskette0|tape0|panel|csp|<register>|...",
         "change configuration or machine state", {}},
        {"save", L::Any, "session", "save config stdout|<file> [--force] | save snapshot <file> | save main|cs[:c0] <file>",
         "save the configuration, a checkpoint, or guest storage to a file", {}},
        {"load", L::Any, "session",
         "load snapshot <file> | load firmware <model> [--yes] | load main|cs[:c0] <file> <address> | load member <library> <member>",
         "restore a checkpoint, check a ROS file, or fill guest storage", {}},
        {"attach", L::Any, "session", "attach disk0|diskette0|tape0 <path> [mode] | attach tu [address]", "attach media", {}},
        {"detach", L::Any, "session", "detach disk0|diskette0|tape0", "detach media", {"eject"}},
        {"create", L::Any, "session",
         "create disk0 <path> <size> | create diskette0 <path> <type> [sector-bytes] | create tape0 <path> <volid> [owner]",
         "make blank media and attach it (disk 20M 30M 60M 120M 200M; diskette 8 5.25 2D 1)", {}},
        {"extract", L::Any, "session",
         "extract snapshot <file> <section> <out> [--yes] | extract diskette0 <name|id> <file> [text] | "
         "extract lib cs <id> <file> | extract firmware <model> <file>",
         "write part of a checkpoint, a diskette, a library or a ROS copy to a file", {}},
        {"export", L::Machine, "session", "export diskette0 <file.imd> [--yes]", "write the diskette to an ImageDisk file", {}},
        {"fetch", L::Any, "session", "fetch firmware <model>|all [--offline]", "download the IPL ROS files of the hardware CSP", {}},
        {"remove", L::Any, "session", "remove station <id>", "remove a configured station", {}},
        {"disconnect", L::Any, "session", "disconnect station <id> | disconnect client <address:port>",
         "hang up on a station's client, or on one on the station menu", {}},
        {"reset", L::Any, "session", "reset [--yes] | reset station <id>",
         "release the constructed machine, or switch a display off and on", {}},
        {"autoinstall", L::Any, "session", "autoinstall list|media|check <release>|<release> [--yes] ...",
         "download a release from bitsavers and install it on disk0", {}},
        {"savf", L::Any, "session", "savf list <file> | savf inspect <file> <machine> | savf import <file> <machine> [image] [--yes]",
         "show or import the Advanced/36 machines (*M36) in an OS/400 save file", {}},

        {"ipl", L::ConstructsMachine, "execution", "ipl [pause]", "construct, reset, IPL and start", {}},
        {"start", L::Machine, "execution", "start", "resume continuous execution", {}},
        {"stop", L::Machine, "execution", "stop", "stop execution at a safe boundary", {}},
        {"step", L::Machine, "execution", "step [count]", "advance a bounded number of instructions", {}},
        {"wait", L::Machine, "execution", "wait idle [seconds]|<seconds>", "wait for idle or elapsed time", {}},
        {"press", L::Machine, "execution", "press panel load|start|stop|enter|display|select|input <1-4>", "press a control panel key", {}},
        {"clear", L::Machine, "execution", "clear panel|console", "clear the panel's keyed digits or the console log", {}},

        {"trace", L::Any, "inspection", "trace <classes|assist [basic|fortran]|off>", "show or change tracing", {}},
        {"vtoc", L::Machine, "inspection", "vtoc [disk0] [system|user] | vtoc diskette0|tape0",
         "list a volume's table of contents", {}},
        {"dump", L::Machine, "inspection", "dump [cs[:c0]] <address> [length] | dump snapshot <file> [cs[:c0]] <address> [length]",
         "dump guest storage, or a checkpoint's", {}},
        {"findmem", L::Machine, "inspection", "findmem [cs[:c0]] <hex>", "search guest storage", {}},
        {"dis", L::Machine, "inspection", "dis [cs[:c0]] [address] [count] | dis cs module <name|id> [address] [count]",
         "disassemble guest storage or a microcode module on the media", {}},
        {"whereis", L::Machine, "inspection", "whereis [task] [iar]", "name the SSP member at an IAR", {}},

        {"watch", L::Machine, "debug", "watch [cs[:c0]] <address> [length]|wsstate|wscontract [station]|off|list", "watch guest writes", {}},
        {"break", L::Machine, "debug", "break [cs[:c0]] <address> [report]|csp[:c0] src|level|io ...|cpu svc|stop ...|list|clear",
         "manage MSP and CSP breakpoints", {"b"}},
        {"breakm", L::Machine, "debug", "breakm <member> <offset>|list|clear", "manage member-relative breakpoints", {}},
        {"poke", L::Machine, "debug", "poke [cs[:c0]] <address> <bytes|words>", "write guest storage", {}},
        {"patch", L::Machine, "debug", "patch ...", "manage research patches", {}},
        {"boot", L::Machine, "debug", "boot", "run control-storage IPL and read boot record", {}},

        {"read", L::Machine, "device", "read disk0 <sector> [count] | read diskette0 <c> <h> <r> [count] | read <station>",
         "issue a disk (SVC 40) or diskette (SVC 41) read, or take a station's input", {}},
        {"write", L::Machine, "device",
         "write disk0 sector <n> <offset> <hex> | write diskette0 <c> <h> <r> <hex> | write <station> <data>",
         "alter a sector of the image, or issue diskette, workstation or printer output", {}},
        {"rewind", L::Machine, "device", "rewind tape0", "rewind the tape", {}},
        {"space", L::Machine, "device", "space tape0 block|file <n>", "space the tape", {}},
        {"mark", L::Machine, "device", "mark tape0 [n]", "write tape marks", {}},
        {"end", L::Machine, "device", "end <printer>", "end a print job", {}},

        {"type", L::Machine, "workstation", "type console <text>", "type at the console's cursor", {}},
        {"put", L::Machine, "workstation", "put console <row> <col> <text>", "type into the console field at a position", {}},
        {"send", L::Machine, "workstation", "send console <key> | send <station> input <opcode> [hex]",
         "press a console key, or inject a station's input record", {}},
        {"invite", L::Machine, "workstation", "invite <station>", "invite workstation input", {}},

        {"call", L::Machine, "research", "call svc 42|43 <cmd> [len] [unit] | call svc 04 <id> | call ssp ...",
         "issue a supervisor call or an SSP call request", {}},
        {"service", L::Machine, "research", "service timers", "run the native timers that are due", {}},
        {"post", L::Machine, "research",
         "post event|router-key|present-task|present-station|present-unit|hri|aid|smf|"
         "signon-statement|signon-command|console-element|console-message ...",
         "post an event or a queue element to the guest", {}},
        {"tfrm36", L::Machine, "research", "tfrm36 ...", "exercise TFRM36 transfer", {}},
        {"wsqueue", L::Machine, "research", "wsqueue ...", "queue deferred work-station scans", {}},
        {"signonreq", L::Machine, "research", "signonreq ...", "exercise sign-on request state", {}},
        {"signonexp", L::Machine, "research", "signonexp ...", "run sign-on experiments", {}},
        {"xferterm", L::Machine, "research", "xferterm", "enter the task-termination continuation", {}},
        {"termscan", L::Machine, "research", "termscan", "run the task-termination dependency scan", {}},

        {"test", L::Machine, "test", "test cpu|ipl|tape [dir]|tape-svc [dir]",
         "check MSP worked examples, control-storage IPL vectors, the tape backend or tape SVCs", {}},
    };
    return commands;
}

const std::vector<ShowTarget>& targets()
{
    static const std::vector<ShowTarget> shown = {
        {"config", false, "", "the configuration"},
        {"devices", false, "", "the attached media"},
        {"machine", false, "", "the machine definition"},
        {"status", false, "", "whether the machine is constructed and running"},
        {"terminal", false, "", "the terminal listeners"},
        {"stations", false, "", "station definitions and state"},
        {"firmware", false, "[<model>]", "the IPL ROS files and where they are found"},
        {"snapshot", false, "<file> [csp[:c0]|cpu|disk]", "what a checkpoint file holds"},
        {"disk0", true, "[sector <n> [count]|map]", "the volume, raw sectors, or the 21ED drives' writes"},
        {"diskette0", true, "[files|map|modules [name|id]]", "the diskette drive and what its diskette holds"},
        {"tape0", true, "[position|files]", "the tape drive and what its tape holds"},
        {"lib", true, "<name> [count]|cs [id]", "library members or the control storage library"},
        {"cpu", true, "[history|hot ...]", "the MSP registers"},
        {"csp", true, "[history|hot ...]", "the control processor (csp:c0 a controller processor)"},
        {"storage", true, "", "main storage and the volume"},
        {"panel", true, "", "the control panel"},
        {"console", true, "[screen [blocks]|fields]", "the operator console: its log, screen or format table"},
        {"atr", true, "[all]", "address translation registers"},
        {"atrfiles", true, "", "the request blocks' ATR files"},
        {"addrmap", true, "<path> [disp] [read|write]", "how an MSP address resolves"},
        {"ace", true, "<address>|queue <n>", "action control elements"},
        {"iob", true, "<address>", "an I/O block"},
        {"tu", true, "<address>", "a terminal unit block"},
        {"sched", true, "", "scheduler events"},
        {"timers", true, "", "native timers"},
        {"comm", true, "", "the communications lines (SVC 44) and their links"},
        {"actions", true, "", "SVC 0B action-controller coverage"},
        {"tasklist", true, "[current|id|address]", "SSP tasks"},
        {"mapstate", true, "[current|id|address]", "task address mapping"},
        {"sqsstate", true, "[all|address]", "system queue space"},
        {"residency", true, "program <name>|transient <id>", "SSP residency"},
        {"wddqstate", true, "", "#WDDQ state"},
        {"allocchain", true, "<id|address>", "task allocations"},
        {"modules", true, "[active|loaded|name]", "loaded SSP modules"},
        {"modstorage", true, "", "the module storage arena"},
        {"smf", true, "[id|address]", "system measurement"},
        {"workstation", true, "<station> pipeline", "a workstation's path through the controller"},
        {"wsconfig", true, "", "the workstation configuration"},
        {"wsstate", true, "", "workstation sessions"},
        {"tutopology", true, "", "terminal-unit topology"},
        {"wsscan", true, "", "the controller's work-station scan"},
        {"wscontract", true, "[station]", "a workstation's lifecycle contract"},
        {"cptcstate", true, "<id|address> [classify]", "#CPTC state"},
        {"svtubstate", true, "", "#SVTUB decision state"},
    };
    return shown;
}

// Every form that had a noun first, or a noun for a command, and what
// replaced it.  The longest matching entry answers.
const std::vector<OldForm>& oldForms()
{
    static const std::vector<OldForm> forms = {
        {"diskette", "show diskette0"},
        {"diskette insert", "attach diskette0 <image> [ro|rw]"},
        {"diskette eject", "eject diskette0"},
        {"diskette vtoc", "vtoc diskette0"},
        {"diskette files", "show diskette0 files"},
        {"diskette map", "show diskette0 map"},
        {"diskette modules", "show diskette0 modules [name|id]"},
        {"diskette extract", "extract diskette0 <name|id> <file> [text]"},
        {"tape", "show tape0"},
        {"tape load", "attach tape0 <path> [ro|rw|new]"},
        {"tape unload", "eject tape0"},
        {"tape init", "create tape0 <path> <volid>"},
        {"tape position", "show tape0 position"},
        {"tape files", "show tape0 files"},
        {"tape vtoc", "vtoc tape0"},
        {"tape rewind", "rewind tape0"},
        {"tape space", "space tape0 block|file <n>"},
        {"tape mark", "mark tape0 [n]"},
        {"tape wrap", "set tape0 wrap on|off"},
        {"sector", "show disk0 sector <n> [count]"},
        {"sector map", "show disk0 map"},
        {"diskread", "read disk0 <sector> [count]"},
        {"dsktread", "read diskette0 <c> <h> <r> [count]"},
        {"dsktwrite", "write diskette0 <c> <h> <r> <hex>"},
        {"lib", "show lib <name> [count]"},
        {"lib cs", "show lib cs [id]"},
        {"panel", "show panel"},
        {"panel function", "set panel function <1-E>"},
        {"panel key", "set panel key normal|service|manual"},
        {"panel enter", "set panel data <hex>"},
        {"panel clear", "clear panel"},
        {"panel press", "press panel load|start|stop|enter|select|input <1-4>"},
        {"console", "show console"},
        {"console screen", "show console screen [blocks]"},
        {"console fields", "show console fields"},
        {"console clear", "clear console"},
        {"console type", "type console <text>"},
        {"console put", "put console <row> <col> <text>"},
        {"console send", "send console <key>"},
        {"console sysreq", "send console sysreq"},
        {"console attn", "send console attn"},
        {"snapshot", "show snapshot <file>"},
        {"snapshot save", "save snapshot <file>"},
        {"snapshot load", "load snapshot <file>"},
        {"snapshot dump", "dump snapshot <file> [cs] <address> [length]"},
        {"snapshot extract", "extract snapshot <file> <section> <out>"},
        {"firmware", "show firmware [<model>]"},
        {"firmware fetch", "fetch firmware <model>|all"},
        {"firmware load", "load firmware <model>"},
        {"firmware extract", "extract firmware <model> <file>"},
        {"loadfile", "load main <file> <address>"},
        {"loadfile cs", "load cs <file> <address>"},
        {"savemain", "save main <file>"},
        {"savemain cs", "save cs <file>"},
        {"listener-auto-signon", "set machine listener-auto-signon on|off"},
        {"stations", "show stations"},
        {"addrmap", "show addrmap <path> [disp] [read|write]"},
        {"ace", "show ace <address>|queue <n>"},
        {"iob", "show iob <address>"},
        {"tu", "show tu <address>"},
        {"tub", "show tu <address>"},
        {"sched", "show sched"},
        {"timers", "show timers"},
        {"timers service", "service timers"},
        {"comm", "show comm"},
        {"actions", "show actions"},
        {"tasklist", "show tasklist [current|id|address]"},
        {"mapstate", "show mapstate [current|id|address]"},
        {"sqsstate", "show sqsstate [all|address]"},
        {"residency", "show residency program|transient ..."},
        {"wddqstate", "show wddqstate"},
        {"allocchain", "show allocchain <id|address>"},
        {"modules", "show modules [active|loaded|name]"},
        {"modstorage", "show modstorage"},
        {"tutopology", "show tutopology"},
        {"cptcstate", "show cptcstate <id|address> [classify]"},
        {"svtubstate", "show svtubstate"},
        {"wsscan", "show wsscan"},
        {"wsstate", "show wsstate"},
        {"wsstate watch", "watch wsstate"},
        {"wsstate clear", "watch off"},
        {"wscontract", "show wscontract [station]"},
        {"wscontract watch", "watch wscontract [station]"},
        {"wscontract trace", "trace wscontract <station> on|off"},
        {"wscontract clear", "watch off"},
        {"wsconfig", "show wsconfig"},
        {"wsconfig set", "set wsconfig <id> message-session|physical"},
        {"wsoutput", "set station <station> render|invite-read <mode>"},
        {"wswrite", "write <station> <data>"},
        {"wsformat", "write <station> format [sector] [count]"},
        {"wsread", "read <station>"},
        {"wsinput", "send <station> input <opcode> [hex]"},
        {"wsinvite", "invite <station>"},
        {"wsioch", "call svc 42|43 <cmd> [len] [unit]"},
        {"prtwrite", "write <printer> <data>"},
        {"prtend", "end <printer>"},
        {"smf", "show smf [id|address]"},
        {"smf size1", "post smf size1"},
        {"smf size5", "post smf size5"},
        {"smf start", "post smf start"},
        {"smf retrieve", "post smf retrieve"},
        {"smf stop", "post smf stop"},
        {"wspost", "post event <task> <type> [ublk]"},
        {"postrk", "post router-key <task> <key> [ublk]"},
        {"wspresent", "post present-task <task> [ublk]"},
        {"wspresentst", "post present-station <station>"},
        {"wspresentws", "post present-unit <ublk>"},
        {"wshri", "post hri <station>"},
        {"wsaid", "post aid [station] [both|byte|interrupt]"},
        {"wsaid configure", "set wsaid exact|configured|deferred|off"},
        {"wsoc", "set wsoc <station> active|inactive"},
        {"wsuser", "set wsuser <station> <name>"},
        {"wsattach", "attach tu [address]"},
        {"signonstmt", "post signon-statement [address]"},
        {"signoncmd", "post signon-command [address]"},
        {"consoleelem", "post console-element [address]"},
        {"consolemsg", "post console-message <task> <type>"},
        {"callssp", "call ssp ..."},
        {"xferid", "call svc 04 <id>"},
        {"selftest", "test cpu"},
        {"conformance", "test ipl"},
        {"tapetest", "test tape [dir]"},
        {"tapesvc", "test tape-svc [dir]"},
    };
    return forms;
}

}  // namespace

const std::vector<Command>& CommandRegistry::all() { return table(); }
const std::vector<ShowTarget>& CommandRegistry::showTargets() { return targets(); }
const std::vector<OldForm>& CommandRegistry::removedForms() { return oldForms(); }

std::string CommandRegistry::removedFormMessage(const std::vector<std::string>& a)
{
    if (a.empty()) return {};
    const std::string one = toLower(a[0]);
    const std::string two = a.size() > 1 ? one + " " + toLower(a[1]) : one;
    const OldForm* best = nullptr;
    for (const OldForm& f : oldForms()) {
        if (two == f.words) {
            best = &f;
            break;
        }
        if (one == f.words) best = &f;
    }
    // `cs:c0` names a controller processor's control storage where `cs` names the CSP's.
    if (best != nullptr && a.size() > 1 && toLower(a[1]).rfind("cs:", 0) == 0 && (one == "loadfile" || one == "savemain"))
        return removedFormMessage({one, "cs"});
    return best == nullptr ? std::string() : fmt::format("{}: use '{}'", best->words, best->replacement);
}

std::string CommandRegistry::unknownCommandMessage(const std::vector<std::string>& a)
{
    const std::string removed = removedFormMessage(a);
    if (!removed.empty()) return removed;
    const std::string verb = a.empty() ? std::string() : toLower(a[0]);
    if (verb == "power")
        return "unknown command 'power'; use 'reset' to release a constructed machine and 'ipl' to construct one";
    if (verb == "run" || verb == "go" || verb == "halt" || verb == "live" || verb == "bg")
        return "unknown command '" + a[0] + "'; use ipl/start/stop, step N, wait idle, or show status";
    if (verb == "security")
        return "'security' has been removed; 'security on' is now 'set machine listener-auto-signon off'";
    return "unknown command '" + (a.empty() ? std::string() : a[0]) + "' - try help";
}

const Command* CommandRegistry::find(const std::string& name)
{
    for (const Command& c : table()) {
        if (equalsIgnoreCase(name, c.name)) return &c;
        for (const char* alias : c.aliases)
            if (equalsIgnoreCase(name, alias)) return &c;
    }
    return nullptr;
}

std::vector<std::string> CommandRegistry::canonicalize(std::vector<std::string> tokens)
{
    if (tokens.empty()) return tokens;
    const Command* c = find(tokens[0]);
    if (c == nullptr || equalsIgnoreCase(tokens[0], c->name)) return tokens;
    tokens[0] = c->name;
    return tokens;
}

bool CommandRegistry::isMachineShowTarget(const std::string& target)
{
    for (const ShowTarget& t : targets())
        if (t.machine && equalsIgnoreCase(target, t.name)) return true;
    // `csp:<address>`, a controller processor.
    return target.size() > 4 && equalsIgnoreCase(target.substr(0, 4), "csp:");
}

bool CommandRegistry::isShowTarget(const std::string& target)
{
    for (const ShowTarget& t : targets())
        if (equalsIgnoreCase(target, t.name)) return true;
    return isMachineShowTarget(target);
}

CommandRegistry::Completion CommandRegistry::complete(const std::vector<std::string>& preceding)
{
    Completion out;
    auto words = [&out](std::initializer_list<const char*> ws) {
        for (const char* w : ws) out.words.push_back(w);
    };
    // The rows of a table, in alphabetical order.
    auto sorted = [&out](std::vector<std::string> names) {
        std::sort(names.begin(), names.end());
        out.words.insert(out.words.end(), names.begin(), names.end());
    };
    if (preceding.empty()) {
        // `eject` and `exit` are offered; the one-letter aliases are not.
        for (const Command& c : table()) {
            out.words.push_back(c.name);
            for (const char* alias : c.aliases)
                if (std::string(alias).size() > 1) out.words.push_back(alias);
        }
        return out;
    }
    const Command* command = find(preceding[0]);
    if (command == nullptr) return out;
    const std::string verb = command->name;
    const std::size_t pos = preceding.size();  // index of the word being completed
    auto at = [&preceding](std::size_t i, const char* w) {
        return i < preceding.size() && equalsIgnoreCase(preceding[i], w);
    };

    auto firmwareItems = [&out] {
        for (const firmware::RosImage& r : firmware::rosImages()) out.words.push_back(r.model);
    };

    if (verb == "show" && pos == 1) {
        for (const ShowTarget& t : targets()) out.words.push_back(t.name);
        words({"csp:c0"});
    } else if (verb == "show") {
        if (pos == 2 && (at(1, "cpu") || at(1, "csp") || at(1, "csp:c0"))) words({"history", "hot"});
        else if (pos == 2 && at(1, "disk0")) words({"sector", "map"});
        else if (pos == 2 && at(1, "diskette0")) words({"files", "map", "modules"});
        else if (pos == 2 && at(1, "tape0")) words({"position", "files"});
        else if (pos == 2 && at(1, "lib")) words({"cs"});
        else if (pos == 2 && at(1, "console")) words({"screen", "fields"});
        else if (pos == 3 && at(1, "console") && at(2, "screen")) words({"blocks"});
        else if (pos == 2 && at(1, "atr")) words({"all"});
        else if (pos == 2 && at(1, "ace")) words({"queue"});
        else if (pos == 2 && at(1, "addrmap")) words({"direct", "xr1", "xr2", "iar"});
        else if ((pos == 3 || pos == 4) && at(1, "addrmap")) words({"read", "write"});
        else if (pos == 2 && (at(1, "tasklist") || at(1, "mapstate"))) words({"current"});
        else if (pos == 2 && at(1, "sqsstate")) words({"all"});
        else if (pos == 2 && at(1, "modules")) words({"active", "loaded"});
        else if (pos == 2 && at(1, "residency")) words({"program", "transient"});
        else if (pos == 3 && at(1, "cptcstate")) words({"classify"});
        else if (pos == 3 && at(1, "workstation")) words({"pipeline"});
        else if (pos == 2 && at(1, "firmware")) firmwareItems();
        else if (pos == 2 && at(1, "snapshot")) out.paths = true;
        else if (pos == 3 && at(1, "snapshot")) words({"csp", "csp:c0", "cpu", "disk"});
    } else if (verb == "get" && pos == 1) {
        words({"terminal"});
    } else if (verb == "set") {
        if (pos == 1) {
            words({"machine", "station", "terminal", "autoinstall", "firmware", "disk0", "diskette0", "tape0",
                   "line1", "line2", "line3", "line4", "line5", "line6", "line7", "line8",
                   "iar", "xr1", "xr2", "arr", "psr", "pxr1", "pxr2", "pdir", "piar",
                   "wr4", "wr5", "wr6", "wr7", "csp", "csp:c0", "panel", "wsconfig", "wsaid", "wsoc", "wsuser"});
        } else if (at(1, "panel") && pos == 2) {
            words({"function", "key", "data"});
        } else if (at(1, "panel") && pos == 3 && at(2, "key")) {
            words({"normal", "service", "manual"});
        } else if (at(1, "disk0") && pos == 2) {
            words({"overlay", "readonly", "writable"});
        } else if (at(1, "diskette0") && pos == 2) {
            words({"readonly", "writable"});
        } else if (at(1, "tape0") && pos == 2) {
            words({"readonly", "writable", "wrap"});
        } else if (at(1, "tape0") && pos == 3 && at(2, "wrap")) {
            words({"on", "off"});
        } else if (at(1, "wsconfig") && pos == 3) {
            words({"message-session", "physical"});
        } else if (at(1, "wsaid") && pos == 2) {
            words({"exact", "configured", "deferred", "off"});
        } else if (at(1, "wsoc") && pos == 3) {
            words({"active", "inactive"});
        } else if ((at(1, "csp") || at(1, "csp:c0")) && pos == 2) {
            words({"mar", "bar", "symbols"});
            for (int lsr = 0; lsr < 0x40; ++lsr) out.words.push_back(fmt::format("lsr{:02X}", lsr));
        } else if (at(1, "machine") && pos == 2) {
            words({"model", "storage", "csp-type", "csp-attachments", "task-work-area", "host-model", "host-processor-model",
                   "host-processor-feature", "ipl-type", "ipl-source", "ipl-option",
                   "listener-auto-signon", "signon-use-router", "signon-statement",
                   "signon-request", "signon-router-key", "ws-interactive"});
        } else if (at(1, "machine") && pos == 3 &&
                   (at(2, "listener-auto-signon") || at(2, "signon-use-router") ||
                    at(2, "signon-statement") || at(2, "signon-request") || at(2, "ws-interactive"))) {
            words({"on", "off"});
        } else if (at(1, "machine") && pos == 3 && at(2, "model")) {
            out.words = configuration::ModelTable::known();
            words({"auto"});
        } else if (at(1, "machine") && pos == 3 && at(2, "storage")) {
            words({"default"});
        } else if (at(1, "machine") && pos == 3 && at(2, "csp-attachments")) {
            sorted(configuration::CspAttachmentTable::known());
        } else if (at(1, "machine") && pos == 3 && at(2, "csp-type")) {
            for (const std::string& t : configuration::CspTypeTable::known()) out.words.push_back(t);
        } else if (at(1, "machine") && pos == 3 && at(2, "ipl-type")) {
            for (const auto& t : configuration::IplSourceTable::types()) out.words.push_back(t.name);
            sorted(std::exchange(out.words, {}));
        } else if (at(1, "machine") && pos == 3 && at(2, "ipl-source")) {
            for (const auto& s : configuration::IplSourceTable::choices()) out.words.push_back(s.name);
        } else if (at(1, "station") && pos == 2) {
            words({"default"});
        } else if (at(1, "station") && pos == 3) {
            words({"role", "device-code", "access", "listen", "output", "paper", "signon-at-ipl", "render", "invite-read"});
        } else if (at(1, "station") && pos == 4 && at(3, "access")) {
            words({"gui", "multiplex", "listener", "default"});
        } else if (at(1, "station") && pos == 4 && at(3, "role")) {
            sorted(configuration::StationConfig::roles());
        } else if (at(1, "station") && pos == 4 && at(3, "render")) {
            words({"passthrough", "wtd", "write-only-message"});
        } else if (at(1, "station") && pos == 4 && at(3, "invite-read")) {
            words({"20", "21"});
        } else if (at(1, "station") && pos == 4 && at(3, "signon-at-ipl")) {
            words({"on", "off"});
        } else if (at(1, "station") && pos == 4 && at(3, "output")) {
            sorted(configuration::settings::printerOutputNames());
        } else if (at(1, "station") && pos == 4 && at(3, "paper")) {
            sorted(configuration::settings::printerPapers());
        } else if (at(1, "station") && pos == 5 && at(3, "output") &&
                   configuration::settings::outputTakesPath(toLower(preceding[4]))) {
            out.paths = true;
        } else if (pos == 2 && preceding.size() > 1 && commLineNumber(preceding[1]) != 0) {
            words({"sdlc", "none", "snusnu", "snusnu-token", "snusnu-ca-file", "snusnu-cp", "snusnu-partner"});
        } else if (pos == 3 && preceding.size() > 2 && commLineNumber(preceding[1]) != 0 &&
                   at(2, "snusnu-ca-file")) {
            words({"default"});
            out.paths = true;
        } else if (pos == 3 && preceding.size() > 2 && commLineNumber(preceding[1]) != 0 &&
                   at(2, "snusnu")) {
            words({"on", "off", "wss://"});
        } else if (pos == 3 && preceding.size() > 2 && commLineNumber(preceding[1]) != 0 &&
                   at(2, "snusnu-token")) {
            words({"env:", "file:", "none"});
        } else if (pos == 3 && preceding.size() > 2 && commLineNumber(preceding[1]) != 0 &&
                   at(2, "snusnu-partner")) {
            words({"default", "none"});
        } else if (at(1, "autoinstall") && pos == 2) {
            words({"cache"});
        } else if (at(1, "autoinstall") && pos == 3 && at(2, "cache")) {
            words({"default"});
            out.paths = true;
        } else if (at(1, "firmware") && pos == 2) {
            firmwareItems();
        } else if (at(1, "firmware") && pos == 3) {
            words({"default"});
            out.paths = true;
        } else if (at(1, "terminal") && pos == 2) {
            words({"gui", "multiplex", "twx1"});
        } else if (at(1, "terminal") && at(2, "gui") && pos == 3) {
            words({"on", "off", "default"});
        } else if (at(1, "terminal") && at(2, "twx1") && pos == 3) {
            words({"0", "1", "2", "3", "4", "5", "6", "7"});
        } else if (at(1, "terminal") && at(2, "twx1") && pos == 4) {
            words({"listen", "off"});
        } else if (at(1, "terminal") && at(2, "multiplex") && pos == 3) {
            words({"on", "off", "listen"});
        }
    } else if (verb == "save") {
        if (pos == 1) words({"config", "snapshot", "main", "cs", "cs:c0"});
        else if (pos == 2) { if (at(1, "config")) words({"stdout"}); out.paths = true; }
        else if (pos == 3 && at(1, "config")) words({"--force"});
    } else if (verb == "load") {
        if (pos == 1) words({"snapshot", "firmware", "main", "cs", "cs:c0", "member"});
        else if (pos == 2 && at(1, "firmware")) firmwareItems();
        else if (pos == 2 && !at(1, "member")) out.paths = true;
        else if (pos == 3 && at(1, "firmware")) words({"--yes"});
    } else if (verb == "extract") {
        if (pos == 1) words({"snapshot", "diskette0", "lib", "firmware"});
        else if (at(1, "snapshot")) {
            if (pos == 2 || pos == 4) out.paths = true;
            else if (pos == 3) words({"disk0", "diskette0", "tape0", "tape0.file"});
            else if (pos == 5) words({"--yes"});
        } else if (at(1, "diskette0")) {
            if (pos == 3) out.paths = true;
            else if (pos == 4) words({"text"});
        } else if (at(1, "lib")) {
            if (pos == 2) words({"cs"});
            else if (pos == 4) out.paths = true;
        } else if (at(1, "firmware")) {
            if (pos == 2) firmwareItems();
            else if (pos == 3) out.paths = true;
        }
    } else if (verb == "fetch") {
        if (pos == 1) words({"firmware"});
        else if (pos == 2) { firmwareItems(); words({"all"}); }
        else if (pos == 3) words({"--offline"});
    } else if (verb == "dump") {
        if (pos == 1) words({"cs", "cs:c0", "snapshot"});
        else if (pos == 2 && at(1, "snapshot")) out.paths = true;
        else if (pos == 3 && at(1, "snapshot")) words({"cs", "cs:c0"});
    } else if (verb == "do") {
        if (pos == 1) out.paths = true;
    } else if (verb == "attach") {
        if (pos == 1) words({"disk0", "diskette0", "tape0"});
        else if (pos == 2) out.paths = true;
    } else if (verb == "create") {
        if (pos == 1) words({"disk0", "diskette0", "tape0"});
        else if (pos == 2) out.paths = true;
        else if (pos == 3 && at(1, "disk0")) out.words = storage::BlankMedia::diskSizes();
        else if (pos == 3 && at(1, "diskette0")) words({"8", "5.25", "2D", "1"});
        else if (pos == 4 && at(1, "diskette0") && !at(3, "--yes")) words({"256", "512", "1024", "--yes"});
        else if (pos == 4 || pos == 5) words({"--yes"});
    } else if (verb == "export") {
        if (pos == 1) words({"diskette0"});
        else if (pos == 2) out.paths = true;
        else if (pos == 3) words({"--yes"});
    } else if (verb == "detach" && pos == 1) {
        words({"disk0", "diskette0", "tape0"});
    } else if (verb == "remove" && pos == 1) {
        words({"station"});
    } else if (verb == "disconnect" && pos == 1) {
        words({"client", "station"});
    } else if (verb == "autoinstall") {
        if (pos == 1) {
            words({"list", "media", "check"});
            for (const install::ReleaseDefinition* d : install::workingReleases()) out.words.push_back(d->id);
        } else if (at(1, "media") || at(1, "check")) {
            if (pos == 2)
                for (const install::ReleaseDefinition* d : install::workingReleases()) out.words.push_back(d->id);
        } else if (!at(1, "list")) {
            words({"--yes", "--offline", "--download-only", "--verbose"});
        }
    } else if (verb == "savf") {
        if (pos == 1) words({"list", "inspect", "import"});
        else if (pos == 2 || (pos == 4 && at(1, "import"))) out.paths = true;
        else if (pos == 5 && at(1, "import")) words({"--yes"});
    } else if (verb == "reset" && pos == 1) {
        words({"--yes", "station"});
    } else if (verb == "ipl" && pos == 1) {
        words({"pause"});
    } else if (verb == "wait" && pos == 1) {
        words({"idle"});
    } else if (verb == "trace" && pos == 1) {
        words({"off", "workstation", "csp", "csp:c0", "msp", "io", "history", "disk", "ws", "src", "wscontract"});
    } else if (verb == "watch" && pos == 1) {
        words({"off", "list", "cs", "cs:c0", "wsstate", "wscontract"});
    } else if (verb == "break" && pos == 1) {
        words({"list", "clear", "cs", "cs:c0", "csp", "csp:c0", "cpu"});
    } else if (verb == "break" && pos == 2 && at(1, "clear")) {
        words({"cs", "cs:c0", "csp", "csp:c0", "cpu"});
    } else if (verb == "break" && pos == 2 && at(1, "cpu")) {
        words({"svc", "stop"});
    } else if (verb == "break" && pos == 2 && (at(1, "csp") || at(1, "csp:c0"))) {
        words({"src", "level", "io"});
    } else if (verb == "breakm" && pos == 1) {
        words({"list", "clear"});
    } else if ((verb == "dis" || verb == "poke" || verb == "findmem") && pos == 1) {
        words({"cs", "cs:c0"});
    } else if (verb == "dis" && pos == 2 && at(1, "cs")) {
        words({"module"});
    } else if (verb == "vtoc") {
        if (pos == 1) words({"disk0", "diskette0", "tape0", "system", "user"});
        else if (pos == 2 && at(1, "disk0")) words({"system", "user"});
    } else if (verb == "press") {
        if (pos == 1) words({"panel"});
        else if (pos == 2) words({"load", "start", "stop", "enter", "display", "select", "input"});
        else if (pos == 3 && at(2, "input")) words({"1", "2", "3", "4"});
    } else if (verb == "clear" && pos == 1) {
        words({"panel", "console"});
    } else if (verb == "read" && pos == 1) {
        words({"disk0", "diskette0", "console"});
    } else if (verb == "write") {
        if (pos == 1) words({"disk0", "diskette0", "console"});
        else if (pos == 2 && at(1, "disk0")) words({"sector"});
        else if (pos == 2 && !at(1, "diskette0")) words({"demo", "query", "format"});
    } else if ((verb == "rewind" || verb == "space" || verb == "mark") && pos == 1) {
        words({"tape0"});
    } else if (verb == "space" && pos == 2) {
        words({"block", "file"});
    } else if ((verb == "type" || verb == "put" || verb == "send" || verb == "invite") && pos == 1) {
        words({"console"});
    } else if (verb == "send" && pos == 2) {
        if (at(1, "console")) words({"Enter", "Clear", "Help", "RollUp", "RollDown", "sysreq", "attn"});
        words({"input"});
    } else if (verb == "call") {
        if (pos == 1) words({"svc", "ssp"});
        else if (pos == 2 && at(1, "svc")) words({"04", "42", "43"});
    } else if (verb == "service" && pos == 1) {
        words({"timers"});
    } else if (verb == "post") {
        if (pos == 1)
            words({"event", "router-key", "present-task", "present-station", "present-unit", "hri", "aid", "smf",
                   "signon-statement", "signon-command", "console-element", "console-message"});
        else if (pos == 2 && at(1, "smf")) words({"size1", "size5", "start", "retrieve", "stop"});
    } else if (verb == "test") {
        if (pos == 1) words({"cpu", "ipl", "tape", "tape-svc"});
        else if (pos == 2 && (at(1, "tape") || at(1, "tape-svc"))) out.paths = true;
    }
    return out;
}

// The form and what it does; a long form puts that on the next line.
static void printHelpLine(const std::string& form, const std::string& about)
{
    constexpr std::size_t kColumn = 42;
    if (about.empty()) host::print("  {}\n", form);
    else if (form.size() <= kColumn) host::print("  {:<42} {}\n", form, about);
    else host::print("  {}\n  {:<42} {}\n", form, "", about);
}

void CommandRegistry::printHelp()
{
    // Groups are printed in order of first appearance, as the reference
    // emulator's GroupBy does.
    std::vector<std::string> groups;
    for (const Command& c : table()) {
        bool seen = false;
        for (const std::string& g : groups) if (g == c.group) { seen = true; break; }
        if (!seen) groups.push_back(c.group);
    }
    for (const std::string& group : groups) {
        host::print("{}:\n", group);
        for (const Command& c : table()) {
            if (group != c.group) continue;
            std::string aliases;
            if (!c.aliases.empty()) {
                aliases = " (alias: ";
                for (std::size_t i = 0; i < c.aliases.size(); ++i) {
                    if (i != 0) aliases += ", ";
                    aliases += c.aliases[i];
                }
                aliases += ")";
            }
            // One line for each form; the summary goes with the first.
            const std::string usage = c.usage;
            std::string about = c.summary + aliases;
            for (std::size_t at = 0; at < usage.size();) {
                const std::size_t bar = std::min(usage.find(" | ", at), usage.size());
                printHelpLine(usage.substr(at, bar - at), about);
                about.clear();
                at = bar + 3;
            }
        }
        host::print("\n");
    }
    host::print("show:\n");
    for (const ShowTarget& t : targets())
        printHelpLine(fmt::format("show {}{}{}", t.name, t.arguments[0] == '\0' ? "" : " ", t.arguments), t.summary);
    host::print("\n");
    printLexerRules();
}

void CommandRegistry::printLexerRules()
{
    host::print(
        "command line:\n"
        "  # at the start of a line, or ; anywhere outside quotes, starts a comment.\n"
        "  'single' or \"double\" quotes group words with spaces; '' is an empty argument.\n"
        "  Outside quotes a backslash escapes only \\ ' \" ; or a space; before any\n"
        "  other character it is kept, as in C:\\Users\\op\\a.snap.\n"
        "  Inside double quotes a backslash escapes only \\ and \"; inside single\n"
        "  quotes nothing is special. A UNC path: '\\\\server\\share\\a.img'.\n"
        "\n");
}

int CommandRegistry::commLineNumber(const std::string& word)
{
    const std::string w = toLower(word);
    if (w.size() != 5 || w.compare(0, 4, "line") != 0) return 0;
    const int n = w[4] - '0';
    return n >= configuration::CommLineConfig::kFirstLine && n <= configuration::CommLineConfig::kLastLine ? n : 0;
}

bool CommandRegistry::carriesSecret(const std::vector<std::string>& a)
{
    if (a.size() < 4 || !equalsIgnoreCase(a[0], "set") || commLineNumber(a[1]) == 0 ||
        !equalsIgnoreCase(a[2], "snusnu-token"))
        return false;
    const std::string& v = a[3];
    return !(configuration::CommLineConfig::isTokenReference(v) || equalsIgnoreCase(v, "none"));
}

bool CommandRegistry::carriesSecret(const std::string& line)
{
    try {
        return carriesSecret(CommandLine::tokenize(line));
    } catch (const std::exception&) {
        // Unparsable: it will not run, but it may still hold a credential.
        return line.find("snusnu-token") != std::string::npos;
    }
}

std::string CommandRegistry::redactCommandLine(const std::string& line)
{
    if (!carriesSecret(line)) return line;
    std::vector<std::string> a;
    try {
        a = CommandLine::tokenize(line);
    } catch (const std::exception&) {
        return "(router credential not shown)";
    }
    return a[0] + " " + a[1] + " " + a[2] + " ********";
}

bool CommandRegistry::isSetting(const std::vector<std::string>& a)
{
    if (a.size() < 2) return false;
    const std::string verb = toLower(a[0]);
    const std::string object = toLower(a[1]);
    const bool drive = object == "disk0" || object == "diskette0" || object == "tape0";
    if (verb == "attach" || verb == "detach") return drive;
    if (verb == "remove") return object == "station";
    if (verb != "set") return false;
    // These reach the running machine, not its definition.
    if (object == "tape0" && a.size() > 2 && equalsIgnoreCase(a[2], "wrap")) return false;
    if (object == "station" && a.size() > 3 &&
        (equalsIgnoreCase(a[3], "render") || equalsIgnoreCase(a[3], "invite-read")))
        return false;
    return drive || object == "machine" || object == "station" || object == "terminal" || object == "autoinstall" ||
           object == "firmware" || commLineNumber(object) != 0;
}

bool CommandRegistry::isHostControl(const std::vector<std::string>& a)
{
    if (a.empty()) return true;
    const std::string verb = toLower(a[0]);
    const std::string object = a.size() > 1 ? toLower(a[1]) : "";
    // It changes a station the guest thread is driving.
    if (verb == "reset" && object == "station") return false;
    if (verb == "quit" || verb == "panic" || verb == "help" || verb == "do" || verb == "reset" || verb == "start" ||
        verb == "stop" || verb == "wait" || verb == "ipl" || verb == "get" || verb == "create" ||
        verb == "autoinstall" || verb == "savf" || verb == "fetch" || verb == "disconnect")
        return true;
    if (verb == "save") return object == "config" || object == "snapshot";
    // `extract snapshot` reads only the file, and may ask before replacing
    // its output: it stays on the monitor thread like `create`.
    if (verb == "load" || verb == "extract") return object == "snapshot" || object == "firmware";
    // Ordinary trace-category changes only update an atomic logging mask.
    // Keep them off the guest-thread command queue: queueing rings the same
    // doorbell as a terminal and can otherwise advance a pending workstation
    // transition.  The three trace forms below touch guest-owned structures and
    // must still be marshalled at a safe instruction boundary.
    if (verb == "trace")
        return object != "workstation" && object != "wscontract" && object != "member";
    if (verb == "show")
        return object == "config" || object == "machine" || object == "status" || object == "terminal" ||
               object == "firmware" || object == "snapshot";
    if (verb == "set") return object == "terminal" || object == "autoinstall" || object == "firmware";
    return false;
}

}  // namespace sim36::monitor
