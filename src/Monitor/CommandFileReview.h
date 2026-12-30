// What a command file holds that `save config` would not write back, for a
// program that is about to replace the file.
#pragma once

#include <string>
#include <vector>

namespace sim36::monitor {

struct UnsavedLine {
    enum class Kind {
        Comment,      // a comment, on its own line or after a command
        Command,      // a command that is not a setting, such as `ipl` or `do`
        Credential,   // a router credential typed in the file
    };
    int line = 0;
    Kind kind = Kind::Comment;
    // The command's verb; empty for a comment.  Never an argument, which may
    // be a credential.
    std::string verb;
};

class CommandFileReview {
public:
    // The lines `save config` would drop, in order.  Empty for a file it
    // wrote itself, and for one that does not exist.  Blank lines do not
    // count.  Throws MonitorError when the file cannot be read.
    static std::vector<UnsavedLine> unsavedLines(const std::string& path);
};

}  // namespace sim36::monitor
