// The Printers tab without its windows: whose jobs it lists, their order,
// and where a page goes on paper.
#pragma once

#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Host/PrintTray.h"
#include "Host/PrinterPages.h"

namespace sim36::gui {

struct TrayPrinters {
    std::vector<std::string> stations;   // the printers with `output tray`
    std::vector<std::string> folders;    // their folders, each once
    std::string defaultPrinter;          // the first printer of any kind; empty: none
    bool operator==(const TrayPrinters& o) const
    {
        return stations == o.stations && folders == o.folders && defaultPrinter == o.defaultPrinter;
    }
};
TrayPrinters trayPrinters(const configuration::EmulatorConfig& definition);

struct TrayJob {
    std::string folder;
    host::PrintTrayJob job;
};

enum class JobColumn { Time, Printer, Title, Pages, State };

// Equal rows go by age, in the same direction.
void sortJobs(std::vector<TrayJob>& jobs, JobColumn column, bool ascending);

std::string jobKey(const TrayJob& job);
// A job that is printing is not unread yet.
bool isUnread(const TrayJob& job);
int unreadJobs(const std::vector<TrayJob>& jobs);

// A file name for the job, from its title, without an extension.
std::string suggestedFileName(const host::PrintTrayJob& job);

// Points of the form to device units: x + point * scaleX.
struct PagePlacement {
    double x = 0, y = 0;
    double scaleX = 1, scaleY = 1;
};
// The form as large as `width` by `height` device units allow, in proportion
// and centred.  The resolution of the two directions may differ.
PagePlacement placeOnPaper(const host::PrinterForm& form, int width, int height, int dpiX, int dpiY);

}  // namespace sim36::gui
