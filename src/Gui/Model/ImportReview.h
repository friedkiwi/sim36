// What importing a machine from an OS/400 save file asks the operator to
// agree to, for the wizard's review page.
#pragma once

#include <string>
#include <vector>

#include "Monitor/SaveFileImport.h"

namespace sim36::gui {

enum class ImportStep {
    StopMachine,
    ResetMachine,
    DiscardSettings,   // the open file does not have them
    DiscardEdits,      // on the Configuration tab
    CreateDisk,
    OverwriteDisk,
    CreateConfig,
    OverwriteConfig,
};

// `unsaved` and `edited`: the session's settings and the Configuration tab
// have changes that the import loses.
std::vector<ImportStep> importSteps(const monitor::SaveFileImportPlan& plan, bool unsaved, bool edited);

// The import, with the operator's yes to all that the plan says, and to
// nothing else.
monitor::SaveFileImportRequest agreedImport(const std::string& file, const monitor::SaveFileImportPlan& plan);

}  // namespace sim36::gui
