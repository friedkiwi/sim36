// The microcode CSP's instruction trace: one line per instruction, in a
// fixed format that the research emulator's trace can be compared with
// line by line.  Written to a file the operator names.
#pragma once

#include <cstdio>
#include <string>

#include "Processors/Microcode/CspPorts.h"

namespace sim36::processors::microcode {

class CspTraceFile final : public CspTraceSink {
public:
    explicit CspTraceFile(const std::string& path);
    ~CspTraceFile() override;
    CspTraceFile(const CspTraceFile&) = delete;
    CspTraceFile& operator=(const CspTraceFile&) = delete;

    void instruction(const CspTraceRecord& record) override;
    // The line for one record, without the newline.
    static std::string format(const CspTraceRecord& record);

private:
    std::FILE* f_ = nullptr;
};

}  // namespace sim36::processors::microcode
