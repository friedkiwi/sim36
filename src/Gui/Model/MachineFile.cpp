#include "Gui/Model/MachineFile.h"

#include <algorithm>
#include <exception>

#include "Monitor/CommandLine.h"
#include "Monitor/CommandRegistry.h"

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

std::optional<OpenFile::Stamp> OpenFile::stampOf(const std::string& path)
{
    if (path.empty()) return std::nullopt;
    const std::filesystem::path file = std::filesystem::u8path(path);
    std::error_code size, time;
    Stamp s;
    s.size = std::filesystem::file_size(file, size);
    s.written = std::filesystem::last_write_time(file, time);
    if (size || time) return std::nullopt;
    return s;
}

void OpenFile::opening(const std::string& path)
{
    path_ = path;
    stamp_ = stampOf(path);
}

void OpenFile::opened(bool complete, const std::string& settings)
{
    complete_ = complete;
    settings_ = settings;
}

void OpenFile::saved(const std::string& path, const std::string& settings)
{
    opening(path);
    opened(true, settings);
}

bool OpenFile::isOpen(const std::string& path) const
{
    if (path.empty() || path_.empty()) return false;
    std::error_code ec;
    return path == path_ || std::filesystem::equivalent(std::filesystem::u8path(path), std::filesystem::u8path(path_), ec);
}

void OpenFile::commandSaving(const std::string& path) { before_ = stampOf(path); }

void OpenFile::commandSaved(const std::string& path, const std::string& settings)
{
    // The command also ends well when its question was answered no.
    if (isOpen(path) && !(stampOf(path) == before_)) saved(path_, settings);
}

OpenFile::Overwrite OpenFile::overwrite(const std::string& path) const
{
    if (!isOpen(path)) return Overwrite::Safe;
    const std::optional<Stamp> now = stampOf(path);
    if (!now) return Overwrite::Safe;   // gone: nothing to lose
    if (!complete_) return Overwrite::Unread;
    return now == stamp_ ? Overwrite::Safe : Overwrite::Changed;
}

std::string savedFile(const std::string& line)
{
    try {
        const std::vector<std::string> words = monitor::CommandRegistry::canonicalize(monitor::CommandLine::tokenize(line));
        const bool saves = words.size() >= 3 && monitor::equalsIgnoreCase(words[0], "save") &&
                           monitor::equalsIgnoreCase(words[1], "config") && !monitor::equalsIgnoreCase(words[2], "stdout");
        return saves ? words[2] : std::string();
    } catch (const std::exception&) {
        return {};
    }
}

bool endsSession(const std::string& line)
{
    try {
        const std::vector<std::string> words = monitor::CommandRegistry::canonicalize(monitor::CommandLine::tokenize(line));
        return !words.empty() &&
               (monitor::equalsIgnoreCase(words[0], "quit") || monitor::equalsIgnoreCase(words[0], "panic"));
    } catch (const std::exception&) {
        return false;   // the session says what is wrong with it
    }
}

}  // namespace sim36::gui
