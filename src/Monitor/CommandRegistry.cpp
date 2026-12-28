#include "Monitor/CommandRegistry.h"

#include <cctype>
#include <cstdio>
#include <initializer_list>
#include <string>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Firmware/FirmwareTable.h"
#include "Install/ReleaseDefinition.h"
#include "Monitor/CommandLine.h"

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

const std::vector<Command>& table()
{
    using L = Lifecycle;
    static const std::vector<Command> commands = {
        {"help", L::Any, "session", "help", "show this command list", {"?"}},
        {"quit", L::Any, "session", "quit", "leave the emulator", {"exit"}},
        {"panic", L::Any, "session", "panic", "capture diagnostics and leave the emulator", {}},
        {"do", L::Any, "session", "do <file>", "execute a command file", {}},
        {"show", L::Any, "session", "show config|devices|machine|status|terminal|...", "show configuration or machine state", {}},
        {"save", L::Any, "session", "save config stdout|<file> [--force]", "save a replayable configuration", {}},
        {"get", L::Any, "session", "get terminal", "show terminal listener settings", {}},
        {"set", L::Any, "session", "set machine|station|terminal|line<n>|csp|...", "change configuration or machine state", {}},
        {"attach", L::Any, "session", "attach <device> <path> [mode]", "attach media", {}},
        {"detach", L::Any, "session", "detach <device>", "detach media", {}},
        {"create", L::Any, "session", "create disk0|diskette0 <path> <size|type>",
         "make blank media and attach it (disk 20M 30M 60M 200M; diskette 8 5.25 2D 1)", {}},
        {"remove", L::Any, "session", "remove station <id>", "remove a configured station", {}},
        {"reset", L::Any, "session", "reset [--yes]", "release the constructed machine", {}},
        {"snapshot", L::Any, "session", "snapshot save|load <file> | snapshot info|dump|show <file> ... | snapshot extract <file> <section> <out> [--yes]", "save, restore or inspect a checkpoint, or write one of its media to a file", {}},
        {"autoinstall", L::Any, "session", "autoinstall list|media|check <release>|<release> [--yes] [--force] ...",
         "download a release from bitsavers and install it on disk0", {}},
        {"firmware", L::Any, "session", "firmware [status|fetch|extract|load] [<model>] ...",
         "find, download or check the IPL ROS files of the hardware CSP", {}},
        {"ipl", L::ConstructsMachine, "execution", "ipl [pause]", "construct, reset, IPL and start", {}},
        {"start", L::Machine, "execution", "start", "resume continuous execution", {}},
        {"stop", L::Machine, "execution", "stop", "stop execution at a safe boundary", {}},
        {"step", L::Machine, "execution", "step [count]", "advance a bounded number of instructions", {}},
        {"wait", L::Machine, "execution", "wait idle [seconds]|<seconds>", "wait for idle or elapsed time", {}},
        {"listener-auto-signon", L::Any, "configuration", "listener-auto-signon [on|off]", "show or change listener AUTOSIGNON", {}},
        {"stations", L::Any, "inspection", "stations", "show station definitions and state", {}},
        {"trace", L::Any, "inspection", "trace <classes|assist [basic|fortran]|off>", "show or change tracing", {}},

        {"vtoc", L::Machine, "inspection", "vtoc [system|user]", "list volume tables of contents (before IPL: of disk0)", {}},
        {"lib", L::Machine, "inspection", "lib <name> [count] | lib cs [id] [extract <file>]", "list library members or the control storage library", {}},
        {"sector", L::Machine, "inspection", "sector <n> [count] | sector <n> <offset> <hex> | sector map", "display or alter disk sectors (before IPL: of disk0); map: the 21ED drives' writes", {}},
        {"dump", L::Machine, "inspection", "dump [cs[:c0]] <address> [length]", "dump guest storage", {}},
        {"addrmap", L::Machine, "inspection", "addrmap <kind> [disp] [read|write]", "resolve an MSP address", {}},
        {"findmem", L::Machine, "inspection", "findmem [cs[:c0]] <hex>", "search guest storage", {}},
        {"watch", L::Machine, "debug", "watch [cs[:c0]] <address> [length]|off|list", "watch guest writes", {}},
        {"break", L::Machine, "debug", "break [cs[:c0]] <address> [report]|csp[:c0] src|level|io ...|cpu svc|stop ...|list|clear",
         "manage MSP and CSP breakpoints (cs: control storage, csp: the CSP's events, cpu: the MSP's)", {"b"}},
        {"breakm", L::Machine, "debug", "breakm <member> <offset>|list|clear", "manage member-relative breakpoints", {}},
        {"poke", L::Machine, "debug", "poke [cs[:c0]] <address> <bytes|words>", "write guest storage", {}},
        {"patch", L::Machine, "debug", "patch ...", "manage research patches", {}},
        {"boot", L::Machine, "debug", "boot", "run control-storage IPL and read boot record", {}},
        {"load", L::Machine, "debug", "load <library> <member>", "load an SSP member", {}},
        {"dis", L::Machine, "inspection", "dis [cs[:c0]] [address] [count] | dis cs module <name|id> [address] [count]", "disassemble guest storage or a microcode module on the media", {}},
        {"loadfile", L::Machine, "debug", "loadfile [cs[:c0]] <path> <address>", "load raw bytes into guest storage", {}},
        {"savemain", L::Machine, "inspection", "savemain [cs[:c0]] <file>", "export guest main or control storage", {}},
        {"ace", L::Machine, "inspection", "ace <address>|queue <n>", "decode action control elements", {}},
        {"iob", L::Machine, "inspection", "iob <address>", "decode an I/O block", {}},
        {"tu", L::Machine, "inspection", "tu <address>", "decode a terminal unit block", {"tub"}},
        {"diskread", L::Machine, "device", "diskread <sector> [count]", "issue an SVC 40 disk read", {}},
        {"diskette", L::Machine, "device", "diskette [insert <image>|eject|vtoc|files|map|modules [name|id]|extract <name|id> <file> [text]]", "inspect or change the diskette", {}},
        {"export", L::Machine, "device", "export diskette0 <file.imd> [--yes]", "write the diskette to an ImageDisk file", {}},
        {"tape", L::Machine, "device", "tape [load <path> [ro|new]|unload|init <path> <volid>|status|position|rewind|space <block|file> <n>|mark [n]|wrap [on|off]|vtoc|files]", "inspect or operate the tape drive; `wrap on` plugs the 6157 wrap connector in place of the drive", {}},
        {"dsktread", L::Machine, "device", "dsktread <c> <h> <r> [count]", "issue a diskette read", {}},
        {"dsktwrite", L::Machine, "device", "dsktwrite <c> <h> <r> <hex>", "issue a diskette write", {}},
        {"wsconfig", L::Machine, "workstation", "wsconfig ...", "inspect workstation configuration", {}},
        {"wsioch", L::Machine, "workstation", "wsioch 42|43 <cmd> [len] [unit]", "issue workstation I/O", {}},
        {"wsoutput", L::Machine, "workstation", "wsoutput <id> ...", "select workstation rendering", {}},
        {"wswrite", L::Machine, "workstation", "wswrite <id> <data>", "issue workstation output", {}},
        {"console", L::Machine, "workstation", "console ...", "inspect or drive the operator console", {}},
        {"panel", L::Machine, "execution",
         "panel [function <1-E>|key normal|service|manual|enter <hex>|press load|start|stop|enter]",
         "operate the control panel (the microcode CSP's built-in debugger)", {}},
        {"wsformat", L::Machine, "research", "wsformat <id> ...", "render an SSP display format", {}},
        {"wsinvite", L::Machine, "workstation", "wsinvite <id>", "invite workstation input", {}},
        {"wsinput", L::Machine, "workstation", "wsinput <id> <opcode> [hex]", "inject workstation input", {}},
        {"wsread", L::Machine, "workstation", "wsread <id>", "read workstation input", {}},
        {"prtwrite", L::Machine, "device", "prtwrite <id> <data>", "write a printer record", {}},
        {"prtend", L::Machine, "device", "prtend <id>", "end a print job", {}},
        {"sched", L::Machine, "inspection", "sched", "show scheduler events", {}},
        {"timers", L::Machine, "inspection", "timers [service]", "show native timers", {}},
        {"comm", L::Machine, "inspection", "comm", "show the communications lines (SVC 44) and their links", {}},
        {"actions", L::Machine, "inspection", "actions", "show SVC 0B action-controller coverage", {}},
        {"tasklist", L::Machine, "inspection", "tasklist [current|id|address]", "show SSP tasks", {}},
        {"mapstate", L::Machine, "inspection", "mapstate [current|id|address]", "show task address mapping", {}},
        {"sqsstate", L::Machine, "inspection", "sqsstate [all|address]", "audit system queue space", {}},
        {"residency", L::Machine, "inspection", "residency program|transient ...", "query SSP residency", {}},
        {"wddqstate", L::Machine, "inspection", "wddqstate", "show #WDDQ state", {}},
        {"smf", L::Machine, "research", "smf ...", "inspect system measurement", {}},
        {"allocchain", L::Machine, "inspection", "allocchain <id|address>", "decode task allocations", {}},
        {"modules", L::Machine, "inspection", "modules [active|loaded|name]", "show loaded SSP modules", {}},
        {"modstorage", L::Machine, "inspection", "modstorage", "show module storage arena", {}},
        {"cptcstate", L::Machine, "research", "cptcstate <id|address> [classify]", "decode #CPTC state", {}},
        {"tutopology", L::Machine, "workstation", "tutopology", "show terminal-unit topology", {}},
        {"wsstate", L::Machine, "workstation", "wsstate [watch|clear]", "show workstation sessions", {}},
        {"wsscan", L::Machine, "research", "wsscan", "survey the controller's work-station scan", {}},
        {"wscontract", L::Machine, "research", "wscontract ...", "inspect workstation lifecycle contracts", {}},
        {"wsqueue", L::Machine, "research", "wsqueue ...", "queue deferred work-station scans", {}},
        {"wshri", L::Machine, "research", "wshri <station>", "deliver reported-HRI action 20", {}},
        {"svtubstate", L::Machine, "research", "svtubstate", "show #SVTUB decision state", {}},
        {"whereis", L::Machine, "inspection", "whereis [task] [iar]", "name the SSP member at an IAR", {}},
        {"wspresent", L::Machine, "research", "wspresent <task> [ublk]", "post a workstation-present event", {}},
        {"wspresentst", L::Machine, "research", "wspresentst <station>", "present a station by id", {}},
        {"tfrm36", L::Machine, "research", "tfrm36 ...", "exercise TFRM36 transfer", {}},
        {"wsaid", L::Machine, "research", "wsaid ...", "exercise workstation AID delivery", {}},
        {"wsoc", L::Machine, "research", "wsoc <station> <active|inactive>", "set workstation OC state", {}},
        {"wsuser", L::Machine, "research", "wsuser ...", "inspect workstation user state", {}},
        {"wspresentws", L::Machine, "research", "wspresentws ...", "exercise workstation-present path", {}},
        {"wspost", L::Machine, "research", "wspost ...", "post a typed event to a task", {}},
        {"postrk", L::Machine, "research", "postrk ...", "post a router-key element", {}},
        {"callssp", L::Machine, "research", "callssp ...", "exercise the native SSP call request", {}},
        {"signonstmt", L::Machine, "research", "signonstmt ...", "post a sign-on statement", {}},
        {"signoncmd", L::Machine, "research", "signoncmd ...", "post a sign-on command", {}},
        {"signonreq", L::Machine, "research", "signonreq ...", "exercise sign-on request state", {}},
        {"wsattach", L::Machine, "research", "wsattach ...", "exercise experimental TU attachment", {}},
        {"consoleelem", L::Machine, "research", "consoleelem ...", "post an experimental console DB element", {}},
        {"consolemsg", L::Machine, "research", "consolemsg ...", "post an #MSSC message", {}},
        {"signonexp", L::Machine, "research", "signonexp ...", "run sign-on experiments", {}},
        {"xferid", L::Machine, "research", "xferid <id>", "issue SVC 04 from the current task", {}},
        {"xferterm", L::Machine, "research", "xferterm", "enter the task-termination continuation", {}},
        {"termscan", L::Machine, "research", "termscan", "run the task-termination dependency scan", {}},
        {"selftest", L::Machine, "test", "selftest", "run monitor worked examples", {}},
        {"tapetest", L::Machine, "test", "tapetest [dir]", "test the folder-tape backend", {}},
        {"tapesvc", L::Machine, "test", "tapesvc [dir]", "test tape SVCs", {}},
        {"conformance", L::Machine, "test", "conformance", "check control-storage IPL vectors", {}},
    };
    return commands;
}

}  // namespace

