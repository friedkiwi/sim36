// The machine a new file starts with, and what saving over a file loses.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Monitor/CommandFileReview.h"

namespace sim36::gui {

// The built-in machine with `disk` (or none).
configuration::EmulatorConfig newMachine(const std::string& disk);

struct FileLoss {
    bool comments = false;
    bool credential = false;
    std::vector<std::string> commands;   // each verb once, in the file's order

    bool any() const { return comments || credential || !commands.empty(); }
};
FileLoss fileLoss(const std::vector<monitor::UnsavedLine>& lines);

// The open file against the disk and the session.  `settings` is
// SessionStatus::settings.
class OpenFile {
public:
    enum class Overwrite {
        Safe,
        Unread,    // the session does not have all that the file says
        Changed,   // another program wrote it since
    };

    // Before the file is read.
    void opening(const std::string& path);
    // `complete`: it was read to its end.
    void opened(bool complete, const std::string& settings);
    void saved(const std::string& path, const std::string& settings);
    // A command wrote `path`, which may be the open file.
    void commandSaved(const std::string& path, const std::string& settings);
    // For saving to `path`.  Safe for any file but the open one.
    Overwrite overwrite(const std::string& path) const;
    // Leaving now loses settings.
    bool unsaved(const std::string& settings) const { return settings != settings_; }

private:
    struct Stamp {
        std::uintmax_t size = 0;
        std::filesystem::file_time_type written;
        bool operator==(const Stamp& o) const { return size == o.size && written == o.written; }
    };
    static std::optional<Stamp> stampOf(const std::string& path);
    bool isOpen(const std::string& path) const;

    std::string path_, settings_;
    std::optional<Stamp> stamp_;
    bool complete_ = true;
};

// The words of a command line, the command by its own name whatever the
// spelling: "quit" for `EXIT`.  Empty when there is none.
std::vector<std::string> commandWords(const std::string& line);

}  // namespace sim36::gui
