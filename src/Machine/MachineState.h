// The shared state both processors reach.
//
// The CSP and MSP do not exchange messages: the CSP reads and writes MSP
// registers directly, cycle steal reaches all four address spaces, and the
// CSP has its own entry in the MSP's PACT file (A7 = PCSP), whose bit 0 is
// physically the same flip-flop as CMR bit 7.  So one explicit state object
// is the faithful model.
//
// Guest storage access is exception-free: an access outside main storage
// records a fault (`faulted()`) and reads as zero or writes nothing; address
// translation returns status.  The monitor checks bounds itself and reports
// them in the reference's words.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "Machine/GuestClock.h"

#include "Machine/MspRegisters.h"

namespace sim36::monitor { class Tracer; }

namespace sim36::machine {

// A translated access to a page whose ATR is protected (bits 0-2 set).  On
// real hardware this is a level 5 interrupt to the control processor when
// raised by the main storage program.
struct StorageProtection {
    uint16_t address = 0;
    bool forWrite = false;
    std::string message() const;
};

class MachineState {
public:
    static constexpr int kSectorBytes = 256;
    static constexpr int kPageBytes = 2048;
    static constexpr int kPageShift = 11;   // 2 KB pages

    // 128 address translation registers: 64 program level, 8 PACT, 56 I/O.
    // SA21-9436-5 1-30 gives each 9 bits, 0x1FF marking the page protected;
    // how translation reads them is the AtrFormat below.
    uint16_t atr[128] = {};

    // Bits 0-2, IBM numbering: the invalid/protect field.  Any of them on
    // when the ATR is used raises a storage exception.  SY31-9035 10-670.
    static constexpr uint16_t kAtrInvalidMask = 0xE000;
    // Bits 3-15: the page frame.  The manual documents nine bits and a
    // 20-bit real address; the 5360 routes thirteen.
    static constexpr uint16_t kAtrPageFrameMask = 0x1FFF;
    // What SSP writes to protect a page: hex FFFF.
    static constexpr uint16_t kAtrProtect = 0xFFFF;

    // How translation reads an ATR.  A property of the machine (the card
    // family), set once when the machine is built.
    //   Extended   today's rule and the default: invalid when any of bits
    //              E000 is on, frame = bits 3-15 (1FFF).  SY31-9035 10-670
    //              as the research reads it for the 5360 (spec 03 R-07b);
    //              the native Advanced/36 model places frames above 1 MB,
    //              which nine bits cannot reach.
    //   Nine       SA21-9436-5 1-30: an ATR holds nine bits, 0000-01FE name
    //              pages, and FFFF is stored as 1FF, which protects the page
    //              (spec 03 M-02).  A 2 MB 5362 cannot be fully translated
    //              this way.
    // Which family uses which width is OPEN (audit W3); the two agree on
    // every value below 01FF and on FFFF.
    enum class AtrFormat { Extended, Nine };
    // Nine: `width` is the bits an ATR holds, 1FF by the manual; a machine
    // with more than 1 MB holds one more, 3FF (section 18.4 of
    // docs/hardware-csp.md).  An ATR with every held bit on protects.
    void setAtrFormat(AtrFormat f, uint16_t width = 0x1FF);
    AtrFormat atrFormat() const { return atrFormat_; }
    // What an ATR keeps of a value written to it.
    uint16_t atrHeld(uint16_t value) const
    {
        return atrFormat_ == AtrFormat::Nine ? static_cast<uint16_t>(value & atrFrameMask_) : value;
    }

    // The 128 ATRs share one system address space with the PACT registers,
    // and the base of each group is its system address minus 0x80
    // (SY31-9035 10-650): 0x80-0x9F task group 1 (base 0), 0xA0-0xA7 the
    // PACT bytes, 0xA8-0xBF I/O ATRs 40-63, 0xC0-0xDF task group 0 (base
    // 64), 0xE0-0xFF I/O ATRs 0-31 (base 96).
    static constexpr int kAtrTaskGroup0 = 64;
    static constexpr int kAtrTaskGroup1 = 0;

