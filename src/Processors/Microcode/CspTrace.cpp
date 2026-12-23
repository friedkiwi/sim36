#include "Processors/Microcode/CspTrace.h"

#include <stdexcept>

#include "Processors/Microcode/Stub.h"

namespace sim36::processors::microcode {

CspTraceFile::CspTraceFile(const std::string& path) : f_(std::fopen(path.c_str(), "w"))
{
    if (f_ == nullptr) throw std::runtime_error("cannot write the CSP trace to " + path);
}
CspTraceFile::~CspTraceFile()
{
    if (f_ != nullptr) std::fclose(f_);
}
void CspTraceFile::instruction(const CspTraceRecord& record)
{
    const std::string line = format(record);
    std::fprintf(f_, "%s\n", line.c_str());
}
std::string CspTraceFile::format(const CspTraceRecord&) { notYet("the trace format"); }

}  // namespace sim36::processors::microcode
