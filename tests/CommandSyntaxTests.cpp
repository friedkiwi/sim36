// The command syntax: verb, object, parameters (docs/command-syntax.md).
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "Monitor/CommandRegistry.h"
#include "Monitor/SimulatorSession.h"
#include "TempPath.h"

using sim36::monitor::Command;
using sim36::monitor::CommandRegistry;
using sim36::monitor::MonitorError;
using sim36::monitor::OldForm;
using sim36::monitor::ShowTarget;
using sim36::monitor::SimulatorSession;

namespace {

std::vector<std::string> split(const std::string& text, const std::string& at)
{
    std::vector<std::string> parts;
    std::size_t from = 0;
    for (std::size_t bar; (bar = text.find(at, from)) != std::string::npos; from = bar + at.size())
        parts.push_back(text.substr(from, bar - from));
    parts.push_back(text.substr(from));
    return parts;
}

std::vector<std::string> words(const std::string& text)
{
    std::istringstream in(text);
    std::vector<std::string> w;
    for (std::string s; in >> s;) w.push_back(s);
    return w;
}

// "[disk0]" and "main" and "cs[:c0]" as the bare word.
std::string bare(std::string w)
{
    w.erase(std::remove(w.begin(), w.end(), '['), w.end());
    w = w.substr(0, w.find(']'));
    return w.substr(0, w.find(':'));
}

// What the second word of a command may name.
const std::set<std::string> kObjects = {
    "disk0", "diskette0", "tape0", "panel", "console", "client", "terminal", "station", "machine", "line<n>", "csp", "<register>",
    "snapshot", "firmware", "config", "main", "cs", "lib", "member", "tu", "timers", "svc", "ssp",
    "<station>", "<printer>", "<object>", "<file>", "...",
};

// Verbs whose second word is not a device or an object, and why.
const std::map<std::string, std::string> kExceptions = {
    {"help", "takes nothing"},
    {"quit", "takes nothing"},
    {"panic", "takes nothing"},
    {"ipl", "acts on the machine"},
    {"start", "acts on the machine"},
    {"stop", "acts on the machine"},
    {"step", "acts on the machine"},
    {"wait", "acts on the machine"},
    {"reset", "acts on the machine"},
    {"boot", "acts on the machine"},
    {"autoinstall", "acts on disk0; the word is a release"},
    {"savf", "the word is list, inspect or import"},
    {"trace", "the word is a trace class"},
    {"dump", "guest storage unless an object is named"},
    {"findmem", "guest storage"},
    {"dis", "guest storage unless an object is named"},
    {"whereis", "the running task"},
    {"watch", "guest storage"},
    {"break", "guest storage"},
    {"breakm", "a member of guest storage"},
    {"poke", "guest storage"},
    {"patch", "guest storage"},
    {"post", "the word is the kind of event"},
    {"test", "the word is the check to run"},
    {"tfrm36", "experiment"},
    {"wsqueue", "experiment"},
    {"signonreq", "experiment"},
    {"signonexp", "experiment"},
    {"xferterm", "experiment"},
    {"termscan", "experiment"},
};

std::string message(SimulatorSession& session, const std::string& line)
{
    try {
        session.execute(line);
    } catch (const MonitorError& e) {
        return e.what();
    }
    return {};
}

struct Folder {
    std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("sim36-command-syntax-" + sim36::test::processTag());
    Folder() { std::filesystem::create_directories(dir); }
    ~Folder()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    std::string operator/(const char* name) const { return (dir / name).string(); }
};

}  // namespace

TEST_CASE("command syntax: every command is a verb and its object, or a listed exception")
{
    std::set<std::string> seen;
    for (const Command& c : CommandRegistry::all()) {
        CAPTURE(c.name);
        seen.insert(c.name);
        const std::vector<std::string> forms = split(c.usage, " | ");
        for (const std::string& form : forms) CHECK(words(form).at(0) == c.name);
        if (kExceptions.count(c.name) != 0) continue;
        for (const std::string& form : forms) {
            CAPTURE(form);
            const std::vector<std::string> w = words(form);
            REQUIRE(w.size() > 1);
            for (const std::string& object : split(w[1], "|")) {
                CAPTURE(object);
                CHECK(kObjects.count(bare(object)) == 1);
            }
        }
    }
    // An exception for a command that is gone goes too.
    for (const auto& e : kExceptions) {
        CAPTURE(e.first);
        CHECK(seen.count(e.first) == 1);
    }
}

TEST_CASE("command syntax: no object is a command of its own")
{
    for (const char* object : {"diskette", "tape", "disk0", "diskette0", "tape0", "panel", "console", "snapshot", "firmware",
                               "station", "stations", "sector", "lib", "timers", "comm", "tasklist"}) {
        CAPTURE(object);
        CHECK(CommandRegistry::find(object) == nullptr);
    }
}

