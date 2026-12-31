#include "Gui/Model/ImportReview.h"

namespace sim36::gui {

std::vector<ImportStep> importSteps(const monitor::SaveFileImportPlan& plan, bool unsaved, bool edited)
{
    std::vector<ImportStep> steps;
    if (plan.machineRunning) steps.push_back(ImportStep::StopMachine);
    else if (plan.machineReset) steps.push_back(ImportStep::ResetMachine);
    if (unsaved) steps.push_back(ImportStep::DiscardSettings);
    if (edited) steps.push_back(ImportStep::DiscardEdits);
    steps.push_back(plan.imageExists ? ImportStep::OverwriteDisk : ImportStep::CreateDisk);
    steps.push_back(plan.configExists ? ImportStep::OverwriteConfig : ImportStep::CreateConfig);
    return steps;
}

monitor::SaveFileImportRequest agreedImport(const std::string& file, const monitor::SaveFileImportPlan& plan)
{
    monitor::SaveFileImportRequest request;
    request.file = file;
    request.machine = plan.inspection.machine.name;
    request.image = plan.image;
    request.overwriteFiles = plan.imageExists || plan.configExists;
    request.replaceSession = plan.sessionReplaced;
    request.resetMachine = plan.machineReset;
    return request;
}

}  // namespace sim36::gui
