#include "Monitor/CommandFileReview.h"

#include <filesystem>
#include <fstream>

#include "Monitor/CommandLine.h"
#include "Monitor/CommandRegistry.h"
#include "Monitor/ConfigurationRenderer.h"
#include "Monitor/SimulatorSession.h"

namespace sim36::monitor {

std::vector<UnsavedLine> CommandFileReview::unsavedLines(const std::string& path)
{
    std::vector<UnsavedLine> unsaved;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec) return unsaved;
    std::ifstream in(path);
    if (!in || std::filesystem::is_directory(path, ec)) throw MonitorError("cannot read " + path);

    int number = 0;
    std::string line;
    while (std::getline(in, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        bool comment = false;
        std::vector<std::string> words;
        try {
            words = CommandLine::tokenize(line, comment);
        } catch (const FormatError&) {
            // Not a command at all, so not one that is written back.
            unsaved.push_back({number, UnsavedLine::Kind::Command, {}});
            continue;
        }
        if (!words.empty()) {
            words = CommandRegistry::canonicalize(std::move(words));
            if (CommandRegistry::carriesSecret(words))
                unsaved.push_back({number, UnsavedLine::Kind::Credential, words[0]});
            else if (!CommandRegistry::isSetting(words))
                unsaved.push_back({number, UnsavedLine::Kind::Command, words[0]});
        }
        if (comment && !ConfigurationRenderer::isOwnComment(line))
            unsaved.push_back({number, UnsavedLine::Kind::Comment, {}});
    }
    if (in.bad()) throw MonitorError("cannot read " + path);
    return unsaved;
}

}  // namespace sim36::monitor
