#include "Monitor/MonitorCli.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>

#include <fmt/format.h>

#include "Monitor/CommandRegistry.h"
#include "Monitor/MediaInspection.h"
#include "Monitor/SnapshotInspection.h"
#include "Monitor/NumberArgument.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspTrace.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Storage/Ebcdic.h"
#include "Storage/FileNotFoundError.h"
#include "Storage/Library.h"

namespace sim36::monitor {

using storage::DiskBackend;
using storage::Vtoc;

namespace {

// readSector fails for a sector past the end, or for a host read error
// inside the volume.
std::string unreadableSector(long long sector, long long sectors)
{
    if (sectors <= 0) return fmt::format("sector {} is outside the volume: no volume is attached", sector);
    if (sector >= sectors)
        return fmt::format("sector {} is outside the volume: sectors run from 0 to {}", sector, sectors - 1);
    return fmt::format("sector {} could not be read from the volume image", sector);
}

const char* boolText(bool v) { return v ? "True" : "False"; }

}  // namespace

std::string MonitorCli::hexDump(const uint8_t* b, int len, int baseAddr)
{
    std::string out;
    for (int i = 0; i < len; i += 16) {
        const int n = std::min(16, len - i);
        std::string hex;
        for (int j = 0; j < n; ++j) hex += fmt::format("{:02x} ", b[i + j]);
        std::string txt;
        for (int j = 0; j < n; ++j) {
            const uint16_t cp = storage::Ebcdic::toUnicode(b[i + j]);
            txt.push_back(cp >= ' ' && cp < 127 ? static_cast<char>(cp) : '.');
        }
        out += fmt::format("{:06x}  {:<48} |{}|\n", baseAddr + i, hex, txt);
    }
    return out;
}

void MonitorCli::executeTokens(const std::vector<std::string>& a)
{
    if (a.empty()) return;
    const std::string verb = toLower(a[0]);
    if (verb == "show") show(a);
    else if (verb == "vtoc") showVtoc(a);
    else if (verb == "lib") showLibrary(a);
    else if (verb == "dump") dump(a);
    else if (verb == "sector") dumpSector(a);
    else if (verb == "set") setRegister(a);
    else if (verb == "trace") setTrace(a);
    else if (verb == "boot") boot();
    else if (verb == "ipl") ipl(a);
    else if (verb == "load") load(a);
    else if (verb == "loadfile") loadFile(a);
    else if (verb == "diskread") diskRead(a);
    else if (verb == "dis") disassemble(a);
    else if (verb == "step") step(a);
    else if (verb == "break") breakCommand(a);
    else if (verb == "watch") watch(a);
    else if (verb == "poke") poke(a);
    else if (verb == "patch") patch(a);
    else if (verb == "findmem") findMemory(a);
    else if (verb == "addrmap") addressMap(a);
    else if (verb == "selftest") selfTest();
    else if (verb == "ace") showAce(a);
    else if (verb == "iob") showIob(a);
    else if (verb == "tu") showUnitBlock(a);
    else if (verb == "sched") sched();
    else if (verb == "conformance") conformance();
    else if (verb == "breakm") breakMember(a);
    else if (verb == "whereis") whereIs(a);
    else if (verb == "tasklist") taskList(a);
    else if (verb == "mapstate") mapState(a);
    else if (verb == "sqsstate") systemQueueSpaceState(a);
    else if (verb == "modules") modules(a);
    else if (verb == "modstorage") moduleStorage(a);
    else if (verb == "residency") residency(a);
    else if (verb == "smf") systemMeasurement(a);
    else if (verb == "allocchain") allocationChain(a);
    else if (verb == "xferid") transferById(a);
    else if (verb == "xferterm") transferTerminationContinuation(a);
    else if (verb == "termscan") terminationDependencyScan(a);
    else if (verb == "actions") actions();
    else if (verb == "timers") timers(a);
    else if (verb == "comm") commLines(a);
    else if (verb == "start") startExecution(a);
    else if (verb == "stop") stopExecution(a);
    else if (verb == "wait") waitCommand(a);
    else if (verb == "stations") stations();
    else if (verb == "listener-auto-signon") listenerAutoSignOn(a);
    else if (verb == "wddqstate") wddqState(a);
    else if (verb == "wsoutput") workstationOutput(a);
    else if (verb == "prtwrite") printerWrite(a);
    else if (verb == "prtend") printerEndJob(a);
    else if (verb == "wswrite") workstationWrite(a);
    else if (verb == "console") consoleCommand(a);
    else if (verb == "panel") panelCommand(a);
    else if (verb == "wsformat") workstationFormat(a);
    else if (verb == "wsinvite") workstationInvite(a);
    else if (verb == "wsinput") workstationInput(a);
    else if (verb == "wsread") workstationRead(a);
    else if (verb == "wsconfig") wsConfig(a);
    else if (verb == "wsioch") wsIoch(a);
    else if (verb == "wsstate") workstationSessionState(a);
    else if (verb == "wsscan") workStationScanSurvey(a);
    else if (verb == "wscontract") wsContract(a);
    else if (verb == "wsqueue") workStationScanQueue(a);
    else if (verb == "wshri") workStationHriReport(a);
    else if (verb == "svtubstate") svtubDecisionState(a);
    else if (verb == "wspresent") wsPresent(a);
    else if (verb == "wspresentst") wsPresentStation(a);
    else if (verb == "tfrm36") tfrM36(a);
    else if (verb == "wsaid") wsAid(a);
    else if (verb == "wsoc") wsOc(a);
    else if (verb == "wsuser") wsUser(a);
    else if (verb == "wspresentws") wsPresentWs(a);
    else if (verb == "wspost") wsPost(a);
    else if (verb == "postrk") postRk(a);
    else if (verb == "callssp") callSsp(a);
    else if (verb == "signonstmt") signOnStatement(a);
    else if (verb == "signoncmd") signOnCommand(a);
    else if (verb == "signonreq") signOnRequest(a);
    else if (verb == "wsattach") wsAttach(a);
    else if (verb == "consoleelem") consoleElement(a);
    else if (verb == "consolemsg") consoleMessage(a);
    else if (verb == "signonexp") signonExp(a);
    else if (verb == "cptcstate") cptcState(a);
    else if (verb == "tutopology") tuTopology(a);
    else if (verb == "diskette") diskette(a);
    else if (verb == "tape") tape(a);
    else if (verb == "dsktread") disketteRead(a);
    else if (verb == "dsktwrite") disketteWrite(a);
    else if (verb == "tapetest") tapeTest(a);
    else if (verb == "tapesvc") tapeSvc(a);
    else if (verb == "savemain") saveMain(a);
    else
        throw MonitorError("'" + a[0] + "' is not ported yet (milestone 7)");
}

void MonitorCli::show(const std::vector<std::string>& a)
{
    const std::string what = a.size() > 1 ? toLower(a[1]) : "cpu";
    if (what == "workstation") {
        if (a.size() != 4 || !equalsIgnoreCase(a[3], "pipeline")) {
            fmt::print("usage: show workstation <station-id|W1..W7> pipeline\n");
            return;
        }
        workstationPipeline(a[2]);
    } else if (what == "cpu" && a.size() > 2 && (equalsIgnoreCase(a[2], "history") || equalsIgnoreCase(a[2], "hot"))) {
        showMspHistory(a);
    } else if (what == "cpu") {
        const machine::MspRegisters& r = m_.state.msp;
        fmt::print("IAR {:04X}  ARR {:04X}  XR1 {:04X}  XR2 {:04X}  PSR {:02X}\n", r.iar, r.arr, r.xr1, r.xr2, r.psr());
        fmt::print("PMR {:02X}  CMR {:02X}  translated={}\n", r.pmr(), r.cmr, boolText(r.translatedAddressing()));
        // The prefixes are part of the addresses above, not decoration.
        fmt::print("PACT iar {:02X}  dir {:02X}  xr1 {:02X}  xr2 {:02X}   WR4 {:04X} WR5 {:04X} WR6 {:04X} WR7 {:04X}\n",
                   r.pactIar, r.pactDir, r.pactXr1, r.pactXr2, r.wr[4], r.wr[5], r.wr[6], r.wr[7]);
        fmt::print("stopped={}  instructions={}  preemptable={}\n", boolText(m_.msp().stopped()),
                   m_.msp().instructionsExecuted(), boolText(m_.msp().atPreemptionPoint()));
        if (m_.msp().stopped() && !m_.msp().stopReason().empty()) fmt::print("reason: {}\n", m_.msp().stopReason());
    } else if (what == "storage") {
        fmt::print("main storage {} KB ({} bytes)\n", m_.state.installedMainStorageBytes() / 1024,
                   m_.state.installedMainStorageBytes());
        const DiskBackend& d = m_.diskBackend();
        fmt::print("volume {}: {} sectors, {} blocks, {}\n", d.path(), d.sectorCount(), d.blockCount(),
                   d.readOnly() ? "read-only" : "writable");
    } else if (what == "atr") {
        // The task's 32 address translation registers.  FFFF is "not mapped".
        // `show atr all` adds the other groups by system address: task group
        // 1 at 80, the I/O ATRs 40-63 at A8 (a cycle steal with IOCL E bit 40
        // reaches them from A0), task group 0 at C0, I/O ATRs 0-31 at E0.
        if (a.size() > 2 && !equalsIgnoreCase(a[2], "all")) {
            fmt::print("usage: show atr [all]\n");
            return;
        }
        if (a.size() > 2) {
            const machine::MspRegisters& r = m_.state.msp;
            for (int i = 0; i < 128; i += 8) {
                const int sys = 0x80 + i;
                if (sys == 0xA0) {
                    // The PACT registers are not ATRs; they share the address space.
                    fmt::print("A0 PACT  : dir {:02X} xr1 {:02X} xr2 {:02X} iar {:02X} reg {:02X} atr {:02X} csp {:02X}\n", r.pactDir,
                               r.pactXr1, r.pactXr2, r.pactIar, r.pactReg, r.pactAtr, r.pactCsp);
                    continue;
                }
                const char* group = sys < 0xA0 ? "task 1" : sys < 0xC0 ? "I/O 1" : sys < 0xE0 ? "task 0" : "I/O 0";
                std::string line = fmt::format("{:02X} {:<6}:", sys, group);
                for (int j = 0; j < 8; ++j) line += fmt::format(" {:04X}", m_.state.atr[i + j]);
                fmt::print("{}\n", line);
            }
            return;
        }
        for (int i = 0; i < 32; i += 8) {
            std::string line = fmt::format("ATR {:>2}:", i);
            for (int j = 0; j < 8; ++j) line += fmt::format(" {:04X}", m_.state.atr[machine::MachineState::kAtrTaskGroup0 + i + j]);
            fmt::print("{}\n", line);
        }
    } else if (what == "atrfiles") {
        showAtrFiles();
    } else if (what == "csp" || what.rfind("csp:", 0) == 0) {
        if (auto* microcode = microcodeCsp()) {
            if (a.size() > 2 && (equalsIgnoreCase(a[2], "history") || equalsIgnoreCase(a[2], "hot"))) {
                showCspHistory(cspProcessor(what), a);
                return;
            }
            showMicrocodeCsp(*microcode, cspProcessor(what));
            return;
        }
        if (what != "csp") cspProcessor(what);   // refuses: no controller processor on the native CSP
        fmt::print("model {}\n", m_.controlStorage().modelName());
        fmt::print("transient area busy={} queue={}\n", boolText(m_.controlStorage().transients().busy()),
                   m_.controlStorage().transients().queueDepth());
    } else {
        fmt::print("show what? config|status|terminal|cpu|storage|csp|atr|atrfiles|workstation\n");
    }
}

void MonitorCli::showVtoc(const std::vector<std::string>& a) { fmt::print("{}", media::vtocCommand(m_.diskBackend(), a)); }

void MonitorCli::showLibrary(const std::vector<std::string>& a)
{
    if (media::isLibraryCsForm(a)) {
        fmt::print("{}", media::libraryCommand(m_.diskBackend(), m_.media().diskette.medium(), a));
        return;
    }
    fmt::print("{}", media::libraryCommand(m_.diskBackend(), nullptr, a));
}

void MonitorCli::dumpSector(const std::vector<std::string>& a)
{
    // Alter form: `sector <n> <byte-offset> <hex bytes>` writes bytes into the
    // sector, the disk-storage counterpart of `poke` for main storage.  It is
    // told apart from the display form by its third argument; the display form
    // stays with media::sectorCommand.
    if (a.size() >= 4) {
        const long long s = parseDecimalArgument(a[1], "sector", 0);
        const int offset = intArgument(a[2], "byte offset", 0);
        std::vector<uint8_t> bytes;
        if (!parseHexBytes(a, 3, bytes)) return;
        if (offset < 0 || offset + static_cast<int>(bytes.size()) > DiskBackend::kSectorBytes)
            throw MonitorError(fmt::format("sector write {}+{} outside the {}-byte sector", offset, bytes.size(),
                                           DiskBackend::kSectorBytes));
        // A read-only attach refuses; a writable or overlay attach accepts.
        // An overlay holds the change in memory and never touches the file,
        // which is how a licensed volume is altered safely.
        if (m_.diskBackend().readOnly() && !m_.diskBackend().isOverlay())
            throw MonitorError("the disk is attached read-only; attach it writable or with an overlay to alter it");
        uint8_t b[DiskBackend::kSectorBytes];
        if (!m_.diskBackend().readSector(s, b))
            throw MonitorError(unreadableSector(s, m_.diskBackend().sectorCount()));
        for (std::size_t i = 0; i < bytes.size(); ++i) b[offset + static_cast<int>(i)] = bytes[i];
        if (!m_.diskBackend().writeSector(s, b))
            throw MonitorError(unreadableSector(s, m_.diskBackend().sectorCount()));
        fmt::print("wrote {} byte(s) at sector {} offset {}\n", bytes.size(), s, offset);
        return;
    }
    // On the microcode CSP the 21ED drives keep their own cylinders, and what
    // a read-only volume refuses, outside the volume: `sector` shows those too.
    const processors::microcode::MicrocodeControlProcessor* cp = microcodeCsp();
    fmt::print("{}", media::sectorCommand(m_.diskBackend(), a, cp != nullptr ? &cp->fixedDiskStores() : nullptr));
}

void MonitorCli::dump(const std::vector<std::string>& a)
{
    if (a.size() < 2) { fmt::print("dump [cs] <addr|xr1|xr2> [len]\n"); return; }
    if (auto cp = controlStorageForm(a)) { dumpControlStorage(*cp, a); return; }
    int addr;
    if (equalsIgnoreCase(a[1], "xr1")) addr = m_.state.msp.xr1;
    else if (equalsIgnoreCase(a[1], "xr2")) addr = m_.state.msp.xr2;
    else addr = hexArgument(a[1], "dump address");
    const int len = a.size() > 2 ? hexArgument(a[2], "dump length") : 64;
    if (len < 0 || !m_.state.inRange(addr, len))
        throw MonitorError(fmt::format("guest access {:06X}+{} outside {:06X} bytes of main storage",
                                       addr, len, m_.state.backingBytes()));
    std::vector<uint8_t> b(static_cast<std::size_t>(len));
    m_.state.read(addr, b.data(), len);
    fmt::print("{}", hexDump(b.data(), len, addr));
}

void MonitorCli::setRegister(const std::vector<std::string>& a)
{
    if (a.size() > 1 && (equalsIgnoreCase(a[1], "csp") || toLower(a[1]).rfind("csp:", 0) == 0)) {
        setCspRegister(a);
        return;
    }
    if (a.size() < 3) { fmt::print("set <reg> <hex>\n"); return; }
    machine::MspRegisters& r = m_.state.msp;
    const std::string reg = toLower(a[1]);
    // The PSR and the PACT prefixes are one byte; the rest are halfwords.
    const bool byteWide = reg == "psr" || reg == "pxr1" || reg == "pxr2" || reg == "pdir" || reg == "piar";
    const bool known = byteWide || reg == "iar" || reg == "xr1" || reg == "xr2" || reg == "arr" || reg == "wr4" ||
                       reg == "wr5" || reg == "wr6" || reg == "wr7";
    if (!known) { fmt::print("unknown register\n"); return; }
    const uint16_t v = static_cast<uint16_t>(hexArgument(a[2], reg + " value", byteWide ? 0xFF : 0xFFFF));
    if (reg == "iar") r.iar = v;
    else if (reg == "xr1") r.xr1 = v;
    else if (reg == "xr2") r.xr2 = v;
    else if (reg == "arr") r.arr = v;
    else if (reg == "psr") {
        // The hardware keeps exactly one of the high, low and equal bits
        // (5, 6, 7) on, so a load that names none or several of them is
        // normalised.  Say so rather than echo a value the PSR does not hold.
        const auto wanted = static_cast<uint8_t>(v);
        r.loadPsr(wanted);
        if (const char* rule = machine::MspRegisters::psrLoadRule(wanted)) {
            fmt::print("{} = {:04X} ({:02X} loaded as {:02X}: {})\n", a[1], r.psr(), wanted, r.psr(), rule);
            return;
        }
    }
    // The PACT prefixes are the top third of an index register and the mode
    // selector for the path it addresses through.
    else if (reg == "pxr1") r.pactXr1 = static_cast<uint8_t>(v);
    else if (reg == "pxr2") r.pactXr2 = static_cast<uint8_t>(v);
    else if (reg == "pdir") r.pactDir = static_cast<uint8_t>(v);
    else if (reg == "piar") r.pactIar = static_cast<uint8_t>(v);
    else r.wr[reg[2] - '0'] = v;
    fmt::print("{} = {:04X}\n", a[1], v);
}

void MonitorCli::setTrace(const std::vector<std::string>& a)
{
    if (a.size() < 2) { fmt::print("trace is {}\n", traceFlagsToString(m_.trace.flags.load())); return; }
    if (equalsIgnoreCase(a[1], "workstation")) {
        workstationTrace(a);
        return;
    }
    // `trace member <name>` restricts the full instruction trace to one module
    // past the load-0x1000 aliasing; `trace member off` clears it.
    if (equalsIgnoreCase(a[1], "member")) {
        if (a.size() > 2 && !equalsIgnoreCase(a[2], "off")) {
            std::string name = a[2];
            while (!name.empty() && name[0] == '#') name.erase(name.begin());
            for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            m_.msp().traceMemberFilter = name;
            fmt::print("instruction trace restricted to member matching \"{}\"\n", name);
        } else {
            m_.msp().traceMemberFilter.clear();
            fmt::print("instruction trace member filter cleared\n");
        }
        return;
    }
    if (equalsIgnoreCase(a[1], "off")) {
        m_.trace.flags.store(TraceNone);
    } else {
        std::string joined;
        for (std::size_t i = 1; i < a.size(); ++i) {
            if (i != 1) joined += ",";
            joined += a[i];
        }
        try {
            m_.trace.flags.store(parseTraceFlags(joined));
        } catch (const std::invalid_argument& e) {
            throw MonitorError(e.what());
        }
    }
    fmt::print("trace = {}\n", traceFlagsToString(m_.trace.flags.load()));
}

void MonitorCli::ipl(const std::vector<std::string>& a)
{
    if (refuseWhileRunning("ipl")) return;
    if (a.size() > 2) throw MonitorError("usage: ipl [pause]");
    const bool pause = a.size() == 2 && equalsIgnoreCase(a[1], "pause");
    if (a.size() == 2 && !pause)
        throw MonitorError("usage: ipl [pause] (IPL is non-blocking; use 'wait idle [seconds]' to synchronize)");
    m_.reset();
    resetHostEventState();
    if (!m_.vtocsRead()) m_.readVtocs();
    // No machine-security clause here: the emulator writes no sign-on mode
    // to the guest, so the only true statement is which volume was attached.
    fmt::print("IPL started: {}, disk {}, console {}\n", m_.config.model,
               std::filesystem::path(m_.config.volumePath).filename().string(),
               m_.config.twx1Bus(0) ? "twx1 " + m_.config.twx1[0].endpoint() : std::string("W1 (monitor)"));
    if (pause) {
        fmt::print("IPL paused before instruction 1; use 'step N' or 'start'\n");
        return;
    }
    startExecution(&m_.controlProcessor(), "IPL started");
}

void MonitorCli::boot()
{
    // Resetting the machine under a live run would pull the state out from
    // under the loop that is executing it.
    if (refuseWhileRunning("boot")) return;
    m_.reset();
    resetHostEventState();
    if (!m_.vtocsRead()) m_.readVtocs();
    // The boot record is the first sector of #SYSWORK, immediately after
    // VOL1.  It names the phase 1 and phase 2 members and the library.
    const storage::VtocEntry* sysWork = m_.find("SYSWORK");
    if (sysWork == nullptr) { fmt::print("no #SYSWORK in the system VTOC\n"); return; }
    uint8_t rec[DiskBackend::kSectorBytes];
    if (!m_.diskBackend().readSector(sysWork->extentSector, rec))
        throw MonitorError(unreadableSector(sysWork->extentSector, m_.diskBackend().sectorCount()));
    fmt::print("boot record at sector {}:\n", sysWork->extentSector);
    fmt::print("{}", hexDump(rec, 128, 0));
    const storage::VtocEntry* lib = m_.find("LIBRARY");
    if (lib != nullptr) fmt::print("#LIBRARY extent {}, {} sectors\n", lib->extentSector, lib->allocatedSectors);
    fmt::print("(phase 1 execution is not implemented)\n");
}

// Load a type-O member at its link address.  Member sectors in a library
// directory are relative to the library extent.
void MonitorCli::load(const std::vector<std::string>& a)
{
    if (a.size() < 3) { fmt::print("load <library> <member>\n"); return; }
    if (!m_.vtocsRead()) m_.readVtocs();
    const storage::VtocEntry* lib = m_.find(a[1]);
    if (lib == nullptr || lib->type != storage::VtocEntryType::Library) { fmt::print("no such library\n"); return; }
    auto members = storage::LibraryDirectory::read(m_.diskBackend(), *lib, 512);
    std::string want = a[2];
    for (char& c : want) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const storage::LibraryMember* mem = nullptr;
    for (const auto& mm : members) {
        std::string n = mm.name;
        for (char& c : n) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (n == want) { mem = &mm; break; }
    }
    if (mem == nullptr) { fmt::print("no member {} in {}\n", want, lib->name); return; }
    if (mem->sectors <= 0 || mem->relativeSector <= 0) {
        fmt::print("{}: directory entry carries no usable extent - the member "
                   "sector and length fields are not decoded yet\n", mem->name);
        return;
    }
    const int at = mem->linkAddress;
    std::vector<uint8_t> buf(static_cast<std::size_t>(mem->sectors) * DiskBackend::kSectorBytes);
    for (int i = 0; i < mem->sectors; ++i)
        m_.diskBackend().readSector(mem->absoluteSector(*lib) + i, buf.data() + static_cast<std::size_t>(i) * DiskBackend::kSectorBytes);
    const int n = std::min(static_cast<int>(buf.size()), m_.state.backingBytes() - at);
    m_.state.write(at, buf.data(), n);
    m_.state.msp.iar = static_cast<uint16_t>(at);
    fmt::print("loaded {} ({} sectors) at {:04X}; IAR set\n", mem->name, mem->sectors, at);
}

// Load raw bytes, so a decode run can be diffed over exactly the same input.
void MonitorCli::loadFile(const std::vector<std::string>& a)
{
    if (auto cp = controlStorageForm(a)) { loadControlStorage(*cp, a); return; }
    if (a.size() < 3) { fmt::print("loadfile [cs] <path> <hexaddr>\n"); return; }
    std::ifstream in(a[1], std::ios::binary);
    if (!in) throw storage::FileNotFoundError::forPath(a[1]);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const int at = hexArgument(a[2], "load address");
    const int n = std::min(static_cast<int>(b.size()), m_.state.backingBytes() - at);
    if (n < 0 || !m_.state.inRange(at, n))
        throw MonitorError(fmt::format("guest access {:06X}+{} outside {:06X} bytes of main storage",
                                       at, n, m_.state.backingBytes()));
    m_.state.write(at, b.data(), n);
    m_.state.msp.iar = static_cast<uint16_t>(at);
    // What does not fit is left out, and said so: the bytes up to the end of
    // main storage are loaded.
    if (static_cast<std::size_t>(n) < b.size())
        fmt::print("loaded {} of {} bytes at {:04X}; the last {} did not fit below the end of main storage at {:06X}\n",
                   n, b.size(), at, b.size() - static_cast<std::size_t>(n), m_.state.backingBytes());
    else
        fmt::print("loaded {} bytes at {:04X}\n", b.size(), at);
}

void MonitorCli::disassemble(const std::vector<std::string>& a)
{
    if (media::isModuleDisassembly(a)) {
        auto* csp = microcodeCsp();
        fmt::print("{}", media::disassembleCommand(m_.media().diskette.medium(), &m_.diskBackend(), a,
                                                   csp != nullptr ? csp->family().convention
                                                                  : media::conventionForModel(m_.config.model)));
        return;
    }
    if (auto cp = controlStorageForm(a)) { disassembleControlStorage(*cp, a); return; }
    int addr = a.size() > 1 ? hexArgument(a[1], "disassembly address") : m_.state.msp.iar;
    const int count = a.size() > 2 ? intArgument(a[2], "instruction count", 0) : 16;
    for (int i = 0; i < count; ++i) {
        const processors::Instruction insn = m_.msp().decode(addr);
        if (m_.state.faulted())
            throw MonitorError(m_.state.faultMessage());
        std::string hex;
        for (std::size_t k = 0; k < insn.rawLength(); ++k) hex += fmt::format("{:02x}", insn.raw[k]);
        fmt::print("{:04x}  {:<14} {}\n", addr, hex, insn.toString());
        addr += insn.length;
    }
}

void MonitorCli::step(const std::vector<std::string>& a)
{
    // Bounded stepping uses the same event-aware driver loop as continuous
    // execution; nesting it inside that loop would reorder device
    // completion.
    if (refuseWhileRunning("step")) return;
    if (a.size() > 2) throw MonitorError("usage: step [instructions]");
    long long n = 1;
    if (a.size() > 1) {
        // Decimal, or hexadecimal with a 0x prefix.
        constexpr long long kMaxStep = 0x7FFFFFFFFFFFFFFFLL;
        const std::string& s = a[1];
        const bool hex = s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
        n = hex ? parseHexArgument(s, "step count", kMaxStep) : parseDecimalArgument(s, "step count", 1, kMaxStep);
    }
    if (n < 1) throw MonitorError("step count must be positive");
    // A fault or refused SVC deliberately sets the processor stop latch;
    // stepping is the bounded way to continue after inspecting that state.
    // Parked at the no-task exit the MSP holds no task's registers: only
    // host work the driver dispatches resumes it, as for `start`.
    // On the microcode CSP the count is CSP instructions, and the MSP runs
    // only when the microcode has started it.
    if (auto* microcode = microcodeCsp()) {
        // Counted as the core counts them: a prefix and the instruction it
        // modifies are two.  A stop has already printed the status line.
        // A breakpoint or watchpoint stop is passed, as the MSP passes its
        // breakpoint.
        microcode->resume();
        const uint64_t before = microcode->state().instructions;
        driveMachine(n);
        fmt::print("stepped {} CSP instruction(s)\n", microcode->state().instructions - before);
        if (microcode->state().stop == processors::microcode::CspStop::None)
            fmt::print("{}\n", microcode->statusText());
        return;
    }
    if (!(m_.msp().stopped() && m_.controlProcessor().parkedIdle())) m_.msp().start();
    const long long total = driveMachine(n);
    if (m_.msp().stopped())
        fmt::print("stopped after {} instruction(s): {}\n", total,
                   m_.msp().stopReason().empty() ? "stopped" : m_.msp().stopReason());
    else
        fmt::print("stepped {} instruction(s): limit reached\n", total);
}

// Execution breakpoints: `break <hexaddr> [name]`, `break list`, `break
// clear [addr]`, `break member <name|off>`.  The MSP halts when the guest
// IAR reaches the address, before that instruction runs.
void MonitorCli::breakCommand(const std::vector<std::string>& a)
{
    if (a.size() < 2) {
        fmt::print("break [cs[:<address>]] <hexaddr> [report] [name] | break csp[:<address>] src|level|io ... [report] | "
                   "break cpu svc|stop ... [report] | break list | break clear [cs[:<address>] [hexaddr] | "
                   "csp[:<address>] | cpu]\n"
                   "  cs names control storage (an address space), csp the CSP's events, cpu the MSP's events\n");
        return;
    }
    if (auto cp = controlStorageForm(a)) { breakControlStorage(*cp, a); return; }
    if (processorWord(a[1])) { breakProcessorEvent(a); return; }
    const std::string sub = toLower(a[1]);
    if (sub == "cpu") { breakMspEvent(a); return; }
    if (sub == "clear" && a.size() > 2 && processorWord(a[2])) { breakClearProcessor(a); return; }
    if (sub == "clear" && a.size() > 2 && equalsIgnoreCase(a[2], "cpu")) { breakClearMsp(); return; }
    if (sub == "clear")
        if (auto cp = controlStorageForm(a, 2)) { breakControlStorage(*cp, a); return; }
    if (sub == "list") {
        const auto& bps = m_.msp().breakpoints();
        auto* microcode = microcodeCsp();
        std::vector<processors::microcode::CspProcessorView> processors;
        if (microcode != nullptr) processors = microcode->processors();
        std::size_t csCount = 0;
        for (const auto& p : processors) csCount += p.core->breakpoints().size();
        const std::vector<std::string> events = processorEventLines();
        if (bps.empty() && csCount == 0 && events.empty()) { fmt::print("no breakpoints\n"); return; }
        fmt::print("{} breakpoint(s):\n", bps.size() + csCount + events.size());
        for (const auto& bp : bps) {
            // The member at that IAR for the current task is named once the
            // loader (milestone 5) can attribute it.
            fmt::print("  {:04X}{}{}\n", bp.first, m_.msp().reportingBreakpoint(bp.first) ? " report" : "",
                       bp.second.empty() ? "" : "  " + bp.second);
        }
        for (const auto& p : processors)
            for (const auto& bp : p.core->breakpoints())
                fmt::print("  {} {:04X}{}{}\n", p.space, bp.first, p.core->reportingBreakpoint(bp.first) ? " report" : "",
                           bp.second.empty() ? "" : "  " + bp.second);
        for (const std::string& line : events) fmt::print("{}\n", line);
        return;
    }
    if (sub == "member") {
        if (a.size() > 2 && toLower(a[2]) != "off") {
            std::string name = a[2];
            while (!name.empty() && name[0] == '#') name.erase(name.begin());
            for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            m_.msp().breakMemberFilter = name;
            fmt::print("breakpoints now fire only in a member matching \"{}\"\n", name);
        } else {
            m_.msp().breakMemberFilter.clear();
            fmt::print("breakpoint member filter cleared\n");
        }
        return;
    }
    if (sub == "clear") {
        if (a.size() > 2) {
            const int at = hexArgument(a[2], "breakpoint address", 0xFFFF);
            fmt::print("{}\n", m_.msp().clearBreakpoint(static_cast<uint16_t>(at))
                                   ? fmt::format("cleared breakpoint at {:04X}", at)
                                   : fmt::format("no breakpoint at {:04X}", at));
        } else {
            m_.msp().clearAllBreakpoints();
            if (auto* microcode = microcodeCsp())
                for (const auto& p : microcode->processors()) p.core->clearBreakpoints();
            clearProcessorEvents();
            fmt::print("all breakpoints cleared\n");
        }
        return;
    }
    const int addr = hexArgument(a[1], "breakpoint address");
    if (addr > 0xFFFF) {
        fmt::print("break: address must be a 16-bit guest IAR (0000-FFFF)\n");
        return;
    }
    const bool report = takeReportWord(a, 2);
    std::string name;
    for (std::size_t i = report ? 3 : 2; i < a.size(); ++i) {
        if (!name.empty()) name += " ";
        name += a[i];
    }
    m_.msp().setBreakpoint(static_cast<uint16_t>(addr), name, report);
    if (report) installMspBreakReporter();
    fmt::print("{} set at {:04X}{}\n", report ? "reporting breakpoint" : "breakpoint", addr,
               name.empty() ? "" : " (" + name + ")");
}

// Watch guest storage: every write to the range is reported with the value
// before and after and the instruction address that did it.  A watchpoint
// sees the write however it was addressed.
void MonitorCli::watch(const std::vector<std::string>& a)
{
    auto* microcode = microcodeCsp();
    if (a.size() >= 2 && equalsIgnoreCase(a[1], "off")) {
        m_.state.clearWatches();
        m_.state.onWatchWrite = nullptr;
        wsContractAutoWatch_ = false;
        wsContractWatchStation_.clear();
        if (microcode != nullptr)
            for (const auto& p : microcode->processors()) {
                p.controlStore->clearWatches();
                p.core->onWatchStore = nullptr;
            }
        fmt::print("watchpoints cleared\n");
        return;
    }
    if (a.size() >= 2 && equalsIgnoreCase(a[1], "list")) {
        std::vector<processors::microcode::CspProcessorView> processors;
        if (microcode != nullptr) processors = microcode->processors();
        std::size_t count = m_.state.watches().size();
        for (const auto& p : processors) count += p.controlStore->watches().size();
        if (count == 0) { fmt::print("no watchpoints\n"); return; }
        fmt::print("{} watchpoint(s):\n", count);
        for (const auto& w : m_.state.watches()) fmt::print("  {:04X}..{:04X}\n", w.first, w.second);
        for (const auto& p : processors)
            for (const auto& w : p.controlStore->watches())
                fmt::print("  {} {:04X}..{:04X}\n", p.space, w.first, w.second);
        return;
    }
    if (a.size() < 2) { fmt::print("watch [cs] <addr> [len] | off | list\n"); return; }
    if (auto cp = controlStorageForm(a)) { watchControlStorage(*cp, a); return; }
    const int at = hexArgument(a[1], "watch address");
    const int len = a.size() > 2 ? hexArgument(a[2], "watch length") : 1;
    m_.state.addWatch(at, at + len - 1);
    installWatchReporter();
    fmt::print("watching {:04X}..{:04X} ({} watchpoint(s))\n", at, at + len - 1, m_.state.watchCount());
}

void MonitorCli::installWatchReporter()
{
    m_.state.onWatchWrite = [this](int addr, int n, const std::vector<uint8_t>& before,
                                   const std::vector<uint8_t>& after) {
        auto hex = [](const std::vector<uint8_t>& v) {
            std::string s;
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (i != 0) s += " ";
                s += fmt::format("{:02X}", v[i]);
            }
            return s;
        };
        // The writing instruction is attributed to a member once the loader
        // (milestone 5) can name the one running at the aliased 0x1000.
        const std::string where = m_.msp().memberResolver ? m_.msp().memberResolver() : std::string();
        // On the microcode CSP a store by a CSP instruction names that
        // instruction, its level and count, as `watch cs` does.
        std::string by;
        if (auto* microcode = microcodeCsp())
            for (const auto& p : microcode->processors()) {
                uint16_t at = 0;
                if (p.core->executingInstruction(at)) {
                    by = fmt::format("  by {} {:04X}, level {}, instruction {}", p.space, at,
                                     processors::microcode::CspTraceFile::levelChar(p.state->level),
                                     p.state->instructions);
                    break;
                }
            }
        fmt::print("watch {:04X}..{:04X} <- {} (was {})  at IAR {:04X}{}{}\n", addr, addr + n - 1, hex(after),
                   hex(before), m_.state.msp.iar, where.empty() ? "" : "  in " + where, by);
        if (wsContractAutoWatch_) {
            const int added = refreshWsContractWatches();
            if (added != 0)
                fmt::print("WS-CONTRACT auto-watch derived {} new predicate watch(es) from live QH50/QH112 topology\n", added);
        }
    };
}

