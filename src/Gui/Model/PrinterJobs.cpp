#include "Gui/Model/PrinterJobs.h"

#include <algorithm>
#include <filesystem>

namespace sim36::gui {

namespace {

// Negative, zero or positive, as a sorts before, with or after b.
template <typename T>
int compare(const T& a, const T& b)
{
    if (a < b) return -1;
    return b < a ? 1 : 0;
}

int compareColumn(const TrayJob& a, const TrayJob& b, JobColumn column)
{
    switch (column) {
    case JobColumn::Time: return 0;   // the age decides
    case JobColumn::Printer: return compare(a.job.station, b.job.station);
    case JobColumn::Title: return compare(a.job.title, b.job.title);
    case JobColumn::Pages: return compare(a.job.pages, b.job.pages);
    case JobColumn::State: return compare(static_cast<int>(a.job.state), static_cast<int>(b.job.state));
    }
    return 0;
}

int compareAge(const TrayJob& a, const TrayJob& b)
{
    if (const int c = compare(a.job.started, b.job.started)) return c;
    if (const int c = compare(a.job.sequence, b.job.sequence)) return c;
    return compare(a.folder, b.folder);
}

bool sameFolder(const std::string& a, const std::string& b)
{
    std::error_code ec;
    return a == b || std::filesystem::equivalent(std::filesystem::u8path(a), std::filesystem::u8path(b), ec);
}

}  // namespace

TrayPrinters trayPrinters(const configuration::EmulatorConfig& definition)
{
    TrayPrinters found;
    for (const configuration::StationConfig& s : definition.stations) {
        if (!s.isPrinter()) continue;
        if (found.defaultPrinter.empty() || s.id() < found.defaultPrinter) found.defaultPrinter = s.id();
        if (s.printerOutput != "tray") continue;
        found.stations.push_back(s.id());
        const bool known = std::any_of(found.folders.begin(), found.folders.end(),
                                       [&s](const std::string& f) { return sameFolder(f, s.printerOutputPath); });
        if (!known) found.folders.push_back(s.printerOutputPath);
    }
    return found;
}

void sortJobs(std::vector<TrayJob>& jobs, JobColumn column, bool ascending)
{
    std::sort(jobs.begin(), jobs.end(), [column, ascending](const TrayJob& a, const TrayJob& b) {
        int order = compareColumn(a, b, column);
        if (order == 0) order = compareAge(a, b);
        return ascending ? order < 0 : order > 0;
    });
}

std::string jobKey(const TrayJob& job) { return job.folder + "/" + job.job.id; }

bool isUnread(const TrayJob& job) { return !job.job.read && job.job.state != host::PrintTrayJob::State::Printing; }

int unreadJobs(const std::vector<TrayJob>& jobs)
{
    return static_cast<int>(std::count_if(jobs.begin(), jobs.end(), isUnread));
}

std::string suggestedFileName(const host::PrintTrayJob& job)
{
    constexpr int kColumns = 60;
    const std::string refused = "<>:\"/\\|?*";
    std::string name;
    for (char c : job.title) {
        if (static_cast<unsigned char>(c) < 0x20 || refused.find(c) != std::string::npos) c = ' ';
        if (c != ' ' || (!name.empty() && name.back() != ' ')) name += c;
    }
    bool cut = false;
    name = host::printerColumns(name, kColumns, cut);
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    // Also keeps clear of device names such as CON.
    return name.size() < 5 ? job.id : name;
}

PagePlacement placeOnPaper(const host::PrinterForm& form, int width, int height, int dpiX, int dpiY)
{
    // Device units a point.
    const double unitX = dpiX / 72.0;
    const double unitY = dpiY / 72.0;
    const double scale = std::min(width / (form.width * unitX), height / (form.height * unitY));
    PagePlacement p;
    p.scaleX = scale * unitX;
    p.scaleY = scale * unitY;
    p.x = (width - form.width * p.scaleX) / 2;
    p.y = (height - form.height * p.scaleY) / 2;
    return p;
}

}  // namespace sim36::gui