    // Bit 0 (IBM numbering, mask 0x80) selects translation.  Otherwise the
    // remaining seven bits are concatenated with the 16-bit register.  The
    // manual says PACT provides real addressing up to 7302 KB and explicitly
    // says a value other than 0x80 is concatenated; restricting this to a
    // four-bit nibble aliases Advanced/36 system-queue addresses above 1 MB.
    static constexpr uint8_t kPactAddressBits = 0x7F;

    MspRegisters msp;
    // Never advanced: no model counts MSP cycles.  It stays only because the
    // checkpoint record and the panic dump carry it; the guest's time comes
    // from `clock`.
    long long cycles = 0;
    // The one source of every time the guest reads: machine time, and the
    // time of day as machine time plus the guest's epoch.
    GuestClock clock;

    // Construct the guest-visible installed store and its host backing.  The
    // Advanced/36 keeps a wider address space than the 1 MB SSP reports as
    // installed; keeping the two sizes distinct lets CSP-owned queue space and
    // translated module frames live in that backing without advertising them
    // to SSP as installed storage.
    MachineState(int mainStorageBytes, int backingBytes);
    explicit MachineState(int mainStorageBytes) : MachineState(mainStorageBytes, mainStorageBytes) {}

    int installedMainStorageBytes() const { return installedBytes_; }
    int backingBytes() const { return static_cast<int>(mainStorage_.size()); }
    uint8_t* raw() { return mainStorage_.data(); }
    const uint8_t* raw() const { return mainStorage_.data(); }

    // The power-on state: main storage and the ATRs as the constructor leaves
    // them, and no SRC posted.  Not a guest write, so watches do not see it.
    // The clock runs on, and the watches and the check history stay.
    void powerOn();

    // ---- guest storage access ------------------------------------------
    bool inRange(int addr, int len) const
    {
        return addr >= 0 && len >= 0 && static_cast<long long>(addr) + len <= static_cast<long long>(mainStorage_.size());
    }
    bool faulted() const { return faulted_; }
    void clearFault() { faulted_ = false; }
    std::string faultMessage() const;

    uint8_t readByte(int addr);
    void writeByte(int addr, uint8_t v);
    uint16_t readHalf(int addr);
    void writeHalf(int addr, uint16_t v);
    // A 24-bit guest address stored as three big-endian bytes: ECM+2,
    // ACE+13, ACE+16, IOB fields.
    int readAddr24(int addr);
    void writeAddr24(int addr, int v);
    void read(int addr, uint8_t* dst, int len);
    void write(int addr, const uint8_t* src, int len);

    // ---- observers --------------------------------------------------------
    // Whether a write has to be reported to somebody.
    bool writesObserved() const { return static_cast<bool>(onObservedWrite) || !watches_.empty(); }
    // A read-only monitor observer (address, length, before, after).
    std::function<void(int, int, const std::vector<uint8_t>&, const std::vector<uint8_t>&)> onObservedWrite;
    // Storage watchpoints: every write to a watched range reports before/after.
    std::function<void(int, int, const std::vector<uint8_t>&, const std::vector<uint8_t>&)> onWatchWrite;
    void addWatch(int lo, int hi) { watches_.emplace_back(lo, hi); }
    void clearWatches() { watches_.clear(); }
    int watchCount() const { return static_cast<int>(watches_.size()); }
    const std::vector<std::pair<int, int>>& watches() const { return watches_; }

    // ---- address translation ---------------------------------------------
    // Resolve a 16-bit logical address for one access path.  Untranslated,
    // the PACT prefix's low seven bits are concatenated with the register.
    // Translated, address bits 0-4 select one of 32 ATRs and the real
    // address is the page frame concatenated with address bits 5-15.
    bool resolve(uint16_t logical, uint8_t pact, int atrBase, bool forWrite, int& real,
                 StorageProtection* fault = nullptr) const;
    bool translate(uint16_t logical, int atrBase, bool forWrite, int& real,
                   StorageProtection* fault = nullptr) const;

