#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "Monitor/CommandLine.h"
#include "Monitor/ConfigurationRenderer.h"

using sim36::monitor::CommandLine;
using sim36::monitor::FormatError;

TEST_CASE("lexer: blank and comment lines produce no words")
{
    CHECK(CommandLine::tokenize("").empty());
    CHECK(CommandLine::tokenize("   ").empty());
    CHECK(CommandLine::tokenize("# comment").empty());
    CHECK(CommandLine::tokenize("  ; comment").empty());
}

TEST_CASE("lexer: hash is a whole-line comment only")
{
    auto words = CommandLine::tokenize("show lib #RPGLIB 5");
    REQUIRE(words.size() == 4);
    CHECK(words[2] == "#RPGLIB");
}

TEST_CASE("lexer: semicolon starts an inline comment")
{
    auto words = CommandLine::tokenize("wait idle 120 ; the panel is painted");
    REQUIRE(words.size() == 3);
    CHECK(words[2] == "120");
}

TEST_CASE("lexer: quotes group words and keep empty arguments")
{
    auto words = CommandLine::tokenize("attach disk0 'a path/with space.img' rw");
    REQUIRE(words.size() == 4);
    CHECK(words[2] == "a path/with space.img");

    auto empty = CommandLine::tokenize("set machine name \"\"");
    REQUIRE(empty.size() == 4);
    CHECK(empty[3].empty());
}

TEST_CASE("lexer: backslash escapes the characters the lexer acts on")
{
    auto words = CommandLine::tokenize("echo a\\ b c\\;d e\\\\f g\\'h i\\\"j");
    REQUIRE(words.size() == 6);
    CHECK(words[1] == "a b");
    CHECK(words[2] == "c;d");
    CHECK(words[3] == "e\\f");
    CHECK(words[4] == "g'h");
    CHECK(words[5] == "i\"j");
    auto trailing = CommandLine::tokenize("x\\");
    REQUIRE(trailing.size() == 1);
    CHECK(trailing[0] == "x\\");
}

TEST_CASE("lexer: Windows paths pass through unquoted")
{
    auto words = CommandLine::tokenize("load snapshot C:\\Users\\x\\a.snap");
    REQUIRE(words.size() == 3);
    CHECK(words[2] == "C:\\Users\\x\\a.snap");

    // Every verb that takes a host path sees the same lexer.
    struct Case {
        const char* line;
        std::size_t index;
        const char* path;
    };
    for (const Case& c : {Case{"attach tape0 D:\\tapes\\save.aws ro", 2, "D:\\tapes\\save.aws"},
                          Case{"attach diskette0 C:\\media\\boot.img", 2, "C:\\media\\boot.img"},
                          Case{"panic C:\\dumps\\p.txt", 1, "C:\\dumps\\p.txt"},
                          Case{"attach disk0 C:\\vol\\as36.img rw", 2, "C:\\vol\\as36.img"},
                          Case{"do scripts\\setup.sim", 1, "scripts\\setup.sim"}}) {
        auto w = CommandLine::tokenize(c.line);
        REQUIRE(w.size() > c.index);
        CHECK(w[c.index] == c.path);
    }

    // The one catch: a trailing separator before a space escapes the space.
    // Drop the separator, or quote the path.
    auto dir = CommandLine::tokenize("attach tape0 C:\\tapes\\folder\\ ro");
    REQUIRE(dir.size() == 3);
    CHECK(dir[2] == "C:\\tapes\\folder ro");   // backslash-space is an escaped space
}

TEST_CASE("lexer: Windows paths inside quotes")
{
    auto dq = CommandLine::tokenize("attach disk0 \"C:\\Program Files\\sim36\\as36.img\" rw");
    REQUIRE(dq.size() == 4);
    CHECK(dq[2] == "C:\\Program Files\\sim36\\as36.img");

    // Doubled backslashes (as `save config` writes them) collapse inside
    // double quotes, so a trailing separator can precede the closing quote.
    auto saved = CommandLine::tokenize("attach tape0 \"C:\\\\tapes\\\\folder\\\\\" ro");
    REQUIRE(saved.size() == 4);
    CHECK(saved[2] == "C:\\tapes\\folder\\");

    // Single quotes are literal: UNC paths keep their leading pair.
    auto unc = CommandLine::tokenize("load snapshot '\\\\server\\share\\a.snap'");
    REQUIRE(unc.size() == 3);
    CHECK(unc[2] == "\\\\server\\share\\a.snap");

    // Unquoted, a doubled backslash is an escaped backslash.
    CHECK(CommandLine::tokenize("load snapshot \\\\server\\share")[2] == "\\server\\share");
}

TEST_CASE("lexer: quoting written by save config reads back")
{
    using sim36::monitor::ConfigurationRenderer;
    const std::vector<std::string> values{"C:\\Users\\op\\a b.img", "C:\\tapes\\", "/home/op/x y.img",
                                          "say \"hi\"", "a;b", "it's", "\\\\server\\share"};
    for (const std::string& value : values) {
        auto words = CommandLine::tokenize("attach disk0 " + ConfigurationRenderer::quoteArgument(value));
        REQUIRE(words.size() == 3);
        CHECK(words[2] == value);
    }
}

TEST_CASE("lexer: unterminated quote is an error")
{
    CHECK_THROWS_AS(CommandLine::tokenize("do 'file"), FormatError);
}
