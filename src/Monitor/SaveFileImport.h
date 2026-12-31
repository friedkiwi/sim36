// `savf` for a program that shows its own review page: what an OS/400 save
// file holds, what importing an Advanced/36 machine (*M36) from it will do,
// and the import itself, without further questions.
#pragma once

#include <string>
#include <vector>

namespace sim36::monitor {

struct SaveFileMachine {
    std::string name;
    std::string library;
    std::string owner;
    long long diskBytes = 0;   // 0 with a problem
    std::string problem;       // why it cannot be imported; empty when it can
};

struct SaveFileContents {
    std::string path;
    long long bytes = 0;
    std::string system;    // "9402-436": the system that saved it
    std::string serial;
    std::string release;   // "V4R4"
    std::string savedAt;   // "2016-04-04 01:41:24"
    std::size_t objects = 0;
    std::vector<SaveFileMachine> machines;
};

struct SaveFileInspection {
    struct Property {
        std::string name;
        std::string value;
    };
    // A setting that an import leaves out.
    struct Skipped {
        std::string setting;
        std::string reason;
    };
    SaveFileMachine machine;
    std::vector<Property> properties;
    std::vector<std::string> imported;
    std::vector<Skipped> skipped;
};

struct SaveFileImportPlan {
    SaveFileInspection inspection;
    std::string image;    // full paths of the files the import writes
    std::string config;
    bool imageExists = false;       // and will be overwritten
    bool configExists = false;
    bool sessionReplaced = false;   // the session has settings of its own
    bool machineReset = false;      // a machine is constructed and will be reset
    bool machineRunning = false;
    // Why the import cannot start; empty when it can.
    std::string problem;
};

struct SaveFileImportRequest {
    std::string file;
    std::string machine;   // in any case
    // The new disk image; empty: <machine>.img in the current folder.  The
    // configuration goes beside it with the ending .sim.
    std::string image;
    // What the operator agreed to on the review page.  An import that turns
    // out to need one it was not given is refused.
    bool overwriteFiles = false;
    bool replaceSession = false;
    bool resetMachine = false;
};

struct SaveFileImportResult {
    std::string image;
    std::string config;
    // Listeners that could not start; the machine is imported all the same.
    std::vector<std::string> warnings;
};

}  // namespace sim36::monitor
