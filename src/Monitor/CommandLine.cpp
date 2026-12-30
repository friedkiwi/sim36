#include "Monitor/CommandLine.h"

#include <cctype>

namespace sim36::monitor {

namespace {

bool isSpace(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

// Characters a backslash may escape outside quotes: the ones the lexer would
// otherwise act on.  Any other backslash is an ordinary character, so a host
// path such as C:\Users\op\a.snap passes through unchanged.
bool escapableUnquoted(char c) { return c == '\\' || c == '\'' || c == '"' || c == ';' || isSpace(c); }

}  // namespace

std::vector<std::string> CommandLine::tokenize(const std::string& line)
{
    bool comment = false;
    return tokenize(line, comment);
}

std::vector<std::string> CommandLine::tokenize(const std::string& line, bool& comment)
{
    comment = false;
    std::size_t first = 0;
    while (first < line.size() && isSpace(line[first])) ++first;
    if (first == line.size()) return {};
    if (line[first] == '#' || line[first] == ';') {
        comment = true;
        return {};
    }

    std::vector<std::string> words;
    std::string word;
    char quote = '\0';  // '\0' outside quotes, otherwise the open quote
    // Length alone cannot distinguish no argument from an explicitly quoted
    // empty argument.
    bool wordStarted = false;

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        const bool hasNext = i + 1 < line.size();
        const char next = hasNext ? line[i + 1] : '\0';

        if (quote == '\'') {
            // Single quotes are literal: nothing inside them is special.
            if (c == '\'') quote = '\0';
            else word.push_back(c);
            continue;
        }
        if (quote == '"') {
            if (c == '"') {
                quote = '\0';
            } else if (c == '\\' && hasNext && (next == '\\' || next == '"')) {
                word.push_back(next);
                ++i;
            } else {
                word.push_back(c);
            }
            continue;
        }
        if (c == '\\') {
            wordStarted = true;
            if (hasNext && escapableUnquoted(next)) {
                word.push_back(next);
                ++i;
            } else {
                word.push_back(c);
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            wordStarted = true;
            quote = c;
            continue;
        }
        if (c == ';') {
            comment = true;
            break;
        }
        if (isSpace(c)) {
            if (wordStarted) {
                words.push_back(word);
                word.clear();
                wordStarted = false;
            }
            continue;
        }
        word.push_back(c);
        wordStarted = true;
    }

    if (quote != '\0') throw FormatError("unterminated quoted string");
    if (wordStarted) words.push_back(word);
    return words;
}

}  // namespace sim36::monitor