bool MonitorCli::parseHexBytes(const std::vector<std::string>& a, std::size_t from, std::vector<uint8_t>& out)
{
    std::string text;
    for (std::size_t i = from; i < a.size(); ++i) text += a[i];
    if (text.size() % 2 != 0) { fmt::print("hex needs an even number of digits\n"); return false; }
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 2) {
        for (int k = 0; k < 2; ++k)
            if (!std::isxdigit(static_cast<unsigned char>(text[i + k])))
                throw MonitorError(fmt::format("byte '{}' is not a hexadecimal number from 00 to FF", text.substr(i, 2)));
        out.push_back(static_cast<uint8_t>(std::strtoul(text.substr(i, 2).c_str(), nullptr, 16)));
    }
    return true;
}

void MonitorCli::poke(const std::vector<std::string>& a)
{
    if (auto cp = controlStorageForm(a)) { pokeControlStorage(*cp, a); return; }
    if (a.size() < 3) { fmt::print("poke [cs] <hexaddr> <hexbyte...>\n"); return; }
    const int at = hexArgument(a[1], "poke address");
    std::vector<uint8_t> b;
    if (!parseHexBytes(a, 2, b)) return;
    for (std::size_t i = 0; i < b.size(); ++i) {
        m_.state.writeByte(at + static_cast<int>(i), b[i]);
        if (m_.state.faulted()) throw MonitorError(m_.state.faultMessage());
    }
    fmt::print("poked {} byte(s) at {:04X}\n", b.size(), at);
}

