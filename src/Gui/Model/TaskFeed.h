// What the core reports about its long work, kept for the window until it
// looks.  Progress replaces progress that was not looked at, so the feed
// stays short however fast a download reports.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "Host/OperatorIo.h"

namespace sim36::gui {

struct TaskEvent {
    enum class What { Began, Advanced, Ended, InstallBegan, InstallEnded };
    What what = What::Began;
    host::TaskKind kind = host::TaskKind::Download;   // Began
    std::string label;                                // Began, InstallBegan
    host::TaskProgress progress;                      // Advanced
    host::TaskEnd end = host::TaskEnd::Succeeded;     // Ended
    host::InstallReport report;                       // InstallEnded
};

class TaskFeed {
public:
    // True when the window has not been told of anything since take().
    bool put(TaskEvent event);
    std::vector<TaskEvent> take() { return std::exchange(events_, {}); }

private:
    std::vector<TaskEvent> events_;
};

// A progress bar's position, 0 to `range`; -1 while the end is not known.
int taskPosition(const host::TaskProgress& progress, int range);

}  // namespace sim36::gui