    // A 24-bit device-path address is REAL unless bit 0x800000 is set, and
    // then it is translated through task group 0.  False when the page is
    // not mapped.
    bool resolveGuest24(int field, bool forWrite, int& addr) const;

    // The real extents one multi-byte transfer through the translation
    // registers occupies, as (real, count) pairs in transfer order.  Each
    // 2 KB of it is translated by its own register, so consecutive logical
    // pages are only consecutive in real storage when their ATRs name
    // adjacent frames.  The logical address wraps at 16 bits.
    bool translatedExtents(uint16_t logical, int atrBase, int length, bool forWrite,
                           std::vector<std::pair<int, int>>& extents,
                           StorageProtection* fault = nullptr) const;
    bool guest24Extents(int field, int length, bool forWrite,
                        std::vector<std::pair<int, int>>& extents) const;
    // A device-path data buffer (an IOB's buffer field, SVC 51's XR2).  On
    // the machine the device buffer translation resolves a translated one
    // through the issuing request block - its map table, then its module's
    // pages - and not through the live translation registers.  The control storage
    // processor installs that resolution here; without it, and for a real
    // field, this is guest24Extents.
    std::function<bool(int field, int length, bool forWrite, std::vector<std::pair<int, int>>& extents)>
        deviceBufferResolver;
    bool deviceBufferExtents(int field, int length, bool forWrite,
                             std::vector<std::pair<int, int>>& extents) const;
    bool readDeviceBuffer(int field, uint8_t* destination, int length);
    bool writeDeviceBuffer(int field, const uint8_t* source, int length);
    // Copy into a logical range backed by independently allocated 2 KiB
    // page frames. Zero frame entries are absent. The whole range is
    // validated before any byte is changed.
    bool writePageFrames(const std::vector<int>& frames, int displacement,
                         const uint8_t* source, int length);
    bool readGuest24Range(int field, uint8_t* destination, int length);
    bool writeGuest24Range(int field, const uint8_t* source, int length);

    // ---- the M36 system reference code -----------------------------------
    // The value the host reads as the machine's reference code: 0000 while
    // the guest runs normally.  It starts unposted (-1) so the first post is
    // itself logged.
    void attachSrcTracer(monitor::Tracer* t) { srcTrace_ = t; restoreM36Src(-1); }
    int m36Src() const { return m36Src_; }
    // Post a new SRC.  Always surfaced on a real change; under `trace src`
    // also dumps the task and register state.  Never fabricate a code.
    void postM36Src(int code, const std::string& reason);
    void restoreM36Src(int code) { m36Src_ = code; displaySrc(code); }
    // What the panel shows, for any thread to read: the posted code, or the
    // microcode CSP's own; -1 is dark.
    int displayedSrc() const { return displayedSrc_.load(std::memory_order_relaxed); }
    void displaySrc(int code) { displayedSrc_.store(code, std::memory_order_relaxed); }
    // The check the native machine is stopped at, for any thread to read: a
    // program error, or an error of the control processor.
    enum class CheckStop : uint8_t { None, Program, Processor };
    CheckStop checkStop() const { return checkStop_.load(std::memory_order_relaxed); }
    void noteCheckStop(CheckStop check) { checkStop_.store(check, std::memory_order_relaxed); }
    // Surface a check condition without inventing the four-digit value.
    void reportCheck(const std::string& kind, int classCode, const std::string& detail);
    std::vector<std::string> copyCheckHistory() const { return checkHistory_; }

    // Describes the current task and module for the SRC state dump.
    std::function<std::string()> stateDescriber;
    std::function<std::string()> checkStateDescriber;

private:
    // False, with the fault recorded, when the access leaves main storage.
    bool accessible(int addr, int len)
    {
        if (inRange(addr, len)) return true;
        faulted_ = true;
        faultAddr_ = addr;
        faultLen_ = len;
        return false;
    }
    void store(int addr, const uint8_t* src, int len)
    {
        if (writesObserved()) write(addr, src, len);
        else std::memcpy(mainStorage_.data() + addr, src, static_cast<std::size_t>(len));
    }
    void watched(int addr, int len);
    void watchDone();
    void captureCheck(const std::string& kind, int classCode, const std::string& detail);
    void dumpSrcState();

