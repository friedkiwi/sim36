#include "Monitor/SnapshotInspection.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <optional>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Monitor/MachineSnapshot.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/NumberArgument.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/Microcode/Attachments/FixedDisk21ed.h"
#include "Processors/Microcode/ControllerProcessor.h"
#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/CspRegisterFile.h"
#include "Processors/Microcode/CspTrace.h"

namespace sim36::processors::microcode {
// Defined with the rest of the record's parts (CspCheckpoint.cpp).
void checkpointOf(CspArchive& a, CspState& s);
void checkpointOf(CspArchive& a, FixedDiskStore& s);
}  // namespace sim36::processors::microcode

namespace sim36::monitor::snapshotview {

using processors::microcode::CspArchive;
using processors::microcode::CspFamily;
using processors::microcode::CspLevel;
using processors::microcode::CspRegisterFile;
using processors::microcode::CspState;
using processors::microcode::CspTraceFile;

namespace {

const char* boolText(bool v) { return v ? "True" : "False"; }

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The microcode CSP's record, read part by part where its tags are.  A
// tag is written as a uint64 length and its bytes; the record's other
// strings cannot hold one, so a search finds the parts in order.
class MicrocodeRecord {
public:
    explicit MicrocodeRecord(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}

    // Where the `occurrence`th tag `tag` starts at or after `from`.
    std::optional<std::size_t> find(const std::string& tag, std::size_t from = 0) const
    {
        std::vector<uint8_t> pattern(8 + tag.size());
        uint64_t n = tag.size();
        std::memcpy(pattern.data(), &n, 8);
        std::memcpy(pattern.data() + 8, tag.data(), tag.size());
        auto it = std::search(bytes_.begin() + static_cast<std::ptrdiff_t>(std::min(from, bytes_.size())), bytes_.end(),
                              pattern.begin(), pattern.end());
        if (it == bytes_.end()) return std::nullopt;
        return static_cast<std::size_t>(it - bytes_.begin());
    }
    // An archive reading from `at`, which must be the start of `tag`.
    CspArchive at(std::size_t where, const std::string& tag) const
    {
        CspArchive a = raw(where);
        a.section(tag);
        return a;
    }
    // An archive reading from `where`, tag and all.
    CspArchive raw(std::size_t where) const
    {
        return CspArchive(std::vector<uint8_t>(bytes_.begin() + static_cast<std::ptrdiff_t>(where), bytes_.end()));
    }

private:
    std::vector<uint8_t> bytes_;
};

struct MicrocodeView {
    std::string model;
    std::vector<uint8_t> main;
    uint16_t iar = 0, arr = 0, xr1 = 0, xr2 = 0, wr[8] = {};
    uint8_t psr = 0, pmr = 0, pact[7] = {}, cmr = 0;
    bool mspStopped = false;
    std::string mspStopReason;
    long long mspInstructions = 0;
};

MicrocodeView readMicrocode(const MicrocodeRecord& rec)
{
    MicrocodeView v;
    auto start = rec.find("microcode csp machine");
    if (!start) throw MonitorError("the microcode CSP record has no machine part");
    {
        CspArchive a = rec.at(*start, "microcode csp machine");
        a.io(v.model);
    }
    auto ms = rec.find("main storage", *start);
    if (!ms) throw MonitorError("the microcode CSP record has no main storage part");
    CspArchive a = rec.at(*ms, "main storage");
    int backing = 0;
    a.io(backing);
    a.io(v.main);
    uint16_t atr[128];
    a.io(atr);
    long long cycles = 0;
    a.io(cycles);
    int src = 0;
    a.io(src);
    a.io(v.iar);
    a.io(v.arr);
    a.io(v.xr1);
    a.io(v.xr2);
    a.io(v.wr);
    a.io(v.psr);
    a.io(v.pmr);
    a.io(v.pact);
    a.io(v.cmr);
    a.section("msp");
    a.io(v.mspStopped);
    a.io(v.mspStopReason);
    a.io(v.mspInstructions);
    return v;
}

// The CSP's state and control storage, or a controller processor's: the
// selector is empty for the CSP, else the bus coupler's address.
struct ProcessorView {
    CspState state;
    CspFamily family;
    uint32_t installed = 0;
    std::vector<uint16_t> words;
    std::string name;
};

ProcessorView readProcessor(const MicrocodeRecord& rec, const std::string& model, const std::string& selector)
{
    ProcessorView p;
    std::size_t from = 0;
    if (selector.empty()) {
        p.family = CspFamily::forModel(model);
        p.name = "csp";
    } else {
        char* end = nullptr;
        const unsigned long want = std::strtoul(selector.c_str(), &end, 16);
        if (end == nullptr || *end != '\0' || want > 0xFF)
            throw MonitorError("controller selector '" + selector + "' is not a channel address from 00 to FF");
        std::optional<std::size_t> at;
        for (std::size_t look = 0;;) {
            at = rec.find("bus coupler", look);
            if (!at) throw MonitorError(fmt::format("the checkpoint has no controller processor at {:02X}", want));
            CspArchive a = rec.at(*at, "bus coupler");
            uint8_t address = 0;
            a.io(address);
            if (address == want) break;
            look = *at + 1;
        }
        from = *at;
        p.family = processors::microcode::ControllerProcessor::controllerFamily();
        p.name = fmt::format("csp:{:02x}", want);
    }
    auto st = rec.find("csp state", from);
    auto cs = st ? rec.find("control storage", *st) : std::nullopt;
    if (!st || !cs) throw MonitorError("the microcode CSP record has no " + p.name + " state");
    // CspState's part reads its own tag.
    CspArchive sa = rec.raw(*st);
    processors::microcode::checkpointOf(sa, p.state);
    CspArchive ca = rec.at(*cs, "control storage");
    ca.io(p.installed);
    ca.io(p.words);
    return p;
}

}  // namespace

std::string cspRegisters(CspState& s, const CspFamily& family)
{
    CspRegisterFile regs(s, family);
    std::string out;
    std::string wr;
    for (int n = 0; n < 8; ++n) wr += fmt::format(" {:04X}", regs.wr(n));
    out += fmt::format("level {}  MAR {:04X}  MAB {:04X}  WR{}\n", CspTraceFile::levelChar(s.level), regs.marValue(),
                       regs.mabValue(), wr);
    const auto& c = s.conditions[static_cast<int>(s.level)];
    out += fmt::format("PCR flag={} positive={} negative={} zero={} carry={} equal={}\n", boolText(c.flag),
                       boolText(c.positive), boolText(c.negative), boolText(c.zero), boolText(c.carry),
                       boolText(c.equal));
    std::string levels;
    for (int k = 0; k < processors::microcode::kCspLevels; ++k) {
        const auto level = static_cast<CspLevel>(k);
        levels += fmt::format("  {} {:04X}/{:04X}", CspTraceFile::levelChar(level), regs.lsr(regs.mar(level)),
                              regs.lsr(regs.mab(level)));
    }
    out += fmt::format("MAR/MAB{}\n", levels);
    for (int i = 0; i < 64; i += 8) {
        std::string line = fmt::format("LSR {:02X}:", i);
        for (int j = 0; j < 8; ++j) line += fmt::format(" {:04X}", s.lsr[static_cast<std::size_t>(i + j)]);
        out += line + "\n";
    }
    std::string requests;
    for (int k = 1; k <= 5; ++k) requests += s.levelRequest(k) ? fmt::format(" {}", k) : std::string();
    out += fmt::format("requests{}  timer latch={} (level {})  interrupts enabled={}  checks enabled={}\n",
                       requests.empty() ? " none" : requests, boolText(s.timerLatch), s.timerLevel(),
                       boolText(s.interruptsEnabled), boolText(s.checksEnabled));
    out += fmt::format("IL5 latch={}  IL5 enabled={}  external IL5 enabled={}\n", boolText(s.cspIl5Latch),
                       boolText(s.il5InterruptEnabled), boolText(s.externalIl5Enabled));
    out += fmt::format("PEB {:02X}  CEB {:02X}  SEB {:02X}  SCB {:02X}  BAR {}\n", s.processorErrorByte,
                       s.channelErrorByte, s.storageErrorByte, s.storageControlByte, s.bankAddress ? 1 : 0);
    return out;
}

namespace {

std::string sizeText(long long bytes)
{
    if (bytes >= 1024 * 1024) return fmt::format("{} bytes ({:.1f} MB)", bytes, bytes / 1048576.0);
    if (bytes >= 1024) return fmt::format("{} bytes ({:.1f} KB)", bytes, bytes / 1024.0);
    return fmt::format("{} bytes", bytes);
}

bool hasSection(const MachineSnapshot::Index& index, const std::string& name)
{
    return std::any_of(index.sections.begin(), index.sections.end(),
                       [&](const MachineSnapshot::Section& s) { return s.name == name; });
}

std::string info(const std::string& path)
{
    const auto index = MachineSnapshot::readIndex(path);
    std::string out = fmt::format("-- checkpoint {}: version {}, {} section(s) --\n", path, index.version,
                                  index.sections.size());
    for (const auto& s : index.sections)
        out += fmt::format("  {:<18} offset {:>10}  {}\n", s.name, s.offset, sizeText(s.length));
    const configuration::EmulatorConfig def = MachineSnapshot::readDefinition(path);
    out += fmt::format("machine  model {}, csp type {}, csp attachments {}, IPL source {}, IPL option {:04X}\n",
                       def.model, def.cspType, def.cspAttachments, def.iplSourceName, def.iplOption);
    if (hasSection(index, MachineSnapshot::kSectionMicrocode)) {
        const MicrocodeRecord rec(MachineSnapshot::readSection(path, MachineSnapshot::kSectionMicrocode));
        const MicrocodeView v = readMicrocode(rec);
        ProcessorView p = readProcessor(rec, v.model, "");
        CspRegisterFile regs(p.state, p.family);
        out += fmt::format("constructed: microcode CSP ({}), main storage {}, control storage {} words\n", v.model,
                           sizeText(static_cast<long long>(v.main.size())), p.installed);
        out += fmt::format("  CSP     level {}  MAR {:04X}  {} instruction(s)\n", CspTraceFile::levelChar(p.state.level),
                           regs.marValue(), p.state.instructions);
        out += fmt::format("  MSP     IAR {:04X}  {}  {} instruction(s)\n", v.iar,
                           v.mspStopped ? "stopped" : "running", v.mspInstructions);
        for (std::size_t look = 0;;) {
            auto at = rec.find("bus coupler", look);
            if (!at) break;
            CspArchive a = rec.at(*at, "bus coupler");
            uint8_t address = 0;
            a.io(address);
            ProcessorView c = readProcessor(rec, v.model, fmt::format("{:02x}", address));
            CspRegisterFile cr(c.state, c.family);
            out += fmt::format("  csp:{:02x}  level {}  MAR {:04X}  {} instruction(s)\n", address,
                               CspTraceFile::levelChar(c.state.level), cr.marValue(), c.state.instructions);
            look = *at + 1;
        }
    } else if (hasSection(index, MachineSnapshot::kSectionNative)) {
        const auto r = MachineSnapshot::readNativeRuntime(path);
        out += fmt::format("constructed: native CSP, main storage {}\n", sizeText(static_cast<long long>(r.main.size())));
        out += fmt::format("  MSP     IAR {:04X}  {}  {} instruction(s)\n", r.iar, r.stopped ? "stopped" : "running",
                           r.instructions);
    } else {
        out += "not constructed: the checkpoint holds the definition and the media only\n";
    }
    return out;
}

std::string selectorOf(const std::string& word, const char* prefix)
{
    const std::string w = lower(word);
    const std::string p = prefix;
    return w.size() > p.size() && w.compare(0, p.size(), p) == 0 ? w.substr(p.size()) : std::string();
}

std::string dump(const std::string& path, const std::vector<std::string>& a)
{
    const auto index = MachineSnapshot::readIndex(path);
    std::size_t at = 3;
    const bool cs = a.size() > at && (lower(a[at]) == "cs" || lower(a[at]).rfind("cs:", 0) == 0);
    if (cs) {
        const std::string selector = selectorOf(a[at], "cs:");
        ++at;
        if (a.size() <= at) throw MonitorError("snapshot dump <file> cs[:<address>] <address> [length]");
        if (!hasSection(index, MachineSnapshot::kSectionMicrocode))
            throw MonitorError("the checkpoint holds no microcode CSP: control storage belongs to the microcode CSP");
        const MicrocodeRecord rec(MachineSnapshot::readSection(path, MachineSnapshot::kSectionMicrocode));
        const MicrocodeView v = readMicrocode(rec);
        const ProcessorView p = readProcessor(rec, v.model, selector);
        const int addr = hexArgument(a[at], "dump address");
        const int len = a.size() > at + 1 ? hexArgument(a[at + 1], "dump length") : 64;
        if (len < 0 || static_cast<long long>(addr) + len > p.installed)
            throw MonitorError(fmt::format("control storage access {:04X}+{} outside {:04X} words of installed control storage",
                                           addr, len, p.installed));
        std::string out;
        for (int i = 0; i < len; i += 8) {
            std::string line = fmt::format("{:04x} ", addr + i);
            for (int j = i; j < len && j < i + 8; ++j)
                line += fmt::format(" {:04x}", p.words[static_cast<std::size_t>(addr + j) & 0xFFFF]);
            out += line + "\n";
        }
        return out;
    }
    if (a.size() <= at) throw MonitorError("snapshot dump <file> [cs[:<address>]] <address> [length]");
    std::vector<uint8_t> main;
    if (hasSection(index, MachineSnapshot::kSectionMicrocode))
        main = readMicrocode(MicrocodeRecord(MachineSnapshot::readSection(path, MachineSnapshot::kSectionMicrocode))).main;
    else if (hasSection(index, MachineSnapshot::kSectionNative))
        main = MachineSnapshot::readNativeRuntime(path).main;
    else
        throw MonitorError("the checkpoint holds no constructed machine: it has no main storage");
    const int addr = hexArgument(a[at], "dump address");
    const int len = a.size() > at + 1 ? hexArgument(a[at + 1], "dump length") : 64;
    if (len < 0 || static_cast<long long>(addr) + len > static_cast<long long>(main.size()))
        throw MonitorError(fmt::format("guest access {:06X}+{} outside {:06X} bytes of main storage", addr, len,
                                       main.size()));
    return MonitorCli::hexDump(main.data() + addr, len, addr);
}

// The 21ED drives' writes, from the record's `fixed disk stores` part: each
// drive's written sectors as cylinder/head/sector runs, which of them only
// the store holds (the type and customer engineer's cylinders, a read-only
// volume), and the sectors written with a bad check field.
std::string fixedDisks(const MicrocodeRecord& rec)
{
    using processors::microcode::FixedDiskDrive;
    using processors::microcode::FixedDiskStore;
    auto at = rec.find("fixed disk stores");
    if (!at) throw MonitorError("the microcode CSP record has no fixed disk stores part");
    CspArchive a = rec.at(*at, "fixed disk stores");
    std::map<std::pair<uint8_t, int>, FixedDiskStore> stores;
    a.io(stores);
    if (stores.empty()) return "no fixed disk has been written since power-on\n";
    constexpr int perCylinder = FixedDiskDrive::kHeads * FixedDiskDrive::kSectorsPerTrack;
    auto chs = [](long long l) {
        return fmt::format("{}/{}/{}", l / perCylinder, (l / FixedDiskDrive::kSectorsPerTrack) % FixedDiskDrive::kHeads,
                           l % FixedDiskDrive::kSectorsPerTrack);
    };
    std::string out;
    for (const auto& [where, store] : stores) {
        out += fmt::format("-- 21ED drive: card {:02X} device {}: {} sector(s) written, {} kept outside the volume, "
                           "{} with a bad check field --\n",
                           where.first, where.second, store.written.size(), store.sectors.size(), store.badCheck.size());
        // Runs of consecutive linear sectors.
        for (auto it = store.written.begin(); it != store.written.end();) {
            long long first = *it, last = first;
            for (++it; it != store.written.end() && *it == last + 1; ++it) last = *it;
            int kept = 0, bad = 0;
            for (long long l = first; l <= last; ++l) {
                kept += store.sectors.count(l) ? 1 : 0;
                bad += store.badCheck.count(l) ? 1 : 0;
            }
            out += fmt::format("  {:<12} - {:<12} {:>5} sector(s){}{}  (linear {}-{})\n", chs(first), chs(last),
                               last - first + 1, kept ? fmt::format(", {} in the store", kept) : std::string(),
                               bad ? fmt::format(", {} bad check", bad) : std::string(), first, last);
        }
        for (const auto& [l, bytes] : store.sectors) {
            if (bytes.empty()) continue;
            out += fmt::format("  sector {} (linear {}), held in the store:\n", chs(l), l);
            out += MonitorCli::hexDump(bytes.data(), std::min<int>(64, static_cast<int>(bytes.size())), 0);
        }
    }
    return out;
}

std::string show(const std::string& path, const std::vector<std::string>& a)
{
    if (a.size() != 4) throw MonitorError("snapshot show <file> csp[:<address>]|cpu|disk");
    const auto index = MachineSnapshot::readIndex(path);
    const std::string what = lower(a[3]);
    const bool micro = hasSection(index, MachineSnapshot::kSectionMicrocode);
    if (what == "cpu") {
        std::string out;
        if (micro) {
            const MicrocodeView v =
                readMicrocode(MicrocodeRecord(MachineSnapshot::readSection(path, MachineSnapshot::kSectionMicrocode)));
            out += fmt::format("IAR {:04X}  ARR {:04X}  XR1 {:04X}  XR2 {:04X}  PSR {:02X}\n", v.iar, v.arr, v.xr1, v.xr2,
                               v.psr);
            out += fmt::format("PMR {:02X}  CMR {:02X}  translated={}\n", v.pmr, v.cmr, boolText((v.cmr & 1) != 0));
            out += fmt::format("PACT iar {:02X}  dir {:02X}  xr1 {:02X}  xr2 {:02X}   WR4 {:04X} WR5 {:04X} WR6 {:04X} WR7 {:04X}\n",
                               v.pact[3], v.pact[0], v.pact[1], v.pact[2], v.wr[4], v.wr[5], v.wr[6], v.wr[7]);
            out += fmt::format("stopped={}  instructions={}\n", boolText(v.mspStopped), v.mspInstructions);
            if (v.mspStopped && !v.mspStopReason.empty()) out += "reason: " + v.mspStopReason + "\n";
        } else if (hasSection(index, MachineSnapshot::kSectionNative)) {
            const auto r = MachineSnapshot::readNativeRuntime(path);
            out += fmt::format("IAR {:04X}  ARR {:04X}  XR1 {:04X}  XR2 {:04X}  PSR {:02X}\n", r.iar, r.arr, r.xr1, r.xr2,
                               r.psr);
            out += fmt::format("PMR {:02X}  CMR {:02X}  translated={}\n", r.pmr, r.cmr, boolText((r.cmr & 1) != 0));
            out += fmt::format("PACT iar {:02X}  dir {:02X}  xr1 {:02X}  xr2 {:02X}   WR4 {:04X} WR5 {:04X} WR6 {:04X} WR7 {:04X}\n",
                               r.pactIar, r.pactDir, r.pactXr1, r.pactXr2, r.wr[4], r.wr[5], r.wr[6], r.wr[7]);
            out += fmt::format("stopped={}  instructions={}  preemptable={}\n", boolText(r.stopped), r.instructions,
                               boolText(r.atPreemptionPoint));
            if (r.stopped && !r.stopReason.empty()) out += "reason: " + r.stopReason + "\n";
        } else {
            throw MonitorError("the checkpoint holds no constructed machine");
        }
        return out;
    }
    if (what == "csp" || what.rfind("csp:", 0) == 0) {
        if (!micro) throw MonitorError("the checkpoint holds no microcode CSP: the CSP registers belong to the microcode CSP");
        const MicrocodeRecord rec(MachineSnapshot::readSection(path, MachineSnapshot::kSectionMicrocode));
        const MicrocodeView v = readMicrocode(rec);
        ProcessorView p = readProcessor(rec, v.model, selectorOf(what, "csp:"));
        return fmt::format("{} of a {}, from {}: {} instruction(s)\n", p.name, v.model, path, p.state.instructions) +
               cspRegisters(p.state, p.family);
    }
    if (what == "disk") {
        if (!micro) throw MonitorError("the checkpoint holds no microcode CSP: its fixed disks keep nothing outside the volume");
        const MicrocodeRecord rec(MachineSnapshot::readSection(path, MachineSnapshot::kSectionMicrocode));
        return fixedDisks(rec);
    }
    throw MonitorError("snapshot show <file> csp[:<address>]|cpu|disk");
}

}  // namespace

std::string command(const std::vector<std::string>& a)
{
    if (a.size() < 3) throw MonitorError("snapshot info|dump|show <file> ...");
    const std::string what = lower(a[1]);
    try {
        if (what == "info") {
            if (a.size() != 3) throw MonitorError("snapshot info <file>");
            return info(a[2]);
        }
        if (what == "dump") return dump(a[2], a);
        if (what == "show") return show(a[2], a);
    } catch (const MonitorError&) {
        throw;
    } catch (const std::exception& e) {
        throw MonitorError(e.what());
    }
    throw MonitorError("snapshot save|load|info|dump|show <file> ...");
}

}  // namespace sim36::monitor::snapshotview
