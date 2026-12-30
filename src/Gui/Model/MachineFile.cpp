#include "Gui/Model/MachineFile.h"

#include <algorithm>

namespace sim36::gui {

configuration::EmulatorConfig newMachine(const std::string& disk, const std::string& outputFolder)
{
    configuration::EmulatorConfig c;
    c.volumePath = disk;
    c.applyDefaultStationsIfNoneDeclared();
    for (configuration::StationConfig& s : c.stations)
        if (s.isPrinter()) s.changeOutput("tray", outputFolder);
    return c;
}

FileLoss fileLoss(const std::vector<monitor::UnsavedLine>& lines)
{
    FileLoss loss;
    for (const monitor::UnsavedLine& l : lines) {
        if (l.kind == monitor::UnsavedLine::Kind::Comment) loss.comments = true;
        else if (l.kind == monitor::UnsavedLine::Kind::Credential) loss.credential = true;
        else if (!l.verb.empty() && std::find(loss.commands.begin(), loss.commands.end(), l.verb) == loss.commands.end())
            loss.commands.push_back(l.verb);
        // A line that is no command at all counts as a comment.
        else if (l.verb.empty()) loss.comments = true;
    }
    return loss;
}

}  // namespace sim36::gui
