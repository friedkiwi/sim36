// Tab completion: the registry supplies the vocabulary for each argument
// position and the console filters it by the partial word under the cursor,
// adding directory entries where a host path is accepted.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "Cli/Console.h"
#include "Monitor/CommandRegistry.h"

using namespace sim36;

namespace {

cli::Console::Completer registryCompleter()
{
    return [](const std::vector<std::string>& preceding) {
        monitor::CommandRegistry::Completion c = monitor::CommandRegistry::complete(preceding);
        return cli::Console::Completion{c.words, c.paths};
    };
}

std::vector<std::string> complete(const std::string& input)
{
    return cli::Console::candidates(input, registryCompleter());
}

bool has(const std::vector<std::string>& v, const std::string& s)
{
    return std::find(v.begin(), v.end(), s) != v.end();
}

}  // namespace

TEST_CASE("an empty line completes to every command name")
{
    std::vector<std::string> all = complete("");
    std::size_t names = 0;
    for (const monitor::Command& c : monitor::CommandRegistry::all()) {
        names += 1;
        for (const char* alias : c.aliases) names += std::string(alias).size() > 1 ? 1 : 0;
    }
    CHECK(all.size() == names);
    CHECK(has(all, "eject"));
    CHECK(has(all, "help"));
    CHECK(has(all, "press"));
}

TEST_CASE("a partial verb is filtered case-insensitively")
{
    std::vector<std::string> v = complete("EJ");
    REQUIRE(v.size() == 1);
    CHECK(v[0] == "eject");
    CHECK(complete("zzz").empty());
}

TEST_CASE("argument positions complete their keywords")
{
    CHECK(has(complete("show "), "status"));
    CHECK(has(complete("show "), "cpu"));
    CHECK(complete("show st") == std::vector<std::string>{"status", "stations", "storage"});
    CHECK(complete("set machine ipl-") == std::vector<std::string>{"ipl-type", "ipl-source", "ipl-option"});
    CHECK(complete("set machine load-").empty());
    CHECK(complete("set station 1.0 ") ==
          std::vector<std::string>{"role", "device-code", "access", "listen", "output", "paper", "signon-at-ipl", "render", "invite-read"});
    CHECK(complete("set station 1.0 role ") == std::vector<std::string>{"console", "display", "printer"});
    CHECK(complete("set station 1.0 output ") ==
          std::vector<std::string>{"console", "file", "pdfout", "tn5250", "tray", "txtout"});
    CHECK(complete("set station 1.0 paper ") ==
          std::vector<std::string>{"blue", "gray", "green", "orange", "white"});
    CHECK(complete("set machine listener-auto-signon o") == std::vector<std::string>{"on", "off"});
    CHECK(complete("b ") == std::vector<std::string>{"list", "clear", "cs", "cs:c0", "csp", "csp:c0", "cpu"});  // alias resolves
    CHECK(complete("help ").empty());
    CHECK(complete("nosuch ").empty());
}

TEST_CASE("path positions offer directory entries, directories with a trailing slash")
{
    namespace fs = std::filesystem;
    // A name of its own, so concurrent test binaries never share the folder.
    const fs::path dir =
        fs::temp_directory_path() / ("sim36-completion-test-" + std::to_string(std::random_device{}()));
    fs::remove_all(dir);
    fs::create_directories(dir / "sub");
    std::ofstream(dir / "startup.sim") << "help\n";
    std::ofstream(dir / "other.txt") << "";

    const std::string base = dir.string() + "/";
    std::vector<std::string> v = complete("do " + base + "s");
    CHECK(v == std::vector<std::string>{base + "startup.sim", base + "sub/"});
    CHECK(complete("attach disk0 " + base + "o") == std::vector<std::string>{base + "other.txt"});
    CHECK(complete("save snapshot " + base + "sub/").empty());
    CHECK(complete("save config " + base + "nothing").empty());
    // Keywords and paths coexist in `save config`.
    CHECK(has(complete("save config st"), "stdout"));
    // Non-path positions never touch the file system.
    CHECK(complete("show " + base).empty());
    fs::remove_all(dir);
}
