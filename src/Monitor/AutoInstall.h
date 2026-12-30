// `autoinstall` for a program that shows its own review page: what an
// installation will do, and its start without further questions.  The
// releases themselves are data: install::releases().
#pragma once

#include <string>
#include <vector>

namespace sim36::monitor {

struct AutoInstallPlan {
    struct File {
        std::string name;
        bool cached = false;   // in the media cache, by name and size
    };
    std::vector<File> files;
    std::string disk;              // the full path; empty when none is attached or named
    bool diskExists = false;       // false: the installation creates it
    bool diskErased = false;       // it holds data, which the installation erases
    bool machineReset = false;     // a machine is constructed and will be reset
    bool machineRunning = false;
    // Why the installation cannot start; empty when it can.
    std::string problem;
};

struct AutoInstallRequest {
    std::string release;   // ReleaseDefinition::id
    // The disk image: created when missing, else attached read-write.
    // Empty: the one attached as disk0.
    std::string disk;
    // What the operator agreed to on the review page.  An installation that
    // turns out to need one it was not given is refused.
    bool eraseDisk = false;
    bool resetMachine = false;
    bool offline = false;
    bool force = false;           // also a release marked as blocked
    bool verbose = false;
    bool checkPrograms = false;   // `--check`
};

struct AutoInstallResult {
    std::string disk;
    double minutes = 0;
    std::vector<std::string> installed;     // licensed programs
    std::vector<std::string> skipped;       // "name (reason)"
    std::vector<std::string> workarounds;   // damaged media gone past
};

}  // namespace sim36::monitor
