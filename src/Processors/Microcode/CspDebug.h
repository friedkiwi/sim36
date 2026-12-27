// The monitor's debug state for one CSP (the CSP/S or a controller
// processor), beyond the address breakpoints and watchpoints the core keeps
// itself (docs/hardware-csp.md section 17.5):
//
//   - the history ring (`trace history`, `show csp history|hot`): the last
//     kHistoryCapacity instruction records;
//   - the event conditions (`break csp src|level|io`), each one stopping
//     the processor or, with `report`, printing a line and running on;
//   - the I/O log (`trace io`);
//   - the run-time symbol file (`set csp symbols`).
//
// The core consults it only while it is active (CspCore::debugChanged), so
// a processor with none of these set pays one flag test per instruction.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "Processors/Microcode/CspPorts.h"

namespace sim36::processors::microcode {

// One I/O operation of an instruction on the processor's channel.
struct CspIoEvent {
    const char* operation = "";   // the instruction's mnemonic: IOL, IOS, IOCL, IOCS, SILSB, JIO, IOBOC, RDM...
    uint8_t device = 0;           // WR0 low; SILSB's interrupt address
    uint8_t modifier = 0;
    uint16_t value = 0;           // the byte moved, or 1/0 for a condition
};

struct CspCondition {
    enum class Kind { Src, SrcChange, Level, Io };
    Kind kind = Kind::SrcChange;
    uint16_t first = 0;   // Src: the value; Level: the level index; Io: the first device
    uint16_t last = 0;    // Io: the last device
    bool report = false;
    // "src 1234", "src change", "level 2", "io B1", "io B0-BF", with " report".
    std::string text() const;
};

class CspDebug {
public:
    static constexpr std::size_t kHistoryCapacity = 65536;

    // ---- the history ring --------------------------------------------------
    void setHistory(bool on);
    bool historyOn() const { return historyOn_; }
    void record(const CspTraceRecord& r)
    {
        ring_[next_] = r;
        next_ = (next_ + 1) & (kHistoryCapacity - 1);
        if (count_ < kHistoryCapacity) ++count_;
    }
    std::size_t historyCount() const { return count_; }
    // The last n records, oldest first.
    std::vector<CspTraceRecord> history(std::size_t n) const;
    // The n addresses seen most often in the ring, most first, with counts.
    std::vector<std::pair<uint16_t, uint64_t>> hot(std::size_t n) const;
    void clearHistory();

    // ---- conditions --------------------------------------------------------
    void addCondition(const CspCondition& c);
    std::size_t clearConditions();
    const std::vector<CspCondition>& conditions() const { return conditions_; }
    bool hasIoConditions() const;
    // The SRC and level the change conditions compare with.
    void seed(uint16_t src, CspLevel level)
    {
        lastSrc_ = src;
        lastLevel_ = level;
    }
    // The conditions an executed instruction meets; updates the SRC and
    // level it compares with.
    void afterInstruction(const CspTraceRecord& r, std::vector<const CspCondition*>& hits);
    void io(const CspIoEvent& e, std::vector<const CspCondition*>& hits) const;

    // ---- the I/O log --------------------------------------------------------
    void setIoTrace(bool on) { ioTrace_ = on; }
    bool ioTrace() const { return ioTrace_; }

    // ---- symbols ------------------------------------------------------------
    // Lines `<hex address> <name>`; blank lines and `#` comments skipped.
    // False with `error` set on an unreadable file or a bad line; the
    // symbols loaded before stay.
    bool loadSymbols(const std::string& path, std::string& error);
    void clearSymbols() { symbols_.clear(); }
    std::size_t symbolCount() const { return symbols_.size(); }
    // "name" at a symbol's address, "name+off" within 0x400 words after
    // one, else "".
    std::string name(uint16_t address) const;
    // The symbol exactly at an address, or "".
    std::string labelAt(uint16_t address) const;
    bool lookup(const std::string& name, uint16_t& address) const;

    bool active() const { return historyOn_ || ioTrace_ || !conditions_.empty(); }

private:
    bool historyOn_ = false;
    std::vector<CspTraceRecord> ring_;
    std::size_t next_ = 0;
    std::size_t count_ = 0;
    std::vector<CspCondition> conditions_;
    uint16_t lastSrc_ = 0;
    CspLevel lastLevel_ = CspLevel::Main;
    bool ioTrace_ = false;
    std::map<uint16_t, std::string> symbols_;
};

}  // namespace sim36::processors::microcode
