#include "Devices/DeviceCodes.h"

#include <cctype>
#include <vector>

namespace sim36::devices {

namespace {

struct Row {
    const char* code;
    uint8_t family;
    uint8_t type;
    const char* description;   // the device, from SC21-9052; empty when not known
};

// Transcribed from the two tables in the order the guest scans them, first
// occurrence winning, which is the entry SSP itself settles on because it
// scans forwards and stops at the first match.
const std::vector<Row>& rows()
{
    static const std::vector<Row> table = {
        // --- displays
        {"01", 0xC2, 0x00, "5251 Model 11"},
        {"00", 0xC2, 0x00, "any monochrome display"},
        {"10", 0xC2, 0x80, "5291 Model 1 or 2"},
        {"15", 0xC2, 0x10, "3196"},
        {"11", 0xC2, 0x20, "3180 Model 2"},
        {"21", 0xC2, 0x40, "5292 Model 1"},
        {"25", 0xC2, 0x40, "3179 Model 2"},
        {"20", 0xC2, 0x40, "any colour display"},
        {"22", 0xC2, 0x41, "5292 Model 2"},
        {"16", 0xC2, 0x24, "3197 Model D"},
        {"26", 0xC2, 0x50, "3197 Model C"},
        {"19", 0xC2, 0x18, "personal computer as a 3196"},
        {"30", 0x02, 0x00, "any DBCS display"},
        {"31", 0x02, 0x00, "DBCS display"},
        {"32", 0x02, 0x00, "DBCS display"},
        {"34", 0x02, 0x00, "DBCS display"},
        {"35", 0x02, 0x00, "DBCS display"},
        {"36", 0x02, 0x00, "DBCS display"},
        // --- printers
        {"PD", 0x2D, 0x11, "any 5219"},
        {"DA", 0x2D, 0x11, "5219 Model D01"},
        {"DB", 0x2D, 0x11, "5219 Model D02"},
        {"AA", 0x20, 0x11, "5256 or 5262"},
        {"PB", 0x20, 0x11, "any 5256 or 5262"},
        {"AB", 0x60, 0x11, "5256 or 5262"},
        {"AC", 0xA0, 0x11, "5256 or 5262"},
        {"CA", 0x28, 0x24, "5225"},
        {"PC", 0x28, 0x24, "any 5224 or 5225"},
        {"BA", 0x24, 0x24, "5224"},
        {"BB", 0x64, 0x24, "5224"},
        {"CB", 0x68, 0x24, "5225"},
        {"CC", 0xA8, 0x24, "5225"},
        {"CD", 0xE8, 0x24, "5225"},
        {"EA", 0x2C, 0x11, "4214 Model 2"},
        {"PG", 0x2C, 0x11, "any 4214"},
        {"KA", 0x23, 0x24, "4234 Model 2"},
        {"PK", 0x23, 0x24, "any 4234"},
        {"PM", 0xA5, 0x24, "4245"},
        {"MA", 0xA5, 0x24, ""},
        {"MB", 0xA5, 0x24, ""},
        {"BL", 0x26, 0x24, ""},
        {"PF", 0x26, 0x24, ""},
        {"CK", 0x2A, 0x24, ""},
        {"CL", 0x6A, 0x24, ""},
        {"PE", 0x2E, 0x24, ""},
        {"GA", 0x2E, 0x24, ""},
        {"GB", 0x2E, 0x24, ""},
        {"GD", 0x2E, 0x24, ""},
        {"GE", 0x2E, 0x24, ""},
        {"GF", 0x2E, 0x24, ""},
        {"SA", 0x2E, 0x24, ""},
        {"SB", 0x2E, 0x24, ""},
        {"SC", 0x2E, 0x24, ""},
        {"SD", 0x2E, 0x24, ""},
        {"PS", 0x2E, 0x24, "5227"},
        {"PH", 0x2B, 0x24, "4224 IPDS"},
        {"HA", 0x2B, 0x24, ""},
        {"HB", 0x2B, 0x24, ""},
    };
    return table;
}

std::string trimUpper(const std::string& s)
{
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    std::string r = s.substr(b, e - b);
    for (char& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return r;
}

}  // namespace

bool DeviceCodes::tryLookup(const std::string& code, Entry& entry)
{
    entry = Entry{};
    if (code.empty()) return false;
    const std::string key = trimUpper(code);
    for (const Row& r : rows()) {
        if (key == r.code) {
            entry.family = r.family;
            entry.type = r.type;
            return true;
        }
    }
    return false;
}

bool DeviceCodes::isPrinterRoleCode(const std::string& code)
{
    return code.size() == 2 && std::toupper(static_cast<unsigned char>(code[0])) == kPrinterRoleCode[0] &&
           std::toupper(static_cast<unsigned char>(code[1])) == kPrinterRoleCode[1];
}

bool DeviceCodes::isDbcsDisplay(const std::string& code)
{
    Entry entry;
    return tryLookup(code, entry) && entry.family == 0x02;
}

std::vector<DeviceCodes::Named> DeviceCodes::list(bool printers)
{
    std::vector<Named> codes;
    for (const Row& r : rows())
        if (Entry{r.family, r.type}.isPrinter() == printers) codes.push_back({r.code, r.description});
    return codes;
}

std::string DeviceCodes::knownCodes(bool printers)
{
    std::string s;
    for (const Row& r : rows()) {
        Entry e{r.family, r.type};
        if (e.isPrinter() != printers) continue;
        if (!s.empty()) s.push_back(' ');
        s += r.code;
    }
    return s;
}

}  // namespace sim36::devices
