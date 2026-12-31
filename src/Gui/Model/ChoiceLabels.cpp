#include "Gui/Model/ChoiceLabels.h"

#include <algorithm>
#include <cctype>

#include "Devices/DeviceCodes.h"
#include "Gui/resource.h"

namespace sim36::gui {

namespace {

constexpr struct {
    const char* field;
    const char* value;
    unsigned id;
} kLabels[] = {
    {"model", "auto", IDS_CHOICE_AUTOMATIC},
    {"model", "advanced36", IDS_CHOICE_ADVANCED36},
    {"model", "9402-236", IDS_CHOICE_9402_236},
    {"model", "9402-436", IDS_CHOICE_9402_436},
    {"model", "5360-s3", IDS_CHOICE_5360_S3},
    {"storage", "default", IDS_CHOICE_DEFAULT},
    {"csp-attachments", "default", IDS_CHOICE_STANDARD},
    {"csp-attachments", "slca-e", IDS_CHOICE_SLCA_E},
    {"csp-attachments", "none", IDS_CHOICE_NONE},
    {"ipl-source", "disk", IDS_CHOICE_DISK},
    {"ipl-source", "diskette", IDS_CHOICE_DISKETTE},
    {"ipl-source", "tape", IDS_CHOICE_TAPE},
    {"ipl-type", "unattend", IDS_CHOICE_UNATTENDED},
    {"ipl-type", "attend", IDS_CHOICE_ATTENDED},
    {"role", "console", IDS_CHOICE_CONSOLE},
    {"role", "display", IDS_CHOICE_DISPLAY},
    {"role", "printer", IDS_CHOICE_PRINTER},
    {"device-code", "00", IDS_CHOICE_MONOCHROME},
    {"device-code", "20", IDS_CHOICE_COLOUR},
    {"device-code", "19", IDS_CHOICE_PC},
    {"device-code", "PB", IDS_CHOICE_5256_5262},
    {"access", "default", IDS_CHOICE_DEFAULT},
    {"access", "gui", IDS_CHOICE_TAB},
    {"access", "multiplex", IDS_CHOICE_MULTIPLEXER},
    {"access", "listener", IDS_CHOICE_LISTENER},
    {"access", "twx1", IDS_CHOICE_TWX1},
    {"access", "not-plugged", IDS_CHOICE_NOT_PLUGGED},
    {"output", "tn5250", IDS_CHOICE_TN5250},
    {"output", "console", IDS_CHOICE_PRINTERS_TAB},
    {"output", "file", IDS_CHOICE_RAW_FILE},
    {"output", "txtout", IDS_CHOICE_TEXT_FILES},
    {"output", "pdfout", IDS_CHOICE_PDF_FILES},
    {"output", "tray", IDS_CHOICE_TRAY},
    {"paper", "green", IDS_CHOICE_GREEN},
    {"paper", "blue", IDS_CHOICE_BLUE},
    {"paper", "gray", IDS_CHOICE_GRAY},
    {"paper", "orange", IDS_CHOICE_ORANGE},
    {"paper", "white", IDS_CHOICE_WHITE},
};

bool same(const std::string& a, const std::string& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        return std::tolower(x) == std::tolower(y);
    });
}

}  // namespace

ChoiceLabel choiceLabel(const std::string& field, const std::string& value)
{
    for (const auto& l : kLabels)
        if (field == l.field && same(value, l.value)) return {l.id, {}};
    if (field == "device-code") {
        if (devices::DeviceCodes::isDbcsDisplay(value)) return {IDS_CHOICE_DBCS, {}};
        for (bool printer : {false, true})
            for (const devices::DeviceCodes::Named& d : devices::DeviceCodes::list(printer))
                if (same(d.code, value) && *d.description != 0) return {0, d.description};
    }
    return {0, value};
}

}  // namespace sim36::gui
