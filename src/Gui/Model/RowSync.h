// Where a list's selection and scroll position go when its rows change.
#pragma once

#include <ctime>
#include <string>
#include <vector>

namespace sim36::gui {

struct RowPosition {
    std::vector<int> selected;   // ascending
    int focused = -1;
    int top = 0;                 // the first row in view
};

// `position` in the rows `before`, moved to the same rows in `after`.  Keys
// are unique.  A list at its top stays there, so new rows come into view.
RowPosition followRows(const std::vector<std::string>& before, const std::vector<std::string>& after,
                       const RowPosition& position);

// 2026-12-30 09:05 in the host's time zone; empty for 0.
std::string localTimeText(std::time_t t);

}  // namespace sim36::gui