const std::vector<Command>& CommandRegistry::all() { return table(); }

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
    for (const char* t : {"cpu", "storage", "csp", "atr", "atrfiles", "workstation"})
        if (equalsIgnoreCase(target, t)) return true;
    // `csp:<address>`, a controller processor.
    return target.size() > 4 && equalsIgnoreCase(target.substr(0, 4), "csp:");
}

bool CommandRegistry::isShowTarget(const std::string& target)
{
    return equalsIgnoreCase(target, "config") || equalsIgnoreCase(target, "status") ||
           equalsIgnoreCase(target, "terminal") || equalsIgnoreCase(target, "devices") || equalsIgnoreCase(target, "machine") ||
           isMachineShowTarget(target);
}

CommandRegistry::Completion CommandRegistry::complete(const std::vector<std::string>& preceding)
{
    Completion out;
    auto words = [&out](std::initializer_list<const char*> ws) {
        for (const char* w : ws) out.words.push_back(w);
    };
    if (preceding.empty()) {
        for (const Command& c : table()) out.words.push_back(c.name);
        return out;
    }
    const Command* command = find(preceding[0]);
    if (command == nullptr) return out;
    const std::string verb = command->name;
    const std::size_t pos = preceding.size();  // index of the word being completed
    auto at = [&preceding](std::size_t i, const char* w) {
        return i < preceding.size() && equalsIgnoreCase(preceding[i], w);
    };

    if (verb == "show" && pos == 1) {
        words({"config", "devices", "machine", "status", "terminal", "cpu", "storage", "csp", "csp:c0", "atr", "atrfiles", "workstation"});
    } else if (verb == "show" && pos == 2 && (at(1, "cpu") || at(1, "csp") || at(1, "csp:c0"))) {
        words({"history", "hot"});
    } else if (verb == "get" && pos == 1) {
        words({"terminal"});
    } else if (verb == "set") {
        if (pos == 1) {
            words({"machine", "station", "terminal", "autoinstall", "firmware", "disk0", "diskette0", "tape0",
                   "line1", "line2", "line3", "line4", "line5", "line6", "line7", "line8",
                   "iar", "xr1", "xr2", "arr", "psr", "pxr1", "pxr2", "pdir", "piar",
                   "wr4", "wr5", "wr6", "wr7", "csp", "csp:c0"});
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
            words({"advanced36", "9402-236", "9402-436", "5360", "5360-s3", "5362", "5363", "5364", "auto"});
        } else if (at(1, "machine") && pos == 3 && at(2, "storage")) {
            words({"default"});
        } else if (at(1, "machine") && pos == 3 && at(2, "csp-attachments")) {
            words({"default", "none", "slca-e"});
        } else if (at(1, "machine") && pos == 3 && at(2, "csp-type")) {
            for (const std::string& t : configuration::CspTypeTable::known()) out.words.push_back(t);
        } else if (at(1, "machine") && pos == 3 && at(2, "ipl-type")) {
            words({"attend", "unattend"});
        } else if (at(1, "machine") && pos == 3 && at(2, "ipl-source")) {
            words({"disk", "diskette", "tape"});
        } else if (at(1, "station") && pos == 2) {
            words({"default"});
        } else if (at(1, "station") && pos == 3) {
            words({"role", "device-code", "listen", "output", "paper", "signon-at-ipl"});
        } else if (at(1, "station") && pos == 4 && at(3, "role")) {
            words({"console", "display", "printer"});
        } else if (at(1, "station") && pos == 4 && at(3, "signon-at-ipl")) {
            words({"on", "off"});
        } else if (at(1, "station") && pos == 4 && at(3, "output")) {
            words({"console", "file", "pdfout", "tn5250", "txtout"});
        } else if (at(1, "station") && pos == 4 && at(3, "paper")) {
            words({"blue", "gray", "green", "orange", "white"});
        } else if (at(1, "station") && pos == 5 && at(3, "output") &&
                   (at(4, "file") || at(4, "pdfout") || at(4, "txtout"))) {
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
        } else if (at(1, "autoinstall") && pos == 2) {
            words({"cache"});
        } else if (at(1, "autoinstall") && pos == 3 && at(2, "cache")) {
            words({"default"});
            out.paths = true;
        } else if (at(1, "firmware") && pos == 2) {
            for (const firmware::RosImage& r : firmware::rosImages()) out.words.push_back(r.model);
        } else if (at(1, "firmware") && pos == 3) {
            words({"default"});
            out.paths = true;
        } else if (at(1, "terminal") && pos == 2) {
            words({"multiplex", "twx1"});
        } else if (at(1, "terminal") && at(2, "twx1") && pos == 3) {
            words({"0", "1", "2", "3", "4", "5", "6", "7"});
        } else if (at(1, "terminal") && at(2, "twx1") && pos == 4) {
            words({"listen", "off"});
        } else if (at(1, "terminal") && at(2, "multiplex") && pos == 3) {
            words({"on", "off", "listen"});
        }
    } else if (verb == "save") {
        if (pos == 1) words({"config"});
        else if (pos == 2) { words({"stdout"}); out.paths = true; }
        else if (pos == 3) words({"--force"});
    } else if (verb == "sector") {
        if (pos == 1) words({"map"});
    } else if (verb == "snapshot") {
        if (pos == 1) words({"save", "load", "info", "dump", "show", "extract"});
        else if (pos == 2) out.paths = true;
        else if (pos == 3 && at(1, "extract")) words({"disk0", "diskette0", "tape0", "tape0.file"});
        else if (pos == 4 && at(1, "extract")) out.paths = true;
        else if (pos == 5 && at(1, "extract")) words({"--yes"});
        else if (pos == 3 && at(1, "dump")) words({"cs", "cs:c0"});
        else if (pos == 3 && at(1, "show")) words({"csp", "csp:c0", "cpu", "disk"});
    } else if (verb == "loadfile" || verb == "savemain") {
        // An optional `cs` names control storage; the path follows it.
        if (pos == 1) { words({"cs", "cs:c0"}); out.paths = true; }
        else if (pos == 2 && (at(1, "cs") || at(1, "cs:c0"))) out.paths = true;
    } else if (verb == "do" || verb == "tapetest" || verb == "tapesvc") {
        if (pos == 1) out.paths = true;
    } else if (verb == "attach") {
        if (pos == 1) words({"disk0", "diskette0", "tape0"});
        else if (pos == 2) out.paths = true;
    } else if (verb == "create") {
        if (pos == 1) words({"disk0", "diskette0"});
        else if (pos == 2) out.paths = true;
        else if (pos == 3 && at(1, "disk0")) words({"20M", "30M", "60M", "200M"});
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
    } else if (verb == "autoinstall") {
        if (pos == 1) {
            words({"list", "media", "check"});
            for (const install::ReleaseDefinition& d : install::releases()) out.words.push_back(d.id);
        } else if (at(1, "media") || at(1, "check")) {
            if (pos == 2)
                for (const install::ReleaseDefinition& d : install::releases()) out.words.push_back(d.id);
        } else if (!at(1, "list")) {
            words({"--yes", "--force", "--offline", "--download-only", "--verbose"});
        }
    } else if (verb == "firmware") {
        if (pos == 1) {
            words({"status", "fetch", "extract", "load"});
        } else if (pos == 2) {
            for (const firmware::RosImage& r : firmware::rosImages()) out.words.push_back(r.model);
            if (at(1, "fetch")) out.words.push_back("all");
        } else if (pos == 3 && at(1, "extract")) {
            out.paths = true;
        } else if (pos == 3 && at(1, "fetch")) {
            words({"--offline"});
        } else if (pos == 3 && at(1, "load")) {
            words({"--yes"});
        }
    } else if (verb == "reset" && pos == 1) {
        words({"--yes"});
    } else if (verb == "ipl" && pos == 1) {
        words({"pause"});
    } else if (verb == "wait" && pos == 1) {
        words({"idle"});
    } else if (verb == "listener-auto-signon" && pos == 1) {
        words({"on", "off"});
    } else if (verb == "trace" && pos == 1) {
        words({"off", "workstation", "csp", "csp:c0", "msp", "io", "history", "disk", "ws", "src"});
    } else if (verb == "watch" && pos == 1) {
        words({"off", "list", "cs", "cs:c0"});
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
    } else if ((verb == "dis" || verb == "dump" || verb == "poke" || verb == "findmem") && pos == 1) {
        words({"cs", "cs:c0"});
    } else if (verb == "panel") {
        if (pos == 1) words({"function", "key", "enter", "clear", "press"});
        else if (pos == 2 && at(1, "key")) words({"normal", "service", "manual"});
        else if (pos == 2 && at(1, "press")) words({"load", "start", "stop", "enter"});
    } else if (verb == "dis" && pos == 2 && at(1, "cs")) {
        words({"module"});
    } else if (verb == "lib" && pos == 1) {
        words({"cs"});
    } else if (verb == "lib" && pos == 3 && at(1, "cs")) {
        words({"extract"});
    } else if (verb == "lib" && pos == 4 && at(1, "cs") && at(3, "extract")) {
        out.paths = true;
    } else if (verb == "diskette") {
        if (pos == 1) words({"insert", "eject", "vtoc", "files", "map", "modules", "extract"});
        else if (pos == 2 && at(1, "insert")) out.paths = true;
        else if (pos == 3 && at(1, "extract")) out.paths = true;
        else if (pos == 4 && at(1, "extract")) words({"text"});
    } else if (verb == "vtoc" && pos == 1) {
        words({"system", "user"});
    } else if ((verb == "tasklist" || verb == "mapstate") && pos == 1) {
        words({"current"});
    } else if (verb == "sqsstate" && pos == 1) {
        words({"all"});
    } else if (verb == "modules" && pos == 1) {
        words({"active", "loaded"});
    } else if (verb == "residency" && pos == 1) {
        words({"program", "transient"});
    } else if (verb == "wsstate" && pos == 1) {
        words({"watch", "clear"});
    } else if (verb == "addrmap" && pos == 3) {
        words({"read", "write"});
    } else if (verb == "wsioch" && pos == 1) {
        words({"42", "43"});
    } else if (verb == "wsoc" && pos == 2) {
        words({"active", "inactive"});
    } else if (verb == "ace" && pos == 1) {
        words({"queue"});
    } else if (verb == "cptcstate" && pos == 2) {
        words({"classify"});
    }
    return out;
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
        fmt::print("{}:\n", group);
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
            fmt::print("  {:<42} {}{}\n", c.usage, c.summary, aliases);
        }
        fmt::print("\n");
    }
    printLexerRules();
}

