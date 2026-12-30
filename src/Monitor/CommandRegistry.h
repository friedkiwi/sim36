// The public monitor command surface.  Parsing, aliases, lifecycle errors and
// generated help all use this table; command handlers contain no additional
// public spellings.
#pragma once

#include <string>
#include <vector>

namespace sim36::monitor {

enum class Lifecycle { Any, Machine, ConstructsMachine };

struct Command {
    const char* name;
    Lifecycle lifecycle;
    const char* group;
    const char* usage;
    const char* summary;
    std::vector<const char*> aliases;
};

// What `show` takes: its object, whether that needs a constructed machine,
// and its arguments.
struct ShowTarget {
    const char* name;
    bool machine;
    const char* arguments;
    const char* summary;
};

// A removed form's leading words, and the command that replaced it.
struct OldForm {
    const char* words;
    const char* replacement;
};

class CommandRegistry {
public:
    // Case-insensitive lookup by name or alias; nullptr when unknown.
    static const Command* find(const std::string& name);

    // Replaces an alias in tokens[0] by the canonical command name.
    static std::vector<std::string> canonicalize(std::vector<std::string> tokens);

    static const std::vector<Command>& all();
    static const std::vector<ShowTarget>& showTargets();
    static const std::vector<OldForm>& removedForms();
    // "diskette eject: use 'eject diskette0'" for a removed form, else empty.
    static std::string removedFormMessage(const std::vector<std::string>& tokens);
    // Why `tokens` names no command; a removed form names its replacement.
    static std::string unknownCommandMessage(const std::vector<std::string>& tokens);

    static bool isMachineShowTarget(const std::string& target);
    static bool isShowTarget(const std::string& target);
    // Renders the grouped help listing to the operator.
    static void printHelp();
    // The quoting and backslash rules of the command line, printed after the
    // command list.
    static void printLexerRules();

    // Tab-completion vocabulary for the word following `preceding` (the
    // tokens already on the line).  `words` are the keywords accepted in that
    // position; `paths` says the position also takes a host file name, so
    // the console may offer directory entries.  Filtering by the partial word
    // under the cursor is the caller's job.
    struct Completion {
        std::vector<std::string> words;
        bool paths = false;
    };
    static Completion complete(const std::vector<std::string>& preceding);

    // Commands which must run on the shell thread because they control or
    // join execution, recurse through command files, or may prompt.
    static bool isHostControl(const std::vector<std::string>& a);

    // True for a command whose effect `save config` writes: `set` of the
    // definition, `attach` and `detach` of a medium, `remove station`.
    // Takes canonical names (canonicalize).
    static bool isSetting(const std::vector<std::string>& a);

    // 1..8 for "line1".."line8" (any case), else 0.
    static int commLineNumber(const std::string& word);
    // True for `set line<n> snusnu-token <credential>` with a credential
    // typed in place (not env:, file: or none).
    static bool carriesSecret(const std::vector<std::string>& tokens);
    static bool carriesSecret(const std::string& line);
    // The line as it may be echoed: a typed credential is masked.
    static std::string redactCommandLine(const std::string& line);
};

// Case-insensitive ASCII string equality, the monitor's `Eq`.
bool equalsIgnoreCase(const std::string& a, const std::string& b);
std::string toLower(std::string s);

}  // namespace sim36::monitor
