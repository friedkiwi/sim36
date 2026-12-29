#include "Processors/ControlStorage/DirectArea.h"

#include <algorithm>

namespace sim36::processors::controlstorage {

std::vector<int> DirectArea::captureCheckpoint() const
{
    std::vector<int> values;
    for (int i = 0; i < kWords; i++)
        if (written_[i]) {
            values.push_back(i);
            values.push_back(low_[i]);
            values.push_back(high_[i]);
        }
    return values;
}

bool DirectArea::restoreCheckpoint(const std::vector<int>& values)
{
    std::fill(std::begin(low_), std::end(low_), static_cast<uint16_t>(0));
    std::fill(std::begin(high_), std::end(high_), static_cast<uint8_t>(0));
    std::fill(std::begin(written_), std::end(written_), false);
    if (values.size() % 3 != 0) return false;
    for (size_t i = 0; i < values.size(); i += 3) {
        int w = values[i];
        if (w < 0 || w >= kWords) return false;
        low_[w] = static_cast<uint16_t>(values[i + 1]);
        high_[w] = static_cast<uint8_t>(values[i + 2]);
        written_[w] = true;
    }
    return true;
}

std::string DirectArea::describe(int w)
{
    if (w == kTransferControlTable) return "the system transfer control table base";
    if (w == kIplSource)
        return "the reload source";
    return "unidentified";
}

}  // namespace sim36::processors::controlstorage