// Patch-on-reach: force a value at a specific instruction and CONTINUE.
void MonitorCli::patch(const std::vector<std::string>& a)
{
    if (a.size() < 2 || a[1] == "list") {
        bool any = false;
        for (const auto& kv : m_.msp().patchList())
            for (const auto& p : kv.second) {
                fmt::print("patch @{:04X}: kind {} target {:04X} := {:04X}\n", kv.first, p.kind, p.a, p.v);
                any = true;
            }
        if (!any) fmt::print("no patches\n");
        return;
    }
    if (a[1] == "off") { m_.msp().clearPatches(); fmt::print("patches cleared\n"); return; }
    if (a.size() < 4) {
        fmt::print("usage: patch <iar> mem|mem16 <addr> <val> | patch <iar> wr <n> <val> | "
                   "patch <iar> xr1|xr2 <val> | patch list|off\n");
        return;
    }
    const int iar = hexArgument(a[1], "patch IAR", 0xFFFF);
    const std::string kind = toLower(a[2]);
    processors::MainStorageProcessor::IarPatch pp;
    auto arg = [&](std::size_t i, const char* what) {
        if (i >= a.size()) throw MonitorError(fmt::format("patch {}: missing {}", kind, what));
        return hexArgument(a[i], fmt::format("patch {}", what));
    };
    if (kind == "mem") { pp.kind = 0; pp.a = arg(3, "address"); pp.v = arg(4, "value"); }
    else if (kind == "mem16") { pp.kind = 1; pp.a = arg(3, "address"); pp.v = arg(4, "value"); }
    else if (kind == "wr") { pp.kind = 2; pp.a = arg(3, "register"); pp.v = arg(4, "value"); }
    else if (kind == "xr1") { pp.kind = 3; pp.v = arg(3, "value"); }
    else if (kind == "xr2") { pp.kind = 4; pp.v = arg(3, "value"); }
    else { fmt::print("unknown patch kind '{}'\n", kind); return; }
    m_.msp().addPatch(static_cast<uint16_t>(iar), pp);
    fmt::print("patch armed at IAR {:04X} ({})\n", iar, kind);
}

