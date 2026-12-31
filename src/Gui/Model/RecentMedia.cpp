#include "Gui/Model/RecentMedia.h"

#include <algorithm>

namespace sim36::gui {

namespace {

constexpr std::size_t kFolder = 50;   // bytes of a folder in a menu

// Windows takes either slash and either case.
std::string folded(std::string path)
{
    for (char& c : path) c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return path;
}

}  // namespace

bool RecentMedia::add(const std::string& path)
{
    if (path.empty() || path.find('\n') != std::string::npos || (!paths_.empty() && paths_.front() == path)) return false;
    remove(path);
    paths_.insert(paths_.begin(), path);
    if (paths_.size() > kMost) paths_.resize(kMost);
    return true;
}

void RecentMedia::remove(const std::string& path)
{
    const std::string gone = folded(path);
    paths_.erase(std::remove_if(paths_.begin(), paths_.end(), [&](const std::string& p) { return folded(p) == gone; }),
                 paths_.end());
}

std::string RecentMedia::text() const
{
    std::string out;
    for (const std::string& p : paths_) out += p + "\n";
    return out;
}

RecentMedia RecentMedia::fromText(const std::string& text)
{
    RecentMedia out;
    for (std::size_t from = 0; from < text.size() && out.paths_.size() < kMost;) {
        const std::size_t end = std::min(text.find('\n', from), text.size());
        if (end > from) out.paths_.push_back(text.substr(from, end - from));
        from = end + 1;
    }
    return out;
}

std::string RecentMedia::label(std::size_t at) const
{
    const std::string& path = paths_[at];
    const std::size_t slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    std::string folder = slash == std::string::npos ? std::string() : path.substr(0, slash);
    if (folder.size() > kFolder) {
        std::size_t from = folder.size() - kFolder;
        while (from < folder.size() && (static_cast<unsigned char>(folder[from]) & 0xC0) == 0x80) ++from;
        folder = "..." + folder.substr(from);
    }
    std::string rest = "  " + name + (folder.empty() ? std::string() : "  (" + folder + ")");
    for (std::size_t i = 0; (i = rest.find('&', i)) != std::string::npos; i += 2) rest.insert(i, 1, '&');
    return (at < 9 ? "&" + std::to_string(at + 1) : "1&0") + rest;
}

}  // namespace sim36::gui
