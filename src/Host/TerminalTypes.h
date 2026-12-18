// The RFC 1205 section 2 display terminal types and the screen each one
// is: what a TN5250 client claims to be when it answers TERMINAL-TYPE.
//
// RFC 1205's own table, verbatim in content:
//
//   IBM-5555-C01   24 x 80 Double-Byte Character Set color display
//   IBM-5555-B01   24 x 80 Double-Byte Character Set (DBCS)
//   IBM-3477-FC    27 x 132 color display
//   IBM-3477-FG    27 x 132 monochrome display
//   IBM-3180-2     27 x 132 monochrome display
//   IBM-3179-2     24 x 80 color display
//   IBM-3196-A1    24 x 80 monochrome display
//   IBM-5292-2     24 x 80 color display
//   IBM-5291-1     24 x 80 monochrome display
//   IBM-5251-11    24 x 80 monochrome display
//
// A 27x132 display is one that takes Clear Unit Alternate (ESC 20), the
// command that switches it to 27 rows by 132 columns.  Every display starts,
// and returns on Clear Unit (ESC 40), at 24x80.
#pragma once

#include <string>

namespace sim36::host {

struct DisplayScreen {
    int rows = 0;   // 0: the terminal type is not one RFC 1205 names
    int columns = 0;
    bool known() const { return rows != 0; }
    bool wide() const { return rows == 27 && columns == 132; }
};

class TerminalTypes {
public:
    // The largest screen the display terminal type can show; unknown (rows
    // 0) for a type RFC 1205 does not list, whatever its case.
    static DisplayScreen displayScreen(const std::string& terminalType);
    // True for a type in RFC 1205 section 2's display list.
    static bool isDisplay(const std::string& terminalType) { return displayScreen(terminalType).known(); }
    // "24x80", "27x132", or "unknown size".
    static std::string describe(const DisplayScreen& screen);
};

}  // namespace sim36::host