// Read-only byte-pattern search over real guest storage.
void MonitorCli::findMemory(const std::vector<std::string>& a)
{
    if (auto cp = controlStorageForm(a)) { findControlStorage(*cp, a); return; }
    if (a.size() < 2) { fmt::print("findmem [cs] <hexbytes>\n"); return; }
    std::vector<uint8_t> pattern;
    if (!parseHexBytes(a, 1, pattern) || pattern.empty()) return;
    const uint8_t* storage = m_.state.raw();
    const int size = m_.state.backingBytes();
    int found = 0;
    for (int at = 0; at <= size - static_cast<int>(pattern.size()); ++at) {
        std::size_t i = 0;
        while (i < pattern.size() && storage[at + static_cast<int>(i)] == pattern[i]) ++i;
        if (i != pattern.size()) continue;
        fmt::print("findmem {:06X}\n", at);
        ++found;
    }
    fmt::print("findmem: {} match(es) for {} byte(s)\n", found, pattern.size());
}

// Explain one MSP address-path calculation without reading or changing
// guest storage: the 16-bit wrap in the register, then the PACT prefix's
// choice of translated or real addressing.
void MonitorCli::addressMap(const std::vector<std::string>& a)
{
    if (a.size() < 2 || a.size() > 4) {
        fmt::print("addrmap <direct|xr1|xr2|iar> [hex-disp] [read|write]\n");
        return;
    }
    const std::string path = toLower(a[1]);
    const machine::MspRegisters& r = m_.state.msp;
    uint16_t basis;
    uint8_t pact;
    if (path == "direct") { basis = 0; pact = r.pactDir; }
    else if (path == "xr1") { basis = r.xr1; pact = r.pactXr1; }
    else if (path == "xr2") { basis = r.xr2; pact = r.pactXr2; }
    else if (path == "iar") { basis = r.iar; pact = r.pactIar; }
    else { fmt::print("addrmap: path must be direct, xr1, xr2, or iar\n"); return; }

    int displacement = 0;
    bool forWrite = false;
    for (std::size_t i = 2; i < a.size(); ++i) {
        if (equalsIgnoreCase(a[i], "read")) forWrite = false;
        else if (equalsIgnoreCase(a[i], "write")) forWrite = true;
        else displacement = hexArgument(a[i], "addrmap displacement");
    }
    if (displacement > 0xFFFF) {
        fmt::print("addrmap: displacement must be 0000-FFFF\n");
        return;
    }
    const int sum = basis + displacement;
    const uint16_t logical = static_cast<uint16_t>(sum);
    const bool wrapped = sum > 0xFFFF;
    const char* operation = forWrite ? "write" : "read";
    fmt::print("addrmap {}: {:02X}:{:04X} + {:04X} -> {:02X}:{:04X}{} ({})\n", path, pact, basis, displacement, pact,
               logical, wrapped ? " [16-bit wrap]" : "", operation);

    using machine::MachineState;
    if ((pact & machine::MspRegisters::kPactPmrBit) == 0) {
        const int real = ((pact & MachineState::kPactAddressBits) << 16) | logical;
        fmt::print("  untranslated: PACT address prefix {:02X} -> real {:06X}\n",
                   pact & MachineState::kPactAddressBits, real);
        return;
    }
    const int page = logical >> MachineState::kPageShift;
    const uint16_t atr = m_.state.atr[MachineState::kAtrTaskGroup0 + page];
    fmt::print("  translated: PACT bit 80 on; logical page {:02X} -> ATR[{}]={:04X}\n", page, page, atr);
    int real = 0;
    if (m_.state.resolve(logical, pact, MachineState::kAtrTaskGroup0, forWrite, real))
        fmt::print("  resolves to real {:06X}\n", real);
    else
        fmt::print("  STORAGE PROTECTION: ATR[{}]={:04X} rejects {} at logical {:04X}\n", page, atr, operation, logical);
}

