// The images last used in a drive, for its Recent menu.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace sim36::gui {

class RecentMedia {
public:
    static constexpr std::size_t kMost = 10;

    // To the front.  False when it was there already.
    bool add(const std::string& path);
    void remove(const std::string& path);
    void clear() { paths_.clear(); }
    const std::vector<std::string>& paths() const { return paths_; }

    // As kept between runs: a path a line.
    std::string text() const;
    static RecentMedia fromText(const std::string& text);

    // "&1  save.img  (C:\images)"
    std::string label(std::size_t at) const;

private:
    std::vector<std::string> paths_;
};

}  // namespace sim36::gui