    std::vector<uint8_t> mainStorage_;
    int installedBytes_;
    // The ATR format as two masks, so translation stays branch-free: an ATR
    // is invalid when it has any invalid bit, or all of the protect bits.
    // Extended: E000 and an unreachable protect pattern; Nine: no invalid
    // bits and protect 1FF.
    AtrFormat atrFormat_ = AtrFormat::Extended;
    uint32_t atrInvalidBits_ = kAtrInvalidMask;
    uint32_t atrProtectBits_ = 0x10000;
    uint32_t atrFrameMask_ = kAtrPageFrameMask;
    bool faulted_ = false;
    int faultAddr_ = 0, faultLen_ = 0;
    std::vector<std::pair<int, int>> watches_;
    int pendingLo_ = 0;
    std::vector<uint8_t> pendingBefore_;
    bool pendingWatch_ = false;
    monitor::Tracer* srcTrace_ = nullptr;
    int m36Src_ = -1;
    std::atomic<int> displayedSrc_{-1};
    std::atomic<CheckStop> checkStop_{CheckStop::None};
    std::vector<std::string> checkHistory_;
    static constexpr int kCheckHistoryLimit = 16;
};

// The accesses every instruction makes, here so they are inlined.

inline uint8_t MachineState::readByte(int addr)
{
    return accessible(addr, 1) ? mainStorage_[static_cast<std::size_t>(addr)] : uint8_t{0};
}

inline void MachineState::writeByte(int addr, uint8_t v)
{
    if (accessible(addr, 1)) store(addr, &v, 1);
}

inline uint16_t MachineState::readHalf(int addr)
{
    if (!accessible(addr, 2)) return 0;
    const uint8_t* p = mainStorage_.data() + addr;
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

inline void MachineState::writeHalf(int addr, uint16_t v)
{
    const uint8_t b[2] = {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    if (accessible(addr, 2)) store(addr, b, 2);
}

inline int MachineState::readAddr24(int addr)
{
    if (!accessible(addr, 3)) return 0;
    const uint8_t* p = mainStorage_.data() + addr;
    return (p[0] << 16) | (p[1] << 8) | p[2];
}

inline void MachineState::writeAddr24(int addr, int v)
{
    const uint8_t b[3] = {static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    if (accessible(addr, 3)) store(addr, b, 3);
}

inline bool MachineState::resolve(uint16_t logical, uint8_t pact, int atrBase, bool forWrite, int& real,
                                  StorageProtection* fault) const
{
    if ((pact & MspRegisters::kPactPmrBit) == 0) {
        real = ((pact & kPactAddressBits) << 16) | logical;
        return true;
    }
    return translate(logical, atrBase, forWrite, real, fault);
}

inline bool MachineState::translate(uint16_t logical, int atrBase, bool forWrite, int& real,
                                    StorageProtection* fault) const
{
    const int page = (logical >> 11) & 0x1F;
    const uint16_t a = atr[atrBase + page];
    // Extended format: bits 0-2 (0xE000) are the invalid/protect field; an
    // equality check against 0x01FF would miss every other invalid encoding.
    // Nine-bit format: 1FF protects.  See AtrFormat.
    if ((a & atrInvalidBits_) != 0 || (a & atrProtectBits_) == atrProtectBits_) {
        if (fault != nullptr) { fault->address = logical; fault->forWrite = forWrite; }
        return false;
    }
    // Extended: the page frame is bits 3-15, a strict superset of the
    // architected nine.
    real = static_cast<int>((a & atrFrameMask_) << 11) | (logical & 0x7FF);
    return true;
}

}  // namespace sim36::machine