// ---- the microcode CSP's debugging forms ------------------------------------
// The control storage forms of the storage verbs (`dis cs`, `dump cs`,
// `poke cs`, `findmem cs`, `watch cs`, `break cs`, `savemain cs`,
// `loadfile cs`) and `show csp` / `set csp`.  Each is the MSP form with a
// leading `cs`, the same argument rules and messages, in 16-bit words where
// the MSP form has bytes.  On the native CSP every `cs` form refuses with
// one message.

using processors::microcode::ControlStore;
using processors::microcode::CspInstruction;
using processors::microcode::CspInstructionSet;
using processors::microcode::CspLevel;
using processors::microcode::CspOperation;
using processors::microcode::CspState;
using processors::microcode::CspTraceFile;
using processors::microcode::MicrocodeControlProcessor;

namespace {

// The words a command names must lie in installed control storage.
void requireInstalled(const ControlStore& cs, long long at, long long words)
{
    if (words < 0 || at + words > static_cast<long long>(cs.installedWords()))
        throw MonitorError(fmt::format("control storage access {:04X}+{} outside {:04X} words of installed control storage",
                                       at, words, cs.installedWords()));
}

}  // namespace

MicrocodeControlProcessor* MonitorCli::microcodeCsp()
{
    return dynamic_cast<MicrocodeControlProcessor*>(&m_.controlProcessor());
}

