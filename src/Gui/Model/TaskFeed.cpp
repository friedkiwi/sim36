#include "Gui/Model/TaskFeed.h"

#include <algorithm>

namespace sim36::gui {

namespace {

constexpr int kPositions = 200;

}  // namespace

bool TaskFeed::put(TaskEvent event)
{
    const bool first = events_.empty();
    const bool advanced = event.what == TaskEvent::What::Advanced;
    if (first && advanced && shown_ && shown_->step == event.progress.step && shown_->steps == event.progress.steps &&
        shown_->text == event.progress.text && taskPosition(*shown_, kPositions) == taskPosition(event.progress, kPositions))
        return false;
    if (advanced) shown_ = event.progress;
    else shown_.reset();
    if (advanced && !first && events_.back().what == TaskEvent::What::Advanced)
        events_.back() = std::move(event);
    else
        events_.push_back(std::move(event));
    return first;
}

int taskPosition(const host::TaskProgress& p, int range)
{
    // A step under way is not done yet.
    const long long done = p.steps > 0 ? p.step - 1 : p.done;
    const long long total = p.steps > 0 ? p.steps : p.total;
    if (total <= 0 || done < 0) return -1;
    return static_cast<int>(std::min(done, total) * range / total);
}

}  // namespace sim36::gui