void CommandRegistry::printLexerRules()
{
    fmt::print(
        "command line:\n"
        "  # at the start of a line, or ; anywhere outside quotes, starts a comment.\n"
        "  'single' or \"double\" quotes group words with spaces; '' is an empty argument.\n"
        "  Outside quotes a backslash escapes only \\ ' \" ; or a space; before any\n"
        "  other character it is kept, so C:\\Users\\op\\a.snap needs no quoting.\n"
        "  Inside double quotes a backslash escapes only \\ and \"; inside single\n"
        "  quotes nothing is special: quote UNC paths as '\\\\server\\share\\a.img'.\n"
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
    return !(v.rfind("env:", 0) == 0 || v.rfind("file:", 0) == 0 || equalsIgnoreCase(v, "none"));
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
        return "(a line carrying a router credential, not shown)";
    }
    return a[0] + " " + a[1] + " " + a[2] + " ********";
}

bool CommandRegistry::isHostControl(const std::vector<std::string>& a)
{
    if (a.empty()) return true;
    const std::string verb = toLower(a[0]);
    if (verb == "quit" || verb == "panic" || verb == "help" || verb == "do" ||
        verb == "reset" || verb == "save" || verb == "start" || verb == "stop" ||
        verb == "wait" || verb == "ipl" || verb == "get" || verb == "create" ||
        verb == "autoinstall" || verb == "firmware")
        return true;
    // `snapshot extract` reads only the file, and may ask before replacing
    // its output: it stays on the monitor thread like `create`.
    if (verb == "snapshot")
        return a.size() > 1 && (equalsIgnoreCase(a[1], "load") || equalsIgnoreCase(a[1], "extract"));
    // Ordinary trace-category changes only update an atomic logging mask.
    // Keep them off the guest-thread command queue: queueing rings the same
    // doorbell as a terminal and can otherwise advance a pending workstation
    // transition.  The two trace forms below touch guest-owned structures and
    // must still be marshalled at a safe instruction boundary.
    if (verb == "trace")
        return a.size() < 2 || (!equalsIgnoreCase(a[1], "workstation") && !equalsIgnoreCase(a[1], "member"));
    if (verb == "show")
        return a.size() > 1 && (equalsIgnoreCase(a[1], "config") ||
                                equalsIgnoreCase(a[1], "machine") ||
                                equalsIgnoreCase(a[1], "status") ||
                                equalsIgnoreCase(a[1], "terminal"));
    if (verb == "set")
        return a.size() > 1 && (equalsIgnoreCase(a[1], "terminal") || equalsIgnoreCase(a[1], "autoinstall") ||
                                equalsIgnoreCase(a[1], "firmware"));
    return false;
}

}  // namespace sim36::monitor