std::optional<processors::microcode::CspProcessorView> MonitorCli::controlStorageForm(
    const std::vector<std::string>& a, std::size_t at)
{
    if (a.size() <= at) return std::nullopt;
    const std::string word = toLower(a[at]);
    if (word != "cs" && word.rfind("cs:", 0) != 0) return std::nullopt;
    MicrocodeControlProcessor* cp = microcodeCsp();
    if (cp == nullptr)
        throw MonitorError("control storage belongs to the microcode CSP; this machine's CSP is " + m_.config.cspType);
    return cspProcessor(word == "cs" ? "csp" : "csp:" + word.substr(3));
}

// `csp` is the CSP itself; `csp:<address>` the controller processor behind
// the bus coupler at that channel address.
processors::microcode::CspProcessorView MonitorCli::cspProcessor(const std::string& word)
{
    MicrocodeControlProcessor* cp = microcodeCsp();
    if (cp == nullptr)
        throw MonitorError("the CSP registers belong to the microcode CSP; this machine's CSP is " + m_.config.cspType);
    const std::string w = toLower(word);
    const std::string selector = w.rfind("csp:", 0) == 0 ? w.substr(4) : std::string();
    processors::microcode::CspProcessorView v;
    if (cp->processor(selector, v)) return v;
    std::string known;
    for (const auto& p : cp->processors())
        if (!p.selector.empty()) known += (known.empty() ? "" : ", ") + p.selector;
    throw MonitorError(fmt::format("no controller processor at {} on this machine's channel{}", selector,
                                   known.empty() ? std::string(" (it has none)") : "; it has " + known));
}

// Hex words, as parseHexBytes takes bytes: the arguments from `from` on,
// joined, four digits a word.
bool MonitorCli::parseHexWords(const std::vector<std::string>& a, std::size_t from, std::vector<uint16_t>& out)
{
    std::string text;
    for (std::size_t i = from; i < a.size(); ++i) text += a[i];
    if (text.size() % 4 != 0) { fmt::print("hex words need four digits each\n"); return false; }
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 4) {
        for (int k = 0; k < 4; ++k)
            if (!std::isxdigit(static_cast<unsigned char>(text[i + k])))
                throw MonitorError(
                    fmt::format("word '{}' is not a hexadecimal number from 0000 to FFFF", text.substr(i, 4)));
        out.push_back(static_cast<uint16_t>(std::strtoul(text.substr(i, 4).c_str(), nullptr, 16)));
    }
    return true;
}

// `dis cs [address] [count]`: word addresses; the default is the running
// level's next instruction.  The word before an op 3 decides whether it is
// a JIO, and the word after a prefix is shown as the prefix modifies it.
void MonitorCli::disassembleControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    ControlStore& cs = (*cp.controlStore);
    long long addr = a.size() > 2 ? controlStorageAddress(cp, a[2], "disassembly address")
                                  : (*cp.core).registers().marValue();
    const processors::microcode::CspDebug* symbols = cp.core->debugState();
    const int count = a.size() > 3 ? intArgument(a[3], "instruction count", 0) : 16;
    requireInstalled(cs, addr, 1);
    bool prefixed = false;
    for (int i = 0; i < count && addr < static_cast<long long>(cs.installedWords()); ++i) {
        const auto at = static_cast<uint16_t>(addr);
        const uint16_t word = cs.word(at);
        const CspInstruction insn =
            CspInstructionSet::decode(word, cs.word(static_cast<uint16_t>(at + 1)), (*cp.family).convention,
                                      cs.word(static_cast<uint16_t>(at - 1)), prefixed);
        std::string hex = fmt::format("{:04x}", word);
        if (insn.length == 2) hex += fmt::format(" {:04x}", insn.secondWord);
        if (symbols != nullptr)
            if (const std::string label = symbols->labelAt(at); !label.empty()) fmt::print("{}:\n", label);
        fmt::print("{:04x}  {:<14} {}\n", at, hex, CspInstructionSet::disassemble(insn, (*cp.family).convention));
        prefixed = insn.operation == CspOperation::Prefix;
        addr += insn.length;
    }
}

// `dump cs <address> [length]`: words, eight a line, the address in words.
void MonitorCli::dumpControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() < 3) { fmt::print("dump cs <addr> [len]\n"); return; }
    const ControlStore& cs = (*cp.controlStore);
    const int addr = hexArgument(a[2], "dump address");
    const int len = a.size() > 3 ? hexArgument(a[3], "dump length") : 64;
    requireInstalled(cs, addr, len);
    std::string out;
    for (int i = 0; i < len; i += 8) {
        std::string line = fmt::format("{:04x} ", addr + i);
        for (int j = i; j < len && j < i + 8; ++j) line += fmt::format(" {:04x}", cs.word(static_cast<uint32_t>(addr + j)));
        out += line + "\n";
    }
    fmt::print("{}", out);
}

// `poke cs <address> <words>`.  Like `poke`, the write goes through the
// store path, so a control storage watch reports it.
void MonitorCli::pokeControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() < 4) { fmt::print("poke cs <hexaddr> <hexword...>\n"); return; }
    const int at = hexArgument(a[2], "poke address");
    std::vector<uint16_t> words;
    if (!parseHexWords(a, 3, words)) return;
    requireInstalled((*cp.controlStore), at, static_cast<long long>(words.size()));
    for (std::size_t i = 0; i < words.size(); ++i)
        (*cp.controlStore).setWord(static_cast<uint32_t>(at) + static_cast<uint32_t>(i), words[i]);
    fmt::print("poked {} word(s) at {} {:04X}\n", words.size(), cp.space, at);
}

// `findmem cs <words>`: over the installed words.
void MonitorCli::findControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() < 3) { fmt::print("findmem cs <hexwords>\n"); return; }
    std::vector<uint16_t> pattern;
    if (!parseHexWords(a, 2, pattern) || pattern.empty()) return;
    const ControlStore& cs = (*cp.controlStore);
    const auto size = static_cast<long long>(cs.installedWords());
    const auto n = static_cast<long long>(pattern.size());
    int found = 0;
    for (long long at = 0; at <= size - n; ++at) {
        long long i = 0;
        while (i < n && cs.word(static_cast<uint32_t>(at + i)) == pattern[static_cast<std::size_t>(i)]) ++i;
        if (i != n) continue;
        fmt::print("findmem {} {:04X}\n", cp.space, at);
        ++found;
    }
    fmt::print("findmem: {} match(es) for {} word(s)\n", found, pattern.size());
}

// `watch cs <address> [length]`: every store into the range is reported
// with the word before and after and the instruction that stored it, and
// the CSP runs on, as `watch` reports writes to main storage.
void MonitorCli::watchControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() < 3) { fmt::print("watch cs <addr> [len]\n"); return; }
    const int at = hexArgument(a[2], "watch address");
    const int len = a.size() > 3 ? hexArgument(a[3], "watch length") : 1;
    if (len < 1) throw MonitorError("watch length must be at least 1");
    requireInstalled((*cp.controlStore), at, len);
    (*cp.controlStore).addWatch(static_cast<uint16_t>(at), static_cast<uint16_t>(at + len - 1));
    const CspState* state = cp.state;
    const std::string space = cp.space;
    (*cp.core).onWatchStore = [state, space](uint16_t address, uint16_t before, uint16_t after, uint16_t by) {
        fmt::print("watch {} {:04X} <- {:04X} (was {:04X})  at {} {:04X}, level {}\n", space, address, after, before,
                   space, by, processors::microcode::CspTraceFile::levelChar(state->level));
    };
    fmt::print("watching {} {:04X}..{:04X} ({} control storage watchpoint(s))\n", cp.space, at, at + len - 1,
               (*cp.controlStore).watches().size());
}

