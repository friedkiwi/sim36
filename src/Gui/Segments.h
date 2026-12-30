// Red seven-segment digits, as on the machine's panels.
#pragma once

#include <windows.h>

#include <string>

namespace sim36::gui {

// The width of `digits` digits at this height.
int segmentWidth(int digits, int height);
// Hexadecimal digits, '-', '_', '=', '~' as the panel's bars and ' ' for a
// dark one, filling `r`; anything else is dark.  Unlit segments show faintly.
void drawSegments(HDC dc, const RECT& r, const std::wstring& digits);

}  // namespace sim36::gui