TEST_CASE("command syntax: each removed form names a command that exists")
{
    std::set<std::string> seen;
    for (const OldForm& f : CommandRegistry::removedForms()) {
        CAPTURE(f.words);
        CAPTURE(f.replacement);
        CHECK(seen.insert(f.words).second);
        const std::vector<std::string> old = words(f.words);
        const std::vector<std::string> now = words(f.replacement);
        CHECK(CommandRegistry::find(old[0]) == nullptr);
        REQUIRE(!now.empty());
        CHECK(CommandRegistry::find(now[0]) != nullptr);
        if (now[0] == "show") CHECK(CommandRegistry::isShowTarget(now.at(1)));
        CHECK(CommandRegistry::unknownCommandMessage(old) == std::string(f.words) + ": use '" + f.replacement + "'");
    }
}

TEST_CASE("command syntax: a removed form is refused with the new one")
{
    SimulatorSession session;
    session.execute("set terminal multiplex off");
    CHECK(message(session, "diskette eject") == "diskette eject: use 'eject diskette0'");
    CHECK(message(session, "Diskette Insert x.img") == "diskette insert: use 'attach diskette0 <image> [ro|rw]'");
    CHECK(message(session, "tape load x.tap") == "tape load: use 'attach tape0 <path> [ro|rw|new]'");
    CHECK(message(session, "panel") == "panel: use 'show panel'");
    CHECK(message(session, "snapshot save x") == "snapshot save: use 'save snapshot <file>'");
    CHECK(message(session, "savemain cs:c0 x") == "savemain cs: use 'save cs <file>'");
    CHECK(message(session, "nosuch") == "unknown command 'nosuch' - try help");
}

TEST_CASE("command syntax: completion offers the new forms only")
{
    const std::vector<std::string> verbs = CommandRegistry::complete({}).words;
    for (const OldForm& f : CommandRegistry::removedForms()) {
        CAPTURE(f.words);
        CHECK(std::find(verbs.begin(), verbs.end(), words(f.words)[0]) == verbs.end());
    }
    const std::vector<std::string> shown = CommandRegistry::complete({"show"}).words;
    for (const ShowTarget& t : CommandRegistry::showTargets()) {
        CAPTURE(t.name);
        CHECK(std::find(shown.begin(), shown.end(), t.name) != shown.end());
    }
    for (const char* verb : {"attach", "detach", "eject"}) {
        CAPTURE(verb);
        const std::vector<std::string> devices = CommandRegistry::complete({verb}).words;
        CHECK(std::find(devices.begin(), devices.end(), "diskette0") != devices.end());
        CHECK(std::find(devices.begin(), devices.end(), "tape0") != devices.end());
    }
}

TEST_CASE("command syntax: eject is detach, and the media commands work without a machine")
{
    const Folder at;
    SimulatorSession session;
    session.execute("set terminal multiplex off");
    REQUIRE(CommandRegistry::find("eject") != nullptr);
    CHECK(CommandRegistry::find("eject") == CommandRegistry::find("detach"));
    session.execute("create diskette0 " + (at / "a.img") + " 8");
    session.execute("vtoc diskette0");
    session.execute("eject diskette0");
    CHECK(message(session, "vtoc diskette0").find("no diskette is attached") != std::string::npos);
    session.execute("create tape0 " + (at / "a.tap") + " VOL001 OWNER");
    session.execute("vtoc tape0");
    session.execute("show tape0 files");
    session.execute("eject tape0");
    CHECK(message(session, "vtoc tape0").find("no tape is attached") != std::string::npos);
}

TEST_CASE("command syntax: attach and eject drive a constructed machine's drives")
{
    const Folder at;
    SimulatorSession session;
    session.execute("set terminal multiplex off");
    session.execute("create disk0 " + (at / "d.img") + " 30M");
    session.execute("create diskette0 " + (at / "a.img") + " 8");
    session.execute("create tape0 " + (at / "a.tap") + " VOL001");
    session.execute("eject diskette0");
    session.execute("eject tape0");
    session.execute("ipl pause");
    session.execute("attach diskette0 " + (at / "a.img") + " ro");
    session.execute("show diskette0");
    session.execute("show diskette0 files");
    session.execute("eject diskette0");
    session.execute("attach tape0 " + (at / "a.tap"));
    session.execute("space tape0 file 1");
    session.execute("mark tape0");
    session.execute("rewind tape0");
    session.execute("show tape0 position");
    session.execute("eject tape0");
    session.execute("set tape0 wrap on");
    session.execute("set tape0 wrap off");
    session.execute("show disk0");
    session.execute("show disk0 sector 0");
    session.execute("save main " + (at / "main.bin"));
    session.execute("load main " + (at / "main.bin") + " 0");
    session.execute("show console");
    session.execute("clear console");
    // A refused medium leaves the drive and the definition as they were.
    CHECK(message(session, "attach diskette0 " + (at / "none.img")).find("attach diskette0: ") == 0);
    CHECK(message(session, "attach tape0 " + (at / "none.tap")).find("attach tape0: ") == 0);
}
