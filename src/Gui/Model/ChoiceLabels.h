// The one label of each value a list on the Configuration tab offers.
#pragma once

#include <string>

namespace sim36::gui {

// `id`: a string of sim36w.rc; 0 when `text` is the label itself, a product
// name or a number.
struct ChoiceLabel {
    unsigned id = 0;
    std::string text;
};

// `field`: the ConfigField's field name.  A value with no label is its own.
ChoiceLabel choiceLabel(const std::string& field, const std::string& value);

}  // namespace sim36::gui