// `break cs <address> [name]` and `break clear cs [address]`.
void MonitorCli::breakControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    const ControlStore& cs = (*cp.controlStore);
    if (equalsIgnoreCase(a[1], "clear")) {
        if (a.size() > 3) {
            const int at = controlStorageAddress(cp, a[3], "breakpoint address");
            fmt::print("{}\n", (*cp.core).clearBreakpoint(static_cast<uint16_t>(at))
                                   ? fmt::format("cleared breakpoint at {} {:04X}", cp.space, at)
                                   : fmt::format("no breakpoint at {} {:04X}", cp.space, at));
        } else {
            (*cp.core).clearBreakpoints();
            fmt::print("all control storage breakpoints cleared{}\n", cp.selector.empty() ? "" : " on " + cp.space);
        }
        return;
    }
    if (a.size() < 3) { fmt::print("break cs <hexaddr> [report] [name]\n"); return; }
    const int addr = controlStorageAddress(cp, a[2], "breakpoint address");
    if (addr >= static_cast<long long>(cs.installedWords())) {
        fmt::print("break: address must be in installed control storage (0000-{:04X})\n", cs.installedWords() - 1);
        return;
    }
    const bool report = takeReportWord(a, 3);
    std::string name;
    for (std::size_t i = report ? 4 : 3; i < a.size(); ++i) {
        if (!name.empty()) name += " ";
        name += a[i];
    }
    (*cp.core).setBreakpoint(static_cast<uint16_t>(addr), name, report);
    fmt::print("{} set at {} {:04X}{}\n", report ? "reporting breakpoint" : "breakpoint", cp.space, addr,
               name.empty() ? "" : " (" + name + ")");
}

// `savemain cs <file>`: the installed words, big-endian, as a ROS file is laid out.
void MonitorCli::saveControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() != 3) {
        fmt::print("usage: savemain cs <file>\n");
        return;
    }
    const ControlStore& cs = (*cp.controlStore);
    std::vector<char> bytes;
    bytes.reserve(static_cast<std::size_t>(cs.installedWords()) * 2);
    for (uint32_t w = 0; w < cs.installedWords(); ++w) {
        bytes.push_back(static_cast<char>(cs.word(w) >> 8));
        bytes.push_back(static_cast<char>(cs.word(w) & 0xFF));
    }
    std::ofstream out(a[2], std::ios::binary | std::ios::trunc);
    if (!out) throw MonitorError(fmt::format("savemain: cannot create \"{}\"", a[2]));
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    fmt::print("savemain: wrote {} word(s) of installed control storage to {}\n", cs.installedWords(), a[2]);
}

// `loadfile cs <path> <address>`: big-endian words.  It sets nothing else:
// the CSP has no IAR to point at them.
void MonitorCli::loadControlStorage(const processors::microcode::CspProcessorView& cp, const std::vector<std::string>& a)
{
    if (a.size() < 4) { fmt::print("loadfile cs <path> <hexaddr>\n"); return; }
    std::ifstream in(a[2], std::ios::binary);
    if (!in) throw storage::FileNotFoundError::forPath(a[2]);
    const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const int at = hexArgument(a[3], "load address");
    if (b.size() % 2 != 0)
        throw MonitorError(fmt::format("loadfile cs: {} holds {} bytes, not whole 16-bit words", a[2], b.size()));
    std::vector<uint16_t> words(b.size() / 2);
    for (std::size_t i = 0; i < words.size(); ++i)
        words[i] = static_cast<uint16_t>(b[2 * i] << 8 | b[2 * i + 1]);
    requireInstalled((*cp.controlStore), at, static_cast<long long>(words.size()));
    (*cp.controlStore).load(static_cast<uint16_t>(at), words);
    fmt::print("loaded {} words at {} {:04X}\n", words.size(), cp.space, at);
}

// `show csp` on the microcode CSP: the status line, then the running
// level's registers and conditions, each level's MAR and MAB, the LSRs,
// the interrupt requests and enables, and the error and control bytes.
void MonitorCli::showMicrocodeCsp(MicrocodeControlProcessor& mc, const processors::microcode::CspProcessorView& cp)
{
    if (cp.coupler == nullptr) {
        fmt::print("csp type microcode, machine model {}\n{}\n", m_.config.model, mc.statusText());
        for (processors::microcode::BusCoupler* c : mc.busCouplers())
            fmt::print("{}\n", MicrocodeControlProcessor::controllerStatusText(*c));
    } else {
        fmt::print("{}\n{}\n", MicrocodeControlProcessor::controllerStatusText(*cp.coupler), cp.coupler->statusText());
    }
    fmt::print("{}", snapshotview::cspRegisters(*cp.state, *cp.family));
    // The cards on the channel: their latches, requests and devices.
    const auto& cards = cp.channel->attachments();
    if (cards.empty()) fmt::print("channel: no attachments\n");
    for (const auto& card : cards)
        for (const std::string& line : card->describe()) fmt::print("channel: {}\n", line);
}

// `set csp <register> <hex>`: lsr00-lsr3F, mar (the running level's) and bar.
void MonitorCli::setCspRegister(const std::vector<std::string>& a)
{
    const processors::microcode::CspProcessorView cp = cspProcessor(a[1]);
    if (a.size() >= 3 && equalsIgnoreCase(a[2], "symbols")) { setCspSymbols(cp, a); return; }
    if (a.size() < 4) { fmt::print("set csp[:<address>] lsr<00-3F>|mar|bar <hex> | symbols <file>|off\n"); return; }
    const std::string reg = toLower(a[2]);
    CspState& s = *cp.state;
    auto& regs = cp.core->registers();
    if (reg == "bar") {
        s.bankAddress = hexArgument(a[3], "bar value", 1) != 0;
        fmt::print("{} bar = {}\n", toLower(a[1]), s.bankAddress ? 1 : 0);
        return;
    }
    int lsr = -1;
    if (reg == "mar") {
        lsr = regs.mar(s.level);
    } else if (reg.size() == 5 && reg.compare(0, 3, "lsr") == 0 && std::isxdigit(static_cast<unsigned char>(reg[3])) &&
               std::isxdigit(static_cast<unsigned char>(reg[4]))) {
        lsr = static_cast<int>(std::strtoul(reg.substr(3).c_str(), nullptr, 16));
    }
    if (lsr < 0 || lsr > 0x3F) { fmt::print("unknown CSP register; use lsr00-lsr3F, mar or bar\n"); return; }
    const auto v = static_cast<uint16_t>(hexArgument(a[3], reg + " value", 0xFFFF));
    regs.setLsr(static_cast<uint8_t>(lsr), v);
    s.lsrBadParity[static_cast<std::size_t>(lsr)] = 0;   // a write leaves good parity, as the core's do
    fmt::print("{} {} = {:04X}\n", toLower(a[1]), a[2], v);
}

namespace {

// The live machine behind the 5362 operator panel: the running MAR, the local
// storage registers, control storage, the address-compare breakpoint and one
// CSP step, reached through the very accessors `show csp`/`set csp`/`dump cs`/
// `poke cs`/`break cs`/`step` use, so the panel and those commands agree by
// construction.  (Function 7, Console Alter/Display, is a disk-loaded CSP
// utility and is not modelled here; the monitor's dump/poke/sector are that
// capability, section 20.)
class LivePanelAccess final : public processors::microcode::PanelAccess {
public:
    LivePanelAccess(machine::Machine& m, const processors::microcode::CspProcessorView& cp,
                    processors::microcode::PanelServiceProcessor& lights)
        : m_(m), cp_(cp), lights_(lights)
    {
    }

    uint16_t marValue() override { return cp_.core->registers().marValue(); }

    uint16_t readLsr(uint8_t index) override { return cp_.core->registers().lsr(index); }
    void writeLsr(uint8_t index, uint16_t value) override
    {
        cp_.core->registers().setLsr(index, value);
        cp_.state->lsrBadParity[index & 0x3F] = 0;  // a write leaves good parity, as `set csp` does
    }

    uint32_t controlStoreWords() const override { return static_cast<uint32_t>(cp_.controlStore->installedWords()); }
    uint16_t readControlStore(uint16_t addr) override { return cp_.controlStore->word(addr); }
    void writeControlStore(uint16_t addr, uint16_t value) override
    {
        cp_.controlStore->load(addr, std::vector<uint16_t>{value});
    }

    void setAddressCompare(uint16_t addr) override { cp_.core->setBreakpoint(addr, "address-compare"); }

    std::string cspStatusLine() override
    {
        return fmt::format("level {}  MAR {:04X}", static_cast<int>(cp_.state->level),
                           cp_.core->registers().marValue());
    }

    // At the monitor prompt the processors are halted between commands.
    bool cspStopped() const override { return true; }
    void stepCsp() override { cp_.core->step(); }

    bool programCheckLight() const override { return lights_.programCheckLight(); }
    bool systemInUseLight() const override { return lights_.systemInUseLight(); }
    bool consoleCheckLight() const override { return lights_.consoleCheckLight(); }
    bool powerOffRequested() const override { return lights_.powerOffRequested(); }

    std::string iplSourceText() const override { return m_.config.iplSourceName; }
    uint16_t iplOption() const override { return static_cast<uint16_t>(m_.config.iplOption); }

private:
    machine::Machine& m_;
    const processors::microcode::CspProcessorView& cp_;
    processors::microcode::PanelServiceProcessor& lights_;
};

}  // namespace

