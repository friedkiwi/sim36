#include "Processors/Microcode/CspFamily.h"

#include <stdexcept>

namespace sim36::processors::microcode {

CspFamily CspFamily::forModel(const std::string& model)
{
    if (model == "5362") {
        CspFamily f;
        f.model = model;
        f.convention = CspConvention::P3;
        f.firmwareModel = "5362";
        return f;
    }
    throw std::invalid_argument("the microcode CSP does not support machine model " + model);
}

bool CspFamily::supportsModel(const std::string& model) { return model == "5362"; }

}  // namespace sim36::processors::microcode
