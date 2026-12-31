// What the window calls a release of `autoinstall`: "SSP Release 5.1", or
// "SSP Release 5.1 (Model 5362 CSP)" when it installs on that model's own CSP.
#pragma once

#include <string>

#include "Install/ReleaseDefinition.h"

namespace sim36::gui {

struct ReleaseLabel {
    std::string number;     // "5.1"
    std::string cspModel;   // "5362"; empty on the advanced36 CSP
};

inline ReleaseLabel releaseLabel(const install::ReleaseDefinition& d)
{
    ReleaseLabel out;
    out.number = d.id.substr(1, d.id.find('-') - 1);   // "r5.1-csp"
    if (d.cspType == "microcode") out.cspModel = d.model;
    return out;
}

}  // namespace sim36::gui
