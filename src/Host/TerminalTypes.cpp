#include "Host/TerminalTypes.h"

#include <cctype>

namespace sim36::host {

namespace {

struct Row {
    const char* type;
    int rows;
    int columns;
};

const Row kDisplays[] = {
    {"IBM-5555-C01", 24, 80}, {"IBM-5555-B01", 24, 80}, {"IBM-3477-FC", 27, 132}, {"IBM-3477-FG", 27, 132},
    {"IBM-3180-2", 27, 132},  {"IBM-3179-2", 24, 80},   {"IBM-3196-A1", 24, 80},  {"IBM-5292-2", 24, 80},
    {"IBM-5291-1", 24, 80},   {"IBM-5251-11", 24, 80},
};

bool equalsIgnoreCase(const char* a, const std::string& b)
{
    std::size_t i = 0;
    for (; a[i] != '\0'; i++) {
        if (i >= b.size()) return false;
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return i == b.size();
}

}  // namespace

DisplayScreen TerminalTypes::displayScreen(const std::string& terminalType)
{
    for (const Row& r : kDisplays)
        if (equalsIgnoreCase(r.type, terminalType)) return DisplayScreen{r.rows, r.columns};
    return DisplayScreen{};
}

std::string TerminalTypes::describe(const DisplayScreen& screen)
{
    if (!screen.known()) return "unknown size";
    return std::to_string(screen.rows) + "x" + std::to_string(screen.columns);
}

}  // namespace sim36::host
