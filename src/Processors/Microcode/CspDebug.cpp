#include "Processors/Microcode/CspDebug.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <unordered_map>

#include <fmt/format.h>

namespace sim36::processors::microcode {

std::string CspCondition::text() const
{
    std::string t;
    switch (kind) {
    case Kind::Src: t = fmt::format("src {:04X}", first); break;
    case Kind::SrcChange: t = "src change"; break;
    case Kind::Level:
        t = first == static_cast<uint16_t>(CspLevel::MachineCheck) ? std::string("level m")
                                                                    : fmt::format("level {}", first);
        break;
    case Kind::Io: t = first == last ? fmt::format("io {:02X}", first) : fmt::format("io {:02X}-{:02X}", first, last); break;
    }
    return report ? t + " report" : t;
}

void CspDebug::setHistory(bool on)
{
    historyOn_ = on;
    if (on && ring_.empty()) ring_.resize(kHistoryCapacity);
}

std::vector<CspTraceRecord> CspDebug::history(std::size_t n) const
{
    n = std::min(n, count_);
    std::vector<CspTraceRecord> out;
    out.reserve(n);
    const std::size_t first = (next_ + kHistoryCapacity - n) & (kHistoryCapacity - 1);
    for (std::size_t i = 0; i < n; ++i) out.push_back(ring_[(first + i) & (kHistoryCapacity - 1)]);
    return out;
}

std::vector<std::pair<uint16_t, uint64_t>> CspDebug::hot(std::size_t n) const
{
    std::unordered_map<uint16_t, uint64_t> counts;
    for (const CspTraceRecord& r : history(count_)) ++counts[r.address];
    std::vector<std::pair<uint16_t, uint64_t>> v(counts.begin(), counts.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    if (v.size() > n) v.resize(n);
    return v;
}

void CspDebug::clearHistory()
{
    next_ = 0;
    count_ = 0;
}

void CspDebug::addCondition(const CspCondition& c)
{
    for (CspCondition& have : conditions_)
        if (have.kind == c.kind && have.first == c.first && have.last == c.last) {
            have.report = c.report;
            return;
        }
    conditions_.push_back(c);
}

std::size_t CspDebug::clearConditions()
{
    const std::size_t n = conditions_.size();
    conditions_.clear();
    return n;
}

bool CspDebug::hasIoConditions() const
{
    return std::any_of(conditions_.begin(), conditions_.end(),
                       [](const CspCondition& c) { return c.kind == CspCondition::Kind::Io; });
}

void CspDebug::afterInstruction(const CspTraceRecord& r, std::vector<const CspCondition*>& hits)
{
    const bool srcChanged = r.src != lastSrc_;
    const bool levelChanged = r.level != lastLevel_;
    lastSrc_ = r.src;
    lastLevel_ = r.level;
    if (!srcChanged && !levelChanged) return;
    for (const CspCondition& c : conditions_) {
        switch (c.kind) {
        case CspCondition::Kind::SrcChange:
            if (srcChanged) hits.push_back(&c);
            break;
        case CspCondition::Kind::Src:
            if (srcChanged && r.src == c.first) hits.push_back(&c);
            break;
        case CspCondition::Kind::Level:
            if (levelChanged && static_cast<uint16_t>(r.level) == c.first) hits.push_back(&c);
            break;
        case CspCondition::Kind::Io: break;
        }
    }
}

void CspDebug::io(const CspIoEvent& e, std::vector<const CspCondition*>& hits) const
{
    for (const CspCondition& c : conditions_)
        if (c.kind == CspCondition::Kind::Io && e.device >= c.first && e.device <= c.last) hits.push_back(&c);
}

bool CspDebug::loadSymbols(const std::string& path, std::string& error)
{
    std::ifstream in(path);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    std::map<uint16_t, std::string> loaded;
    std::string line;
    int number = 0;
    while (std::getline(in, line)) {
        ++number;
        const auto hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        std::istringstream words(line);
        std::string address, name;
        if (!(words >> address)) continue;
        if (!(words >> name) || address.size() > 5 ||
            !std::all_of(address.begin(), address.end(), [](char ch) { return std::isxdigit(static_cast<unsigned char>(ch)); })) {
            error = fmt::format("{} line {}: expected <hex address> <name>", path, number);
            return false;
        }
        const unsigned long a = std::stoul(address, nullptr, 16);
        if (a > 0xFFFF) {
            error = fmt::format("{} line {}: address {} is beyond FFFF", path, number, address);
            return false;
        }
        loaded[static_cast<uint16_t>(a)] = name;
    }
    for (auto& [a, n] : loaded) symbols_[a] = n;
    return true;
}

std::string CspDebug::name(uint16_t address) const
{
    if (symbols_.empty()) return {};
    auto it = symbols_.upper_bound(address);
    if (it == symbols_.begin()) return {};
    --it;
    const unsigned offset = address - it->first;
    if (offset == 0) return it->second;
    if (offset >= 0x400) return {};
    return fmt::format("{}+{:X}", it->second, offset);
}

std::string CspDebug::labelAt(uint16_t address) const
{
    const auto it = symbols_.find(address);
    return it == symbols_.end() ? std::string() : it->second;
}

bool CspDebug::lookup(const std::string& wanted, uint16_t& address) const
{
    for (const auto& [a, n] : symbols_)
        if (n == wanted) {
            address = a;
            return true;
        }
    return false;
}

}  // namespace sim36::processors::microcode
