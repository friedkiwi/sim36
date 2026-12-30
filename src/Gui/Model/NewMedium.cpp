#include "Gui/Model/NewMedium.h"

#include "Monitor/ConfigurationRenderer.h"

namespace sim36::gui {

namespace {

std::string quoted(const std::string& word) { return monitor::ConfigurationRenderer::quoteArgument(word); }

}  // namespace

long long disketteKilobytes(const storage::BlankMedia::DisketteFormat& format) { return format.totalBytes() / 1024; }

std::string createDisketteCommand(const std::string& path, const storage::BlankMedia::DisketteFormat& format)
{
    return "create diskette0 " + quoted(path) + " " + format.typeName() + " " + std::to_string(format.dataSectorBytes) +
           " --yes";
}

std::string createTapeCommand(const std::string& path, const std::string& volume)
{
    return "create tape0 " + quoted(path) + " " + quoted(volume) + " --yes";
}

}  // namespace sim36::gui
