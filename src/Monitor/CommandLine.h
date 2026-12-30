// The one lexer used by interactive input and command files.
#pragma once

#include <stdexcept>
#include <string>
#include <vector>

namespace sim36::monitor {

// Raised for malformed input, such as an unterminated quoted string.
class FormatError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class CommandLine {
public:
    // Splits one monitor line into words.
    //
    //  * `#` at the start of the line is a whole-line comment.  Hash is
    //    deliberately NOT an inline comment: SSP member names such as #CPTC
    //    are ordinary arguments throughout the monitor.
    //  * `;` starts an inline comment.
    //  * Single and double quotes group words containing whitespace; a
    //    quoted empty argument yields an empty word, which configuration
    //    replay needs to distinguish from "no argument".
    //  * Backslash rules keep host paths intact on every OS:
    //      - outside quotes, a backslash escapes only a backslash, a quote,
    //        `;` or whitespace; before any other character it is literal, so
    //        C:\Users\op\a.snap reaches the command unchanged;
    //      - inside double quotes, it escapes only `\` and `"`;
    //      - inside single quotes, nothing is special (use them for UNC
    //        paths such as '\\server\share\a.img').
    static std::vector<std::string> tokenize(const std::string& line);
    // The same, and whether the line has a comment.
    static std::vector<std::string> tokenize(const std::string& line, bool& comment);
};

}  // namespace sim36::monitor
