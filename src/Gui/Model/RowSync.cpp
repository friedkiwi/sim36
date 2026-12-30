#include "Gui/Model/RowSync.h"

#include <algorithm>
#include <unordered_map>

#include <fmt/format.h>

#include "Host/HostClock.h"

namespace sim36::gui {

RowPosition followRows(const std::vector<std::string>& before, const std::vector<std::string>& after,
                       const RowPosition& position)
{
    std::unordered_map<std::string, int> rows;
    for (std::size_t i = 0; i < after.size(); ++i) rows.emplace(after[i], static_cast<int>(i));
    const int count = static_cast<int>(before.size());
    auto moved = [&](int row) {
        if (row < 0 || row >= count) return -1;
        const auto it = rows.find(before[static_cast<std::size_t>(row)]);
        return it == rows.end() ? -1 : it->second;
    };

    RowPosition next;
    for (int row : position.selected)
        if (const int now = moved(row); now >= 0) next.selected.push_back(now);
    std::sort(next.selected.begin(), next.selected.end());

    const int last = static_cast<int>(after.size()) - 1;
    next.focused = moved(position.focused);
    // The focused row is gone: the keyboard stays where it was.
    if (next.focused < 0 && position.focused >= 0) next.focused = std::min(position.focused, last);

    if (position.top <= 0) return next;
    next.top = std::clamp(position.top, 0, std::max(0, last));
    for (int row = position.top; row < count; ++row)
        if (const int now = moved(row); now >= 0) {
            next.top = now;
            break;
        }
    return next;
}

std::string localTimeText(std::time_t t)
{
    if (t == 0) return {};
    const std::tm tm = host::HostClock::local(t);
    return fmt::format("{:04}-{:02}-{:02} {:02}:{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                       tm.tm_min);
}

}  // namespace sim36::gui