// `panel` drives the operator/customer-engineer control panel as the built-in
// debugger: mode selector, security key, hex entry and the Load/Start/Stop/
// Enter keys (docs/hardware-csp.md section 18.9).  It is the microcode CSP's
// panel; the native CSP has none.
namespace {

// `panel` with the panel card's own program running (section 18.10): the
// same words, done on the card's keys and switch.  Function, enter and clear
// are key sequences an operator would press; Load, Start and Enter are the
// Start Function key (it runs the selected function: display, alter and
// step in C and D, set the compare in E, IPL in 1-3); Display is the
// Display key, which flips C, D and E between the address and the value.
// The answer is what the panel shows afterwards.
void cardPanelCommand(MicrocodeControlProcessor& mc, processors::microcode::PanelCard& card,
                      const std::vector<std::string>& a)
{
    using processors::microcode::OperatorPanel;
    using processors::microcode::PanelCard;
    auto shown = [&card]() { return card.describe(); };
    if (a.size() < 2) {
        card.settle();
        fmt::print("{}\n", shown());
        return;
    }
    const std::string sub = toLower(a[1]);
    if (sub == "function") {
        if (a.size() < 3) throw MonitorError("panel function <1-E>");
        const auto v = static_cast<int>(hexArgument(a[2], "panel function", 0xF));
        if (!card.selectFunction(v))
            throw MonitorError(fmt::format("the panel did not reach function {:X}{}; it shows {}", v,
                                           card.serviceSwitch() ? "" : " (at Normal it keeps function 1: "
                                                                       "'panel key service' first)",
                                           shown()));
        fmt::print("{}\n", shown());
    } else if (sub == "key") {
        if (a.size() < 3) throw MonitorError("panel key normal|service|manual");
        const std::string k = toLower(a[2]);
        using K = OperatorPanel::Key;
        if (k == "normal") mc.operatorPanel().setKey(K::Normal);
        else if (k == "service") mc.operatorPanel().setKey(K::Service);
        else if (k == "manual") mc.operatorPanel().setKey(K::Manual);
        else throw MonitorError("panel key must be normal, service or manual");
        // The 5362's switch has two positions: Manual is Service there.
        card.setServiceSwitch(k != "normal");
        card.settle(50);
        fmt::print("panel: security switch {}\n{}\n", k == "normal" ? "Normal" : "Service", shown());
    } else if (sub == "enter") {
        std::string digits;
        for (std::size_t i = 2; i < a.size(); ++i) digits += a[i];
        if (digits.empty() || digits.size() > 8 ||
            digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            throw MonitorError("panel enter <hex>: up to four digits are keyed on the Input keys");
        if (digits.size() > 4) digits = digits.substr(digits.size() - 4);
        if (!card.keyDigits(static_cast<uint16_t>(std::stoul(digits, nullptr, 16))))
            throw MonitorError(fmt::format("the panel did not take {}; it shows {}", digits, shown()));
        fmt::print("{}\n", shown());
    } else if (sub == "clear") {
        if (!card.keyDigits(0)) throw MonitorError(fmt::format("the panel did not clear; it shows {}", shown()));
        fmt::print("{}\n", shown());
    } else if (sub == "press") {
        if (a.size() < 3) throw MonitorError("panel press load|start|stop|enter|display");
        const std::string k = toLower(a[2]);
        if (k == "load" || k == "start" || k == "enter") card.press(PanelCard::StartFunction);
        else if (k == "display") card.press(PanelCard::Display);
        else if (k == "stop")
            throw MonitorError("the 5362 panel has no Stop key: functions B-E stop the CSP, 9 starts it "
                               "(or use the monitor's `stop`)");
        else throw MonitorError("panel press must be load, start, stop, enter or display");
        fmt::print("{}\n", shown());
    } else {
        throw MonitorError(
            "panel [function <1-E>|key normal|service|manual|enter <hex>|clear|press load|start|stop|enter|display]");
    }
    // Kept in step, so the IPL path and `show` read the function the card shows.
    if (card.function() > 0) mc.operatorPanel().setFunction(static_cast<uint8_t>(card.function()));
}

}  // namespace

void MonitorCli::panelCommand(const std::vector<std::string>& a)
{
    MicrocodeControlProcessor* mc = microcodeCsp();
    if (mc == nullptr)
        throw MonitorError("the control panel belongs to the microcode CSP; this machine's CSP is " + m_.config.cspType);
    // Load in a run function (1 IPL, 2 Reload, 3 IPL diagnostic diskette):
    // the whole machine is reset in place -- CSP, MSP, attachments, with the
    // media left attached -- and IPLs with that function, as the panel's
    // Load does.  With the panel card its program then does the IPL; without
    // it the modelled panel gives the ROS the same senses.  `ipl` stays the
    // monitor's own reset.
    if (a.size() >= 3 && toLower(a[1]) == "press" && toLower(a[2]) == "load") {
        processors::microcode::PanelCard* card = mc->panelCard();
        const int fn = card != nullptr ? card->function() : mc->operatorPanel().function();
        if (fn >= 0x1 && fn <= 0x3) {
            processors::microcode::OperatorPanel& panel = mc->operatorPanel();
            if (card == nullptr && fn == 0x3 && panel.key() != processors::microcode::OperatorPanel::Key::Service)
                throw MonitorError("function 3 (IPL diagnostic diskette) needs the security key in Service");
            if (refuseWhileRunning("panel press load")) return;
            // Digits keyed on the modelled panel (after `panel function`,
            // which clears them) are the option the ROS reads (senses 5
            // and 9), as on the real panel's Input keys; with none keyed it
            // stays the machine's `ipl-option`.
            const bool keyed = card == nullptr && !panel.entry().empty();
            const uint32_t option = keyed ? static_cast<uint32_t>(std::stoul(panel.entry(), nullptr, 16)) : 0;
            panel.setFunction(static_cast<uint8_t>(fn));
            m_.reset();   // the card, if any, powers on again inside and IPLs with this function
            if (keyed) mc->panel().setIplOption(static_cast<uint16_t>(option & 0xFFFF));
            resetHostEventState();
            if (!m_.vtocsRead()) m_.readVtocs();
            fmt::print("panel: Load, function {:X} ({}): the machine is reset and IPLs in place{}\n", fn,
                       processors::microcode::OperatorPanel::functionName(static_cast<uint8_t>(fn)),
                       keyed ? fmt::format(", option {:04X}", option & 0xFFFF) : std::string());
            if (processors::microcode::PanelCard* again = mc->panelCard()) fmt::print("{}\n", again->describe());
            startExecution(&m_.controlProcessor(), "panel Load");
            return;
        }
    }
    if (processors::microcode::PanelCard* card = mc->panelCard()) {
        cardPanelCommand(*mc, *card, a);
        return;
    }

    processors::microcode::CspProcessorView cp = cspProcessor("csp");
    LivePanelAccess bus(m_, cp, mc->panel());
    processors::microcode::OperatorPanel& panel = mc->operatorPanel();

    if (a.size() < 2) {
        fmt::print("{}\n", panel.describe(bus));
        return;
    }

    const std::string sub = toLower(a[1]);
    if (sub == "function") {
        if (a.size() < 3) throw MonitorError("panel function <1-E>");
        const auto v = static_cast<uint8_t>(hexArgument(a[2], "panel function", 0xF));
        panel.setFunction(v);
        fmt::print("panel: function {:X} ({})\n", v, processors::microcode::OperatorPanel::functionName(v));
    } else if (sub == "key") {
        if (a.size() < 3) throw MonitorError("panel key normal|service|manual");
        const std::string k = toLower(a[2]);
        using K = processors::microcode::OperatorPanel::Key;
        if (k == "normal") panel.setKey(K::Normal);
        else if (k == "service") panel.setKey(K::Service);
        else if (k == "manual") panel.setKey(K::Manual);
        else throw MonitorError("panel key must be normal, service or manual");
        fmt::print("panel: security key {}\n", k);
    } else if (sub == "enter") {
        std::string digits;
        for (std::size_t i = 2; i < a.size(); ++i) digits += a[i];
        fmt::print("{}\n", panel.enterHex(digits));
    } else if (sub == "clear") {
        panel.clearEntry();
        fmt::print("panel: entry cleared\n");
    } else if (sub == "press") {
        if (a.size() < 3) throw MonitorError("panel press load|start|stop|enter");
        const std::string k = toLower(a[2]);
        using P = processors::microcode::OperatorPanel::Press;
        P press{};
        if (k == "load") press = P::Load;
        else if (k == "start") press = P::Start;
        else if (k == "stop") press = P::Stop;
        else if (k == "enter") press = P::Enter;
        else if (k == "display")
            throw MonitorError("panel press: Display is a key of the panel card program (2462239.bin); use enter");
        else throw MonitorError("panel press must be load, start, stop or enter");
        fmt::print("{}\n", panel.press(press, bus));
    } else {
        throw MonitorError(
            "panel [function <1-E>|key normal|service|manual|enter <hex>|clear|press load|start|stop|enter]");
    }
}

}  // namespace sim36::monitor
