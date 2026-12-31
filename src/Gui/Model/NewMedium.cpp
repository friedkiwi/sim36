#include "Gui/Model/NewMedium.h"

#include "Monitor/ConfigurationRenderer.h"

namespace sim36::gui {

namespace {

std::string quoted(const std::string& word) { return monitor::ConfigurationRenderer::quoteArgument(word); }

}  // namespace

long long disketteKilobytes(const storage::BlankMedia::DisketteFormat& format) { return format.totalBytes() / 1024; }

std::vector<storage::BlankMedia::DisketteFormat> offeredDiskettes()
{
    std::vector<storage::BlankMedia::DisketteFormat> offered;
    // INIT has no format with 512-byte sectors for a two-sided diskette.
    for (const auto& f : storage::BlankMedia::disketteFormats())
        if (f.dataSectorBytes != 512) offered.push_back(f);
    return offered;
}

DisketteUse disketteUse(const storage::BlankMedia::DisketteFormat& format)
{
    return format.diskette1 ? DisketteUse::BasicExchange
           : format.dataSectorBytes == 1024 ? DisketteUse::Save : DisketteUse::Exchange;
}

std::size_t defaultDiskette(const std::vector<storage::BlankMedia::DisketteFormat>& offered, const std::string& model)
{
    const bool eightInch = model != "5363" && model != "5364";
    for (std::size_t i = 0; i < offered.size(); ++i)
        if (offered[i].eightInch == eightInch && disketteUse(offered[i]) == DisketteUse::Save) return i;
    return 0;
}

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
