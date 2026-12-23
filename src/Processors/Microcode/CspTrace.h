// The microcode CSP's instruction trace: one line per instruction, in a
// fixed format that the research emulator's trace can be compared with
// line by line.  `trace csp` sends the lines, tagged "csp", through the
// monitor's tracer; CspTraceFile writes them to a file of their own.
//
// The line, fields separated by one space, every field fixed width:
//
//     <count> <level> <address> <word> <word2> <src>
//
//     count    10 decimal digits: CSP instructions executed before this one
//     level    0-5, or M for the machine-check level: the level that ran it
//     address  4 hex digits: the instruction's own control storage address
//     word     4 hex digits: the instruction word
//     word2    4 hex digits: the second word of BX, BALX and IOBOC, else 0000
//     src      4 hex digits: LSR 0B (the system reference code) after the
//              instruction and any level change it caused
//
// Lowercase hex.  An op-3 prefix and the instruction it modifies are two
// lines.  The instruction that stops the CSP is the last line.  A line that
// starts with '#' is a comment; the comparison skips it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <istream>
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
    // Push what is buffered to the file, so a reader sees every line so far.
    void flush();
    const std::string& path() const { return path_; }
    uint64_t lines() const { return lines_; }

    // The line for one record, without the newline.
    static std::string format(const CspTraceRecord& record);
    // The level field: '0'-'5', 'M' for the machine-check level.
    static char levelChar(CspLevel level);

private:
    std::string path_;
    std::FILE* f_ = nullptr;
    uint64_t lines_ = 0;
};

// Two traces compared line by line, comments skipped.
struct CspTraceComparison {
    bool identical = false;
    uint64_t matched = 0;   // lines equal before the first difference
    // Empty when identical; else the first difference, the fields that
    // differ, and up to `context` lines before it from each side.
    std::string report;
};
CspTraceComparison compareCspTraces(std::istream& a, std::istream& b, std::size_t context,
                                    const std::string& nameA = "A", const std::string& nameB = "B");

}  // namespace sim36::processors::microcode
