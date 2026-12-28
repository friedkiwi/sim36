#include "Processors/Microcode/CspTrace.h"

#include <algorithm>
#include <deque>
#include <iterator>
#include <stdexcept>
#include <vector>

#include <fmt/format.h>

namespace sim36::processors::microcode {

CspTraceFile::CspTraceFile(const std::string& path) : path_(path), f_(std::fopen(path.c_str(), "w"))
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
    ++lines_;
}

void CspTraceFile::flush() { std::fflush(f_); }

char CspTraceFile::levelChar(CspLevel level)
{
    if (level == CspLevel::MachineCheck) return 'M';
    return static_cast<char>('0' + static_cast<int>(level));
}

std::string CspTraceFile::format(const CspTraceRecord& r)
{
    return fmt::format("{:010d} {} {:04x} {:04x} {:04x} {:04x}", r.instruction, levelChar(r.level), r.address,
                       r.word, r.secondWord, r.src);
}

}  // namespace sim36::processors::microcode

namespace sim36::processors::microcode {

namespace {

// The next line that is not a comment; false at the end of the stream.
bool nextRecord(std::istream& in, std::string& line)
{
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] != '#') return true;
    }
    return false;
}

std::vector<std::string> fields(const std::string& line)
{
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < line.size()) {
        const std::size_t j = line.find(' ', i);
        if (j != i) out.push_back(line.substr(i, j == std::string::npos ? std::string::npos : j - i));
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return out;
}

}  // namespace

CspTraceComparison compareCspTraces(std::istream& a, std::istream& b, std::size_t context, const std::string& nameA,
                                    const std::string& nameB)
{
    static const char* const kFields[] = {"count", "level", "address", "word", "word2", "src"};
    CspTraceComparison result;
    std::deque<std::string> before;
    std::string la, lb;
    bool haveA = false, haveB = false;
    for (;;) {
        haveA = nextRecord(a, la);
        haveB = nextRecord(b, lb);
        if (!haveA && !haveB) {
            result.identical = true;
            return result;
        }
        if (haveA != haveB || la != lb) break;
        ++result.matched;
        if (context != 0) {
            if (before.size() == context) before.pop_front();
            before.push_back(la);
        }
    }
    std::string& r = result.report;
    r = fmt::format("first difference after {} matching instructions\n", result.matched);
    if (!haveA || !haveB) {
        r += fmt::format("{} ends here; {} goes on with: {}\n", haveA ? nameB : nameA, haveA ? nameA : nameB,
                         haveA ? la : lb);
    } else {
        const std::vector<std::string> fa = fields(la), fb = fields(lb);
        std::string names;
        for (std::size_t i = 0; i < std::max(fa.size(), fb.size()); ++i) {
            const std::string* x = i < fa.size() ? &fa[i] : nullptr;
            const std::string* y = i < fb.size() ? &fb[i] : nullptr;
            if (x != nullptr && y != nullptr && *x == *y) continue;
            if (!names.empty()) names += ", ";
            names += i < std::size(kFields) ? std::string(kFields[i]) : fmt::format("field {}", i + 1);
        }
        r += fmt::format("differing field(s): {}\n", names);
    }
    // Before the difference both sides are the same lines.
    r += "--- context (both)\n";
    for (const std::string& line : before) r += "    " + line + "\n";
    r += fmt::format(">>> {}: {}\n", nameA, haveA ? la : "(end)");
    r += fmt::format(">>> {}: {}\n", nameB, haveB ? lb : "(end)");
    return result;
}

}  // namespace sim36::processors::microcode
