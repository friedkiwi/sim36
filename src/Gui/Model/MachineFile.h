// The machine a new file starts with, and what saving over a file loses.
#pragma once

#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Monitor/CommandFileReview.h"

namespace sim36::gui {

// The built-in machine with `disk` (or none), its printers printing to
// `outputFolder`.
configuration::EmulatorConfig newMachine(const std::string& disk, const std::string& outputFolder);

struct FileLoss {
    bool comments = false;
    bool credential = false;
    std::vector<std::string> commands;   // each verb once, in the file's order

    bool any() const { return comments || credential || !commands.empty(); }
};
FileLoss fileLoss(const std::vector<monitor::UnsavedLine>& lines);

}  // namespace sim36::gui
