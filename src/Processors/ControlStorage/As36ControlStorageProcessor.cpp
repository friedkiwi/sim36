#include "Processors/ControlStorage/As36ControlStorageProcessor.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include "Configuration/IplSourceTable.h"
#include "Devices/IoBlock.h"
#include "Devices/WorkStationIob.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/MapParameterList.h"
#include "Processors/ControlStorage/ProgramBlock.h"
#include "Processors/ControlStorage/SvcTable.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Storage/Ebcdic.h"

namespace sim36::processors::controlstorage {

namespace {

// Task block fields, decimal offsets.
constexpr int kTbPriority = 7;        // dispatching priority, the queue sort key
constexpr int kTbPriorityFloor = 20;  // priority may not be lowered past this
constexpr int kTbRequestBlock = 65;   // 3 bytes: guest address of the rb (0x41)

// Chain-field displacements the unit-block queueing is called with: the
// block's own queue link ends at +82, the shared queue-50 link at +77.
constexpr int kOwnQueueChainField = 82, kSharedQueueChainField = 77;
// The unit-block queue insert's constant flags byte: bit 0x40 is "system
// request"; Priority and Lifo are both clear, so the insert is FIFO.
constexpr uint8_t kUnitBlockQueueFlags = 0x40;

// The dispatch class as the reference prints its enum.
const char* svcClassName(DispatchClass c)
{
    switch (c) {
        case DispatchClass::Immediate: return "Immediate";
        case DispatchClass::Overlapped: return "Overlapped";
        case DispatchClass::Delayed: return "Delayed";
    }
    return "?";
}

}  // namespace

As36ControlStorageProcessor::As36ControlStorageProcessor(machine::MachineState& m,
                                                         const configuration::EmulatorConfig& cfg,
                                                         devices::DeviceSet& devices, storage::DiskBackend& disk,
                                                         monitor::Tracer& trace)
    : m_(m), cfg_(cfg), devices_(devices), disk_(disk), trace_(trace),
      // The system queue space.  0x2000..0xFFFF is the initial segment; the
      // native pool grows in 64 KB units up to its ceiling, and the machine's
      // wider backing keeps resident module frames above that ceiling.
      heap_(m, kSystemQueueSpace, kSystemQueueSpaceBytes, std::min(m.backingBytes(), kNativeSystemQueueHigh), trace),
      // Control storage, not guest storage: SVC 04's transfer control table
      // pointer lives here and nowhere else.
      directArea_(), aces_(m, heap_, trace), transients_(*this, trace),
      // The control processor constructs the processor it owns.
      msp_(std::make_unique<MainStorageProcessor>(m, *this, trace))
{
    // The communications lines' services: system queue space for their read
    // blocks, the comm read-completion post for inbound traffic, the
    // completion of a request a line retained, and the native SSP call a line
    // open makes (the #CARW request runs #CARW).
    // Device buffer translation: a translated device buffer is resolved through the
    // request block that issued the call, while that call is in progress.
    m_.deviceBufferResolver = [this](int field, int length, bool forWrite, std::vector<std::pair<int, int>>& extents) {
        if (deviceBufferRequestBlock_ == 0) return m_.guest24Extents(field, length, forWrite, extents);
        std::string why;
        if (resolveDeviceBuffer(deviceBufferRequestBlock_, field, length, extents, why)) return true;
        deviceBufferRefusal_ = why;
        trace_.csp("device buffer translation: buffer {:06X}+{} from request block {:06X}: {}", field, length, deviceBufferRequestBlock_, why);
        return false;
    };
    devices::CommLineHost host;
    host.assignSystemStorage = [this](int bytes) { return heap_.allocate(bytes, "communications read block"); };
    // The line model frees with the length it asked for, but the assign
    // carved out GuestHeap::roundedSize of it (a 19-byte #CARW request block
    // takes 32 bytes, a 620-byte read block 768).  The free has to give back
    // that whole carve, as the A/36 host does for a #CARW request; freeing the
    // raw length left an odd-sized element on a free list and a stranded tail,
    // which later handed overlapping storage to two owners.
    host.freeSystemStorage = [this](int at, int bytes) {
        heap_.free(at, GuestHeap::roundedSize(bytes), "communications read block");
    };
    host.postToTask = [this](int taskId, int iob) { return postCommReadBlock(taskId, iob); };
    host.completeRetained = [this](int iob) {
        return postRetainedWorkStationCompletion(iob, nullptr, "communications line completion");
    };
    host.callSsp = [this](const std::string& program, int parameterBlock, uint64_t token) {
        int cf = 0;
        return postNativeSspCall(program, parameterBlock, "communications line open", cf, token);
    };
    host.workAreaPage = [this](int block, int page, int& real) {
        const std::vector<int>* pages = workSpaceResidentPages(block, "SVC 44", page, 1);
        if (pages == nullptr) return false;
        real = (*pages)[static_cast<std::size_t>(page)];
        return real != 0;
    };
    devices_.comm.setHost(std::move(host));
    devices_.setWorkSpaceFree([this](int block, int area, int length, const char* call) {
        freeWorkSpaceArea(block, area, length, call);
    });
}

As36ControlStorageProcessor::~As36ControlStorageProcessor()
{
    devices_.setWorkSpaceFree(nullptr);
    m_.deviceBufferResolver = nullptr;
}

// Record a refusal reason, trace it, and return false, so a refusing step
// reads as one statement.  Refusals nest, and the inner reason is the one
// that matters, so an outer step prepends itself rather than overwriting.
bool As36ControlStorageProcessor::refuseText(const std::string& reason)
{
    trace_.csp("{}", reason);
    lastRefusal_ = lastRefusal_.empty() ? reason : reason + "\n    caused by: " + lastRefusal_;
    return false;
}

// ---- stage A ----------------------------------------------------------------

// Vacuous by construction: there is no control storage to load microcode
// into and no microcode to load.  Kept explicit so a microcode
// implementation has somewhere to put its equivalent.
void As36ControlStorageProcessor::bringUpControlProcessor()
{
    systemPowerOffRequested_ = false;
    heap_.reset();
    // The ACEs live in the pool the line above just rebuilt.
    aces_.reset();
    systemMeasurementEnabled_ = false;
    pendingDeviceAces_.clear();
    deferredWsInput_.clear();
    nativeTransferContinuations_.clear();
    currentTransientProgramBlock_ = 0;
    displacedTransientImages_.clear();
    devices_.resetPendingIo();
    trace_.csp("control processor bring-up: native, no microcode to load");

    // The panel's IPL-source switch is latched into control storage at
    // power-on, before the main storage IPL reads it.  This is stage A
    // because on a real machine it is the control processor that owns both
    // the panel and the direct areas; phase 1 reads word 1074 as its fourth
    // instruction and could not if a later stage set it.
    int src = cfg_.iplSource();
    directArea_.write(DirectArea::kIplSource, src);
    trace_.csp("panel: IPL source '{}', IPL type '{}' -> direct area word {} = {:04X} - {}", cfg_.iplSourceName,
               cfg_.iplType, DirectArea::kIplSource, src,
               configuration::IplSourceTable::describe(cfg_.iplSourceName, src));

    // Word 1124 is the other direct area word a module reads before anything
    // writes it: IPL phase 2 hands it to SVC 33 as the task work area's
    // region size.  Same stage and same reason as the IPL source.
    directArea_.write(DirectArea::kTaskWorkAreaSize, cfg_.taskWorkAreaSectors);
    trace_.csp("machine: task work area {} sector(s) -> direct area word {} (SA21-9436 TWAL's default is 60; "
               "which machine property supplies it is emulator policy)",
               cfg_.taskWorkAreaSectors, DirectArea::kTaskWorkAreaSize);
}

// ---- stage B: the main storage IPL ---------------------------------------------

// The architected half: build guest low storage, load phase 1, build the
// task block, post it, and leave the MSP running.  The MSP is handed an
// UNTRANSLATED machine on purpose: phase 1 runs in real storage and
// transfers to itself to run translated, so the ATRs are not populated
// here.
void As36ControlStorageProcessor::iplMainProcessor()
{
    wsPresentByTask_.clear();
    transferredWorkStationTub_ = 0;
    transferredAutoSignOn_ = false;
    transferredWorkStations_.clear();
    pendingTransferredWorkStationTub_ = 0;
    pendingTransferAutoSignOn_ = false;
    lastM36WorkStationTransferPostedGuestWork_ = false;
    GuestLowStorage::HostInfo host;
    host.present = cfg_.machineModel().hostedM36;
    host.model = cfg_.hostModel;
    host.processorFeature = cfg_.hostProcessorFeature;
    host.processorModel = cfg_.hostProcessorModel;
    std::string error;
    if (!GuestLowStorage::build(m_, trace_, static_cast<int>(std::min<long long>(disk_.sectorCount(), 0x7FFFFFFF)),
                                host, cfg_.systemCustomize1(), cfg_.installedStorageKb(), error)) {
        // A volume too large for the 24-bit disk-end field is a configuration
        // fault; the low storage written so far stands, as it does on the
        // reference, and the IPL stops here with the reason.
        lastRefusal_ = error;
        trace_.line("csp", "{}", error);
        return;
    }
    buildFromUnitDefinitionTable();
    prepareMicrocodeArea();
    // The IPL's order is the disk-end setup, the UDT read, the host
    // processor information, then this, which asks for the terminal block
    // only.
    buildSystemUnitBlock(true);
    // Only after the bootstrap unit block is published does the IPL walk the
    // work-station list and activate the displays acquired at IPL: a physical
    // report-in that is already pending may then enter the controller's
    // lookup, which starts at the block just created.
    devices_.activateIplWorkStations();
    loadPhase1();
    postInitialTask();

    // The main storage IPL is complete and the MSP is running, so the M36's
    // reference code is the running value 0000, which is what a healthy
    // machine reports.
    m_.postM36Src(0x0000, "main storage IPL complete, MSP running");
}

// Which fixed-disk and diskette records the generated table carries
// (GuestLowStorage::DiskRecords): a 5362 whose fixed disk is its 30 MB or
// 60 MB drive and a 5364 whose fixed disk is its Solar II drive get that
// machine's own records; every other machine and size keeps the
// Advanced/36's.  The 60 MB records follow the SSP release the machine is
// installing or running: on a diskette IPL, the release the IPL diskette
// names; on a disk IPL, the release the table SIM/36 wrote at the previous IPL
// already records.  With neither, as on the first IPL of a blank disk from the
// disk, the R2-R4 records: the releases SIM/36 installs on a 5362 are R2 and
// R4.
GuestLowStorage::DiskRecords As36ControlStorageProcessor::unitDefinitionDiskRecords(const std::vector<uint8_t>& onVolume)
{
    using DiskRecords = GuestLowStorage::DiskRecords;
    const std::string model = cfg_.machineModel().name;
    if (model == "5364") {
        if (GuestLowStorage::isSolarDisk(disk_.sectorCount())) {
            trace_.csp("UDT: a 5364 with a {}-sector fixed disk, its Solar II drive -> the disk record with its "
                       "geometry and the 5.25-inch diskette record",
                       disk_.sectorCount());
            return DiskRecords::SolarII;
        }
        trace_.csp("UDT: a 5364 with a {}-sector fixed disk keeps the Advanced/36 records: only the Solar II "
                   "drive's ({} sectors) are known",
                   disk_.sectorCount(), GuestLowStorage::kSolarSectors);
        return DiskRecords::Advanced36;
    }
    if (model != "5362") return DiskRecords::Advanced36;
    if (GuestLowStorage::isThirtyMegabyteDisk(disk_.sectorCount())) {
        trace_.csp("UDT: 30 MB 5362 -> the configured 30 MB drive and 8-inch diskette records");
        return DiskRecords::ThirtyMegabyte;
    }
    if (!GuestLowStorage::isSixtyMegabyteDisk(disk_.sectorCount())) {
        trace_.csp("UDT: a 5362 with a {}-sector fixed disk keeps the Advanced/36 records: only the 30 MB and 60 MB "
                   "drives ({} and {} sectors) have their own",
                   disk_.sectorCount(), GuestLowStorage::kThirtyMegabyteSectors,
                   GuestLowStorage::kSixtyMegabyteSectors);
        return DiskRecords::Advanced36;
    }
    const char* r2to4 = "R2-R4";
    const char* r5 = "R5/5.1";
    if (cfg_.loadsFromDiskette() && devices_.media().diskette.hasMedium()) {
        const std::string& owner = devices_.media().diskette.medium()->geometry().ownerId();
        if (const auto family = GuestLowStorage::releaseFamilyForIplDisketteOwner(owner)) {
            const bool isR5 = *family == GuestLowStorage::ReleaseFamily::R5;
            trace_.csp("UDT: 60 MB 5362, IPL diskette owner {} -> the {} disk records", owner, isR5 ? r5 : r2to4);
            return isR5 ? DiskRecords::SixtyMegabyteR5 : DiskRecords::SixtyMegabyteR2toR4;
        }
    }
    const std::optional<DiskRecords> previous =
        GuestLowStorage::emulatorDiskRecords(onVolume.data(), static_cast<int>(onVolume.size()));
    if (previous && GuestLowStorage::isSixtyMegabyte(*previous)) {
        trace_.csp("UDT: 60 MB 5362, the {} disk records the volume's table already carries",
                   *previous == DiskRecords::SixtyMegabyteR5 ? r5 : r2to4);
        return *previous;
    }
    trace_.csp("UDT: 60 MB 5362, no IPL diskette or earlier table names the release -> the {} disk records", r2to4);
    return DiskRecords::SixtyMegabyteR2toR4;
}

// The unit definition table, walked as the IPL walks it: the device walk,
// then the IPL parameter byte, which is read out of the SAME record (the
// system entry's byte 3) by the IPL's prologue.
void As36ControlStorageProcessor::buildFromUnitDefinitionTable()
{
    std::vector<uint8_t> rec(static_cast<std::size_t>(kUdtSectors) * storage::DiskBackend::kSectorBytes);
    for (int i = 0; i < kUdtSectors; i++)
        diskRead(kUdtSector + i, rec.data() + static_cast<std::ptrdiff_t>(i) * storage::DiskBackend::kSectorBytes, "UDT");

    std::vector<int> configuredLines;
    for (const configuration::CommLineConfig& line : cfg_.commLines) configuredLines.push_back(line.line);
    diskRecords_ = unitDefinitionDiskRecords(rec);
    // The 5364's system entry describes its standard storage on every 5364,
    // whatever its disk (GuestLowStorage::synthesizeUnitDefinitionTable).
    const int storageKb =
        std::string(cfg_.machineModel().name) == "5364" ? GuestLowStorage::kStandardStorageKb5364 : 0;
    const std::vector<uint8_t> generated = GuestLowStorage::synthesizeUnitDefinitionTable(
        cfg_.systemCustomize1(), configuredLines, diskRecords_, storageKb);
    // Recognize a table previously generated by SIM/36 even when its old
    // system identity byte differs, and refresh it with the configured
    // model's: like the Advanced/36's own power-on, the table describes the
    // machine it is running on, so `set machine model` takes effect on a
    // volume SIM/36 generated.  A table written by IBM's own power-on or
    // customize procedure is never touched.
    // The communications lines are configuration too, so a table that
    // differs from ours only in its line records is still ours: it is
    // regenerated with the lines configured now, as power-on regenerates it.
    const bool emulatorTable =
        GuestLowStorage::isEmulatorUnitDefinitionTable(rec.data(), static_cast<int>(rec.size()));

    // The Advanced/36 power-on writes the generated table both to the IPL
    // UDT area and to its protected-area mirror before the emulated IPL reads it.
    // CNFIGSSP consults the on-disk hardware description later, so
    // populating low storage alone cannot make configuration validation
    // work.  Overlay attachments retain these writes in their overlay; a
    // genuinely read-only attachment still gets the table for this IPL but
    // cannot, by definition, apply a master-record update.
    auto persist = [this, &rec]() {
        int written = 0;
        for (int base : {kUdtSector, kUdtMirrorSector}) {
            if (base + kUdtPersistedSectors > disk_.sectorCount()) continue;
            for (int i = 0; i < kUdtPersistedSectors; i++) {
                const uint8_t* sector = rec.data() + static_cast<std::ptrdiff_t>(i) * storage::DiskBackend::kSectorBytes;
                if (disk_.writeSector(base + i, sector)) written++;
            }
        }
        return written;
    };

    if (rec[GuestLowStorage::kUdtDeviceId] != GuestLowStorage::kUdtSystemEntry || emulatorTable) {
        uint8_t oldId = rec[GuestLowStorage::kUdtDeviceId];
        uint8_t oldPersonality = rec[11];
        rec = generated;
        int written = persist();
        trace_.csp("UDT: sector {} began with device id {:02X}, personality {:02X}; power-on {} the emulator "
                   "hardware table with personality {:02X} and persisted {}/{} sectors at {} and its mirror {}{}",
                   kUdtSector, oldId, oldPersonality, emulatorTable ? "refreshed" : "synthesized",
                   rec[11], written, 2 * kUdtPersistedSectors, kUdtSector, kUdtMirrorSector,
                   written == 0 ? " (attachment is read-only)" : "");
    } else {
        // A table this emulator did not write is the volume's own hardware
        // description and is otherwise walked as it stands.  The machine's
        // lines are the one part of it this machine defines (line 1 unless
        // configured otherwise, possibly none), so they replace the table's
        // communications records, as power-on would rebuild them from the
        // machine's lines; every other record is kept.
        std::vector<int> declared = GuestLowStorage::commLinesDeclared(rec);
        std::sort(declared.begin(), declared.end());
        if (declared != configuredLines) {
            std::vector<uint8_t> replaced = GuestLowStorage::replaceCommLines(rec, configuredLines);
            if (replaced.empty()) {
                trace_.csp("UDT: the volume's own table declares communications line(s) [{}]; the configured line(s) "
                           "[{}] do not fit its {} persisted bytes, so the table is kept as it stands",
                           fmt::join(declared, " "), fmt::join(configuredLines, " "),
                           kUdtPersistedSectors * storage::DiskBackend::kSectorBytes);
            } else {
                rec = replaced;
                int written = persist();
                trace_.csp("UDT: the volume's own table declared communications line(s) [{}]; its line records were "
                           "replaced by the configured line(s) [{}], every other record kept, and persisted {}/{} "
                           "sectors at {} and its mirror {}{}",
                           fmt::join(declared, " "), fmt::join(configuredLines, " "), written,
                           2 * kUdtPersistedSectors, kUdtSector, kUdtMirrorSector,
                           written == 0 ? " (attachment is read-only)" : "");
            }
        }
    }

    GuestLowStorage::walkUnitDefinitionTable(m_, trace_, rec.data(), static_cast<int>(rec.size()),
                                             cfg_.machineModel().hostedM36);

    // 0x08B1 and 0x08B2 are the two bits phase 1 branches on at 0x113D,
    // 0x145B and 0x1BD6.  The IPL sets them behind two gates: bit 0x01 of
    // the IPL parameter byte SET performs the writes, and 0x08B1 additionally
    // waits for the machine's first-ever IPL.
    //
    // The volume's byte is NOT the input.  The IPL prologue takes byte 3 of
    // the system entry, forces it to 0xFF and writes the entry back, and the
    // UDT is regenerated from the machine's configuration at every machine
    // start, so the byte on the image is the previous run's output.  The
    // request comes from the configuration, which is the panel this emulator
    // gives the operator.
    constexpr int kUdtIplParameter = 3;   // byte 3 of the system entry
    constexpr uint8_t kB2ParameterBit = 0x08, kB1FirstIplBit = 0x01;

    if (cfg_.iplRequestsReload()) {
        m_.writeByte(0x8B2, static_cast<uint8_t>(m_.readByte(0x8B2) | kB2ParameterBit));
        trace_.csp("UDT: IPL source '{}' -> IPL parameter byte bit 01 SET -> a reload is requested -> 08B2 |= {:02X} "
                   "(the IPL)",
                   cfg_.iplSourceName, kB2ParameterBit);
    } else {
        trace_.csp("UDT: IPL source '{}' -> IPL parameter byte bit 01 CLEAR -> no reload requested, the IPL skips the "
                   "08B1/08B2 writes",
                   cfg_.iplSourceName);
    }

    trace_.csp("UDT: system entry byte {} on the volume = {:02X} - NOT read as an input: the IPL stamps it 0xFF every IPL "
               "and the power-on regenerates the UDT before the emulated IPL, so it is last run's output",
               kUdtIplParameter, rec[kUdtIplParameter]);

    // The first-IPL counter lives in the persistent machine object and has
    // no representation on the volume, so this models an already-installed
    // machine and leaves the bit clear.
    trace_.csp("UDT: 08B1 bit {:02X} left clear - it needs the IPL count to be 1, a persistent counter with nothing on the "
               "volume to derive it from",
               kB1FirstIplBit);
}

// ---- the control storage microcode area ---------------------------------------

bool As36ControlStorageProcessor::microcodeIdentity() const
{
    return m_.readByte(kSystemIdentity) != kAdvanced36Identity;
}

std::optional<std::vector<MicrocodeEntry>> As36ControlStorageProcessor::readMicrocodeDirectory(const std::string& what)
{
    std::vector<uint8_t> bytes(MicrocodeDirectory::kBytes, 0);
    const int first = MicrocodeDirectory::kFirstSector - 1;
    if (disk_.sectorCount() < first + MicrocodeDirectory::kSectors) return std::nullopt;
    trace_.diskIo("csp read  sectors {}..{} for {}", first, first + MicrocodeDirectory::kSectors - 1, what);
    for (int i = 0; i < MicrocodeDirectory::kSectors; i++)
        disk_.readSector(first + i, bytes.data() + static_cast<std::ptrdiff_t>(i) * MicrocodeDirectory::kSectorBytes);
    return MicrocodeDirectory::parse(bytes);
}

// What a System/36 system unit's control storage IPL leaves for SSP, and
// nothing on an Advanced/36, whose host code has no microcode directory.
//
// 1. The load-module directory.  A machine had one before SSP was ever
//    generated on it, and SSP's generation searches it for 8080 with no end
//    bound.  On a volume whose directory sectors are blank, power-on writes
//    the baseline (8080, C104, FEFE); a volume that holds a directory, or
//    any other data there, is left as it is.
// 2. The attachment map at main storage 0E00: FF at the selector of each
//    attachment the machine has, which SSP's microcode link tests
//    (R4 MSPID +43E5..43FC: a module is linked only when 0E00[selector] is
//    FF).  `$IPL` (8086), the control storage IPL bootstrap, stores FF at
//    0E00 + b for each non-zero byte b of a count-prefixed list (CS
//    11E5..11F2, base from its address list at CS 1041), but what fills
//    that list (a record copied from CS 7C00, CS 11D2..11DA) is not
//    decoded.  The selectors are therefore the model's (ModelTable.cpp):
//    those with which every reference in that model's microcode diskettes
//    resolves, confirmed by generating each release.  The identity byte is
//    added because it is the selector of the identity's own modules.
//    docs/microcode.md records what is decoded and what is not.
// 3. The transient words of direct area 2.  SSP puts word 640 + n for
//    every transient 00nn it copies; control storage does not survive a
//    power-off, so the IPL sets them again from the directory, as the words
//    SSP put.
void As36ControlStorageProcessor::prepareMicrocodeArea()
{
    if (!microcodeIdentity()) return;
    const uint8_t identity = m_.readByte(kSystemIdentity);

    const std::optional<std::vector<MicrocodeEntry>> directory = ensureMicrocodeDirectory(identity);

    std::vector<uint8_t> selectors = cfg_.machineModel().microcodeSelectors;
    if (std::find(selectors.begin(), selectors.end(), identity) == selectors.end()) selectors.push_back(identity);
    // A real control storage IPL marks every selector of every UDT record.
    // The 5362's disk record names its disk support's unit control blocks and
    // the shared disk logging besides the disk support itself, so SSP links
    // them onto the disk only when the map marks them, as a microcode that
    // IPLs from the disk needs.  The model's 42 is the disk support for a
    // 30 MB drive; a machine with a 60 MB drive has no such drive and marks
    // its record's 43 instead.
    if (GuestLowStorage::isSixtyMegabyte(diskRecords_))
        selectors.erase(std::remove(selectors.begin(), selectors.end(), uint8_t{0x42}), selectors.end());
    for (uint8_t s : GuestLowStorage::diskRecordSelectors(diskRecords_))
        if (std::find(selectors.begin(), selectors.end(), s) == selectors.end()) selectors.push_back(s);
    for (uint8_t s : selectors) m_.writeByte(kAttachmentMap + s, 0xFF);
    trace_.csp("microcode: attachment map {:04X}: FF at selector(s) [{:02X}] (model {}, identity {:02X})",
               kAttachmentMap, fmt::join(selectors, " "), cfg_.machineModel().name, identity);

    if (!directory) return;
    const auto words = MicrocodeDirectory::transientWords(*directory);
    for (const auto& [word, value] : words) directArea_.write(word, value);
    if (!words.empty())
        trace_.csp("microcode: direct area words {}..{}: {} transient word(s) set from the directory",
                   MicrocodeDirectory::kTransientWordBase, MicrocodeDirectory::kTransientWordLast, words.size());
}

// The volume's load-module directory; on a volume whose directory sectors
// are blank, the baseline, written there first.
std::optional<std::vector<MicrocodeEntry>> As36ControlStorageProcessor::ensureMicrocodeDirectory(uint8_t identity)
{
    const int first = MicrocodeDirectory::kFirstSector - 1;
    if (disk_.sectorCount() < first + MicrocodeDirectory::kSectors) return std::nullopt;
    std::optional<std::vector<MicrocodeEntry>> directory = readMicrocodeDirectory("microcode directory");
    if (directory) {
        trace_.csp("microcode: identity {:02X}; load-module directory at sector {} has {} entries", identity,
                   MicrocodeDirectory::kFirstSector, directory->size());
        return directory;
    }

    std::vector<uint8_t> bytes(MicrocodeDirectory::kBytes, 0);
    for (int i = 0; i < MicrocodeDirectory::kSectors; i++)
        disk_.readSector(first + i, bytes.data() + static_cast<std::ptrdiff_t>(i) * MicrocodeDirectory::kSectorBytes);
    if (!MicrocodeDirectory::blank(bytes)) {
        trace_.csp("microcode: identity {:02X}; sectors {}..{} hold data that is not a load-module directory, so "
                   "none is written and the loader keeps the constant answers",
                   identity, MicrocodeDirectory::kFirstSector,
                   MicrocodeDirectory::kFirstSector + MicrocodeDirectory::kSectors - 1);
        return std::nullopt;
    }

    const std::vector<uint8_t> baseline = MicrocodeDirectory::baseline();
    int written = 0;
    for (int i = 0; i < MicrocodeDirectory::kSectors; i++) {
        const uint8_t* sector = baseline.data() + static_cast<std::ptrdiff_t>(i) * MicrocodeDirectory::kSectorBytes;
        if (disk_.writeSector(first + i, sector)) written++;
    }
    trace_.csp("microcode: identity {:02X} and no load-module directory at sector {} -> wrote the baseline "
               "(8080 image base {}, C104 sector {} length {}, FEFE limit {} control record {}) over {}/{} "
               "sectors{}; SSP generation writes the modules and the rest",
               identity, MicrocodeDirectory::kFirstSector, MicrocodeDirectory::kBaselineImageBase,
               MicrocodeDirectory::kBaselineUdtSector, MicrocodeDirectory::kBaselineUdtLength,
               MicrocodeDirectory::kBaselineLimit, MicrocodeDirectory::kBaselineControlRecord, written,
               MicrocodeDirectory::kSectors, written == 0 ? " (attachment is read-only)" : "");
    return MicrocodeDirectory::parse(baseline);
}

// The system console and printer unit blocks, built by the CONTROL PROCESSOR
// at IPL.  A block is assigned out of the system queue space, zeroed, eleven
// fields are filled, its guest address is published in the system
// communications area and it is queued.  The block is zero before any field
// is set, so the fields below are its complete initial state.
void As36ControlStorageProcessor::buildSystemUnitBlock(bool terminal)
{
    int bytes = GuestLowStorage::kSystemUnitBlockBytes;

    int block = heap_.allocate(bytes);
    if (block == 0) {
        trace_.csp("unit block: the system queue space could not supply {} bytes; the {} unit block is NOT built and "
                   "guest {:04X} stays zero",
                   bytes, terminal ? "console terminal" : "printer",
                   terminal ? GuestLowStorage::kSystemConsoleUnitBlockPointer
                            : GuestLowStorage::kSystemPrinterUnitBlockPointer);
        return;
    }

    for (int i = 0; i < bytes; i++) m_.writeByte(block + i, 0);

    // Set before the arms diverge.  Arguments 2 and 3 are zero, so +10 and
    // +12 are written with zero: written, not merely left.  +0x0A takes the
    // block size OR-ed in, which leaves the console block with the display
    // class 0xC0 before any guest code runs.
    m_.writeByte(block + 12, 0);
    m_.writeByte(block + 39, static_cast<uint8_t>(bytes));
    m_.writeByte(block + 10, static_cast<uint8_t>(m_.readByte(block + 10) | bytes));
    m_.writeByte(block + 6, 0x40);
    m_.writeHalf(block + 34, 0x1000);
    m_.writeByte(block + 36, 0xE2);

    if (terminal) {
        m_.writeHalf(block + 40, 0x000B);
        m_.writeByte(block + 7, 0x28);
        m_.writeByte(block + 5, 0x80);
        m_.writeByte(block + 117, 0xA0);
        m_.writeHalf(block + 0, 0xE3E4);   // "TU"
    } else {
        // The printer arm sets neither +5 nor +117.
        m_.writeHalf(block + 40, 0x0009);
        m_.writeByte(block + 69, 0x42);
        m_.writeByte(block + 7, 0x08);
        m_.writeHalf(block + 0, 0xD7E4);   // "PU"
    }

    int pointer = terminal ? GuestLowStorage::kSystemConsoleUnitBlockPointer
                           : GuestLowStorage::kSystemPrinterUnitBlockPointer;
    m_.writeAddr24(pointer, block);

    trace_.csp("unit block: {} block of {} bytes at guest {:06X}, eyecatcher {}, published at guest {:04X}",
               terminal ? "console terminal \"TU\"" : "printer \"PU\"", bytes, block, terminal ? "E3E4" : "D7E4",
               pointer);

    // Queue it, twice: the block carries two chain links, one for its own
    // header (49 terminal, 51 printer) and one for the shared header 50.
    int ownQueue = terminal ? GuestLowStorage::kConsoleUnitBlockQueue : GuestLowStorage::kPrinterUnitBlockQueue;
    queueOperation(GuestLowStorage::queueHeader(ownQueue), block, kOwnQueueChainField, kUnitBlockQueueFlags);
    queueOperation(GuestLowStorage::queueHeader(GuestLowStorage::kSharedUnitBlockQueue), block,
                   kSharedQueueChainField, kUnitBlockQueueFlags);
    trace_.csp("unit block: queued onto headers {} (chain field +{}) and {} (chain field +{}); flags 40, FIFO because "
               "Priority and Lifo are clear",
               ownQueue, kOwnQueueChainField, GuestLowStorage::kSharedUnitBlockQueue, kSharedQueueChainField);
}

void As36ControlStorageProcessor::loadPhase1()
{
    int bytes = kPhase1Sectors * storage::DiskBackend::kSectorBytes;
    std::vector<uint8_t> buf(static_cast<std::size_t>(bytes));
    if (cfg_.loadsFromDiskette()) {
        loadPhase1FromDiskette(buf.data(), bytes);
        m_.write(kPhase1LoadAddress, buf.data(), bytes);
        return;
    }
    if (cfg_.loadsFromTape()) {
        loadPhase1FromTape(buf.data(), bytes);
        m_.write(kPhase1LoadAddress, buf.data(), bytes);
        return;
    }
    for (int i = 0; i < kPhase1Sectors; i++)
        diskRead(kPhase1Sector + i, buf.data() + static_cast<std::ptrdiff_t>(i) * storage::DiskBackend::kSectorBytes,
                 "phase 1");
    trace_.csp("phase 1: {} sectors from {} ({} bytes) to guest {:04X}", kPhase1Sectors, kPhase1Sector, bytes,
               kPhase1LoadAddress);
    m_.write(kPhase1LoadAddress, buf.data(), bytes);
}

// Stage B when the panel's IPL source is DISKETTE: the control processor
// reads the diskette-resident phase 1, the first 4 KB of the #IPLBOOT data
// set, instead of the disk boot record.  The two are the same thing for two
// different devices: #IPLBOOT is [phase 1, 4 KB][the reload members], which
// is why the disk phase 1 starts its sequential-sector read at sector 5.
// Every failure here is an operator error at power-on rather than a
// machine state (an empty drive, a non-IPL volume), so each one says which,
// the way a bad `volume =` does: a host-layer error the monitor reports.
void As36ControlStorageProcessor::loadPhase1FromDiskette(uint8_t* buf, int bytes)
{
    auto& drive = devices_.media().diskette;
    if (!drive.hasMedium())
        throw std::runtime_error("ipl_source = diskette, but the diskette drive is empty: the control processor has "
                                 "nowhere to read phase 1 from. Insert a volume carrying " +
                                 std::string(kIplDataSet));

    storage::DisketteBackend* medium = drive.medium();
    storage::DisketteBackend::DataSet ds;
    if (!medium->findDataSet(kIplDataSet, ds))
        throw std::runtime_error(fmt::format(
            "ipl_source = diskette, but {} carries no {} data set, so it is not an IPL volume (volume {}, owner {}). "
            "Base-SSP volume 01 carries one; a program-product volume does not",
            medium->path(), kIplDataSet, medium->geometry().volumeId(), medium->geometry().ownerId()));

    if (ds.recordBytes <= 0 || bytes % ds.recordBytes != 0)
        throw std::runtime_error(fmt::format("{} on {} is recorded {} bytes per record, which does not divide the {}-byte "
                                             "phase 1",
                                             kIplDataSet, medium->path(), ds.recordBytes, bytes));

    int records = bytes / ds.recordBytes;
    int c = ds.cylinder, h = ds.head, r = ds.record;
    for (int i = 0; i < records; i++) {
        if (!medium->geometry().isValid(c, h, r))
            throw std::runtime_error(fmt::format("{} record {} of {} is at C/H/R {}/{}/{}, which is not on {}",
                                                 kIplDataSet, i + 1, records, c, h, r, medium->path()));
        std::vector<uint8_t> rec;
        if (!medium->readRecord(c, h, r, rec) || static_cast<int>(rec.size()) < ds.recordBytes)
            throw std::runtime_error(fmt::format("{} claims {}-byte records but C/H/R {}/{}/{} is recorded {}",
                                                 kIplDataSet, ds.recordBytes, c, h, r, rec.size()));
        std::copy(rec.begin(), rec.begin() + ds.recordBytes, buf + static_cast<std::ptrdiff_t>(i) * ds.recordBytes);
        if (i + 1 < records && !medium->next(c, h, r))
            throw std::runtime_error(fmt::format("{} runs past the end of {} after {} record(s)", kIplDataSet,
                                                 medium->path(), i + 1));
    }

    trace_.csp("phase 1: {} record(s) of {} B from {} at C/H/R {}/{}/{} (volume {}, extent {:02}{}{:02}..{:02}{}{:02}), {} "
               "bytes to guest {:04X} - MSPID, the diskette-resident phase 1",
               records, ds.recordBytes, kIplDataSet, ds.cylinder, ds.head, ds.record,
               medium->geometry().volumeId(), ds.cylinder, ds.head, ds.record, ds.endCylinder, ds.endHead, ds.endRecord,
               bytes, kPhase1LoadAddress);
}

// Stage B for a tape load follows the same contract as diskette load: find
// the labeled #IPLBOOT data set and copy its first 4 KB into real storage.
// Phase 1 then owns the device and performs the reload through SVC 46.  The
// control processor therefore rewinds after peeking, just as a physical load
// leaves the cartridge at load point for the program it starts.
void As36ControlStorageProcessor::loadPhase1FromTape(uint8_t* buf, int bytes)
{
    storage::ITapeBackend* tape = devices_.media().tape.medium();
    if (tape == nullptr || !tape->loaded())
        throw std::runtime_error("ipl_source = tape, but the tape drive is empty or unloaded: the control processor "
                                 "has nowhere to read phase 1 from. Mount a volume carrying " +
                                 std::string(kIplDataSet));

    tape->rewind();
    struct RewindOnExit {
        storage::ITapeBackend* tape;
        explicit RewindOnExit(storage::ITapeBackend* t) : tape(t) {}
        RewindOnExit(const RewindOnExit&) = delete;
        RewindOnExit& operator=(const RewindOnExit&) = delete;
        ~RewindOnExit() { tape->rewind(); }
    } rewindOnExit{tape};
    auto fail = [&](const std::string& reason) -> void {
        throw std::runtime_error(reason);
    };

    bool found = false;
    bool foundHdr2 = false;
    bool atData = false;
    int recordsExamined = 0;
    while (recordsExamined < 65536) {
        std::vector<uint8_t> block;
        storage::TapeResult result = tape->readBlock(block);
        if (result == storage::TapeResult::TapeMark) {
            if (found) {
                if (!foundHdr2)
                    fail(fmt::format("{} on {} has HDR1 but no HDR2 before its data", kIplDataSet, tape->path()));
                atData = true;
                break;
            }
            continue;
        }
        if (result == storage::TapeResult::EndOfData) break;
        if (result != storage::TapeResult::Ok)
            fail(fmt::format("cannot search {} on {}: tape read returned {}", kIplDataSet, tape->path(),
                             storage::tapeResultName(result)));
        ++recordsExamined;
        if (block.size() != 80) continue;
        const std::string id = storage::Ebcdic::toAscii(block, 0, 4, storage::Ebcdic::CodePage::Cp037);
        if (found && id == "HDR2") foundHdr2 = true;
        if (id != "HDR1") continue;
        std::string name = storage::Ebcdic::toAscii(block, 4, 17, storage::Ebcdic::CodePage::Cp037);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (name != kIplDataSet)
            fail(fmt::format("ipl_source = tape, but the first labeled data set on {} is {}, not {}; phase 1 restarts "
                             "at BOT and cannot skip an earlier data set", tape->path(), name, kIplDataSet));
        found = true;
        foundHdr2 = false;
    }

    if (!found)
        fail(fmt::format("ipl_source = tape, but {} carries no {} data set, so it is not an IPL volume",
                         tape->path(), kIplDataSet));
    if (!atData)
        fail(fmt::format("{} on {} has no tape mark between its header labels and data", kIplDataSet, tape->path()));

    int copied = 0;
    int blocks = 0;
    while (copied < bytes) {
        std::vector<uint8_t> block;
        storage::TapeResult result = tape->readBlock(block);
        if (result == storage::TapeResult::TapeMark || result == storage::TapeResult::EndOfData)
            fail(fmt::format("{} on {} ends after {} byte(s); phase 1 needs {}", kIplDataSet, tape->path(), copied,
                             bytes));
        if (result != storage::TapeResult::Ok)
            fail(fmt::format("cannot read {} data on {}: tape read returned {}", kIplDataSet, tape->path(),
                             storage::tapeResultName(result)));
        const int take = std::min(bytes - copied, static_cast<int>(block.size()));
        std::copy(block.begin(), block.begin() + take, buf + copied);
        copied += take;
        ++blocks;
    }
    trace_.csp("phase 1: first {} bytes of {} from {} in {} tape block(s), to guest {:04X}; tape rewound for SVC 46",
               bytes, kIplDataSet, tape->path(), blocks, kPhase1LoadAddress);
}

// On the real machine the MSP is started by making a task runnable, never
// by setting an instruction address from outside, so the entry point is a
// FIELD of the task block, and building the block is what chooses it.
void As36ControlStorageProcessor::postInitialTask()
{
    // The task post validates the eyecatcher before it will use the block,
    // and the IPL writes a halfword here, not just the two tag bytes.
    m_.writeHalf(GuestLowStorage::kTaskBlock, GuestLowStorage::kEyeTaskBlock);
    m_.writeHalf(GuestLowStorage::kTaskBlock + 2, 0x0009);
    m_.writeByte(GuestLowStorage::kTaskBlock + kTbPriority, 0xFC);
    m_.writeByte(GuestLowStorage::kTaskBlock + kTbPriorityFloor, 0xFC);

    // The task block does NOT hold the instruction address.  tb+0x41 is the
    // guest address of the task's REQUEST BLOCK, and the instruction address
    // lives at rb+24 as a halfword with its PACT prefix at rb+13.
    m_.writeHalf(kRequestBlock, GuestLowStorage::kEyeRequestBlock);
    m_.writeHalf(kRequestBlock + RequestBlock::kOffIar, static_cast<uint16_t>(kPhase1LoadAddress));
    m_.writeByte(kRequestBlock + RequestBlock::kOffPiar, 0);     // untranslated at IPL
    m_.writeByte(kRequestBlock + RequestBlock::kOffPsr, 0x01);   // Equal, the post-reset PSR
    m_.writeAddr24(GuestLowStorage::kTaskBlock + kTbRequestBlock, kRequestBlock);

    currentTaskBlock_ = GuestLowStorage::kTaskBlock;
    currentRequestBlock_ = kRequestBlock;
    hostDispatchPending_ = false;

    // The IPL builds the initial block's ATR file the same way every other
    // request block gets one, so the block is not a special case: it owns a
    // translation file and carries the handle at rb+56..58.  The pool itself
    // is emptied first because a power-on constructs a fresh one.
    atrFiles_.reset();
    createTranslationFile(kRequestBlock, "IPL");

    // The closing post is a QUEUE INSERT: the task block goes on system
    // queue 40, the ready list, by its priority.  Low storage seeds headers
    // 37 and 39 with the block; 40 is this.
    readyQueueInsert(GuestLowStorage::kTaskBlock, 0xC7);

    uint16_t entry = m_.readHalf(kRequestBlock + RequestBlock::kOffIar);
    m_.msp.iar = entry;
    m_.msp.pactIar = m_.readByte(kRequestBlock + RequestBlock::kOffPiar);
    setLiveOwner(LiveOwnerState::Running, kRequestBlock);
    msp_->start();

    trace_.csp("task block {:03X} posted: rb at {:03X}, entry from rb+{} = {:04X}; MSP running",
               GuestLowStorage::kTaskBlock, kRequestBlock, RequestBlock::kOffIar, entry);
}

// ---- the supervisor call path ---------------------------------------------------

// A System/36 system unit dispatches by its microcode's SVC table, an
// Advanced/36 by the emulator layer's (SvcTable.h has both).
DispatchClass As36ControlStorageProcessor::classify(uint8_t rByte) const
{
    return microcodeIdentity() ? SvcTable::classifyOnSystemUnit(rByte) : SvcTable::classify(rByte);
}

bool As36ControlStorageProcessor::isImplemented(uint8_t rByte) const
{
    return microcodeIdentity() ? SvcTable::isImplementedOnSystemUnit(rByte) : SvcTable::isImplemented(rByte);
}

// The microcode's dispatcher tests the privilege flag of the R byte's slot
// against the issuing task's PMR bit 01 before it copies the inline bytes
// or reaches a handler: a privileged call from a task that is not
// privileged is error 06.  The request block holds the same bit at +19
// (publishRegisters spills it), which is what is read here.  The monitor's
// own call at the idle park is not a guest's and is not tested.
bool As36ControlStorageProcessor::privilegeRefused(SvcRequest& req, bool& ok)
{
    if (!microcodeIdentity() || monitorCallAtPark_ || req.requestBlock == 0) return false;
    if (!SvcTable::isPrivilegedOnSystemUnit(req.r) || RequestBlock::isPrivileged(m_, req.requestBlock))
        return false;
    const std::string who = fmt::format("SVC {:02X}", req.r);
    trace_.csp("{}: privileged call from a task that is not privileged (rb+19 = {:02X}) - the SVC table's flag 8000 "
               "and PMR bit 01 give error {:02X}",
               who, m_.readByte(req.requestBlock + RequestBlock::kOffPrivilege), SvcTable::kErrorPrivileged);
    ok = supervisorCallError(req, SvcTable::kErrorPrivileged, who.c_str());
    return true;
}

bool As36ControlStorageProcessor::svc(SvcRequest& req)
{
    // Each call starts with no refusal recorded, so whatever the stop
    // reports belongs to THIS call.
    lastRefusal_.clear();

    if (!isImplemented(req.r)) {
        refuse("SVC {:02X} is not an implemented R-byte (SvcTable): error stop 6", req.r);
        return false;
    }

    // Handlers reach the caller's blocks through the request.
    req.taskBlock = currentTaskBlock_;
    req.requestBlock = currentRequestBlock_;

    // THE REQUEST BLOCK IS THE REGISTER SAVE AREA.  Handlers read their
    // arguments out of it and write their results back to it, so the live
    // MSP registers have to be there before a handler runs and have to come
    // back afterwards.  Only the running owner issues a call.
    // The monitor's call at the idle park is the one exception: it has put
    // its arguments in the parked task's block (monitorSupervisorCall).
    if (liveOwner_.state != LiveOwnerState::Running &&
        !(liveOwner_.state == LiveOwnerState::Idle && monitorCallAtPark_)) {
        ownershipCheck(fmt::format("SVC {:02X} issued while no task's registers are live", req.r), "the SVC entry");
        return refuse("SVC {:02X}: machine check - the MSP issued a supervisor call with register owner {}", req.r,
                      describeLiveOwner());
    }
    if (!enterSupervisorContext(fmt::format("SVC {:02X} entry", req.r)))
        return refuse("SVC {:02X}: machine check - register ownership at the entry spill", req.r);
    // ... and the CALL itself, which is stamped into the same block: rb+22
    // the R-byte, rb+21 the Q-byte, rb+16..18 the inline parameters.
    stampRequest(currentRequestBlock_, req);
    bool wasInSvc = inSupervisorCall_;
    inSupervisorCall_ = true;
    pendingMachineCheck_.clear();
    bool ok = true;
    if (!privilegeRefused(req, ok)) ok = service(req);
    inSupervisorCall_ = wasInSvc;
    if (!pendingMachineCheck_.empty()) {
        std::string check;
        check.swap(pendingMachineCheck_);
        ok = refuseText(check);
    }
    // A last-resort record at the dispatcher boundary, so every refused SVC
    // is self-diagnosing even when a handler forgot to say why.
    if (!ok && lastRefusal_.empty()) {
        refuse("SVC {:02X} handler returned false without a diagnostic: q={:02X}, inline={:02X}{:02X}{:02X}, "
               "task={:06X}, rb={:06X}, XR1={:06X}, XR2={:06X}, WR4..7={:04X}/{:04X}/{:04X}/{:04X}",
               req.r, req.q, req.inline1, req.inline2, req.inline3, req.taskBlock, req.requestBlock,
               RequestBlock::readXr1Field(m_, req.requestBlock), RequestBlock::readXr2Field(m_, req.requestBlock),
               RequestBlock::readWr(m_, req.requestBlock, 4), RequestBlock::readWr(m_, req.requestBlock, 5),
               RequestBlock::readWr(m_, req.requestBlock, 6), RequestBlock::readWr(m_, req.requestBlock, 7));
    }
    // SA21-9436 3-67: on completion the processor is started "either for the
    // task that issued the immediate SVC or for another more important task
    // that is ready (if task switching is not disabled)".  Nothing happens
    // unless a wait or a post asked for it.
    // The host action scheduler's turn is approximated here too: every
    // action SVC 0B queued is executed before the dispatcher runs, because
    // the dispatcher is itself one of those actions and the emulator has no
    // other point at which it yields to host work between guest instructions.
    wasInSvc = inSupervisorCall_;
    inSupervisorCall_ = true;
    drainActionScheduler(fmt::format("SVC {:02X}", req.r));
    dispatchIfRequested(fmt::format("SVC {:02X}", req.r));
    inSupervisorCall_ = wasInSvc;
    if (!pendingMachineCheck_.empty()) {
        std::string check;
        check.swap(pendingMachineCheck_);
        ok = refuseText(check);
    }
    // A transfer switches request blocks mid-call, so the reload has to use
    // whatever is current NOW, not what was current on entry.  A call that
    // took the no-task exit loads nothing: the machine is parked.
    if (!leaveSupervisorContext(fmt::format("SVC {:02X} exit", req.r))) {
        std::string check;
        check.swap(pendingMachineCheck_);
        ok = refuseText(check.empty() ? fmt::format("SVC {:02X}: machine check - register ownership at the exit", req.r)
                                      : check);
    }
    return ok;
}

void As36ControlStorageProcessor::stampRequest(int rb, const SvcRequest& req)
{
    if (rb == 0) return;
    m_.writeByte(rb + RequestBlock::kOffOpcode, 0xF4);
    m_.writeByte(rb + RequestBlock::kOffRByte, req.r);
    m_.writeByte(rb + RequestBlock::kOffQByte, req.q);
    m_.writeByte(rb + RequestBlock::kOffInline1, req.inline1);
    m_.writeByte(rb + RequestBlock::kOffInline2, req.inline2);
    m_.writeByte(rb + RequestBlock::kOffInline3, req.inline3);
}

// The A/36 dispatcher distinguishes a genuine invalid-opcode
// check from an interpreter burst exit with request-block byte +0x30 bit 0.
// BASIC deliberately executes unassigned 00 encodings as burst boundaries;
// treating every such escape as a check stops in BLGTE's generated code.
bool As36ControlStorageProcessor::consumeInvalidOpcodeCheck(uint16_t resumeIar)
{
    if (currentRequestBlock_ == 0) return true;
    // The interpreter's common escape stores the opcode-advanced IAR and
    // the complete register image before returning.  Publishing only the
    // live IAR lets the next native dispatch restore a stale continuation.
    m_.msp.iar = resumeIar;
    if (!publishRegisters("the invalid-opcode escape")) return true;
    const int at = currentRequestBlock_ + RequestBlock::kOffTransferFlags;
    const uint8_t flags = m_.readByte(at);
    if ((flags & 0x01) == 0) return false;
    m_.writeByte(at, static_cast<uint8_t>(flags & ~0x01));
    return true;
}

// F5 leaves the MSP interpreter through the same state-save path as F4/FC.
// The Advanced/36's extended-control-store call accepts Q=01 for the
// FORTRAN runtime and Q=02,R=00 for the BASIC runtime.  Keep that boundary explicit: an XFER is a synchronous CSP
// call, never a permanent machine halt or a scheduler event.  The native
// language assists are deliberately not faked here; resuming without running
// one leaves its private stack and instruction pointer stale and corrupts the
// application a few instructions later.
bool As36ControlStorageProcessor::extendedControlStore(uint8_t q, uint8_t r, uint16_t sourceIar)
{
    lastRefusal_.clear();
    if (!enterSupervisorContext("XFER entry"))
        return refuse("XFER {:02X},{:02X} at {:04X}: machine check - register ownership at the entry spill", q, r,
                      sourceIar);
    if (currentRequestBlock_ != 0) {
        m_.writeByte(currentRequestBlock_ + RequestBlock::kOffOpcode, 0xF5);
        m_.writeByte(currentRequestBlock_ + RequestBlock::kOffQByte, q);
        m_.writeByte(currentRequestBlock_ + RequestBlock::kOffRByte, r);
    }

    AssistContext context(m_, trace_, currentTaskBlock_, currentRequestBlock_, q, r, sourceIar);
    AssistResult result;
    if (q == 0x02 && r == 0x00)
        result = basicAssist_.execute(context);
    else if (q == 0x01)
        result = fortranAssist_.execute(context);
    else {
        abandonSupervisorContext("XFER refusal");
        return refuse("XFER {:02X},{:02X} at {:04X}: invalid extended-control-storage function", q, r, sourceIar);
    }

    if (!result.completed()) {
        abandonSupervisorContext("XFER refusal");
        return refuseText(result.detail);
    }
    // Like SVC, the assist returns results through the saved request block.
    // It may eventually switch request frames, so restore from the current
    // one rather than retaining the entry value.
    return leaveSupervisorContext("XFER exit");
}

bool As36ControlStorageProcessor::service(SvcRequest& req)
{
    switch (req.r) {
        // Sense Data Switches.  No switches on an A/36; a System/36 unit
        // returns its control panel's data switches, and the emulated
        // panel has every switch at 0.
        case 0x09:
            m_.writeHalf(req.requestBlock + RequestBlock::kOffXr1Low, 0);
            return true;

        case 0x0A: {   // Set Task Privileged: only if the task block permits it (tb+48 bit 3), clear bit 0 of rb+19.
            if ((m_.readByte(req.taskBlock + 48) & 0x10) == 0) return true;
            uint8_t p = m_.readByte(req.requestBlock + RequestBlock::kOffPrivilege);
            m_.writeByte(req.requestBlock + RequestBlock::kOffPrivilege, static_cast<uint8_t>(p & ~0x01));
            return true;
        }

        case 0x0E:   // Queue/Dequeue
            return queueDequeue(req);

        case 0x0F:   // System Control Block Access
            return systemControlBlockAccess(req);

        case 0x06:   // Assign
            return assign(req);

        case 0x07:   // Free Assigned Areas
            return freeAssigned(req);

        case 0x2C:   // Translated Assign
        case 0x2D:   // Translated Free
            return translatedAssignOrFree(req);

        case 0x2F:   // MAP
            return map(req);

        case 0x51:   // Task Work Area Accesses
            return taskWorkAreaAccess(req);

        case 0x50:   // Control Storage Transient Scheduler (SA21-9436 3-142)
            // On a System/36 unit the call itself is open to any task, but
            // the transient executor answers a request from a task that is
            // not privileged with error 37 unless the transient is 0A.
            if (microcodeIdentity() && !RequestBlock::isPrivileged(m_, req.requestBlock) &&
                req.inline1 != SvcTable::kUnprivilegedTransient) {
                trace_.csp("SVC 50: transient {:02X} requested by a task that is not privileged (rb+19 = {:02X}) - "
                           "the transient executor gives error {:02X}",
                           req.inline1, m_.readByte(req.requestBlock + RequestBlock::kOffPrivilege),
                           SvcTable::kErrorTransientPrivileged);
                return supervisorCallError(req, SvcTable::kErrorTransientPrivileged, "SVC 50");
            }
            if (!transients_.schedule(req.inline1, req.inline2, req.inline3, RequestBlock::readXr1Field(m_, req.requestBlock),
                                      RequestBlock::readXr2Field(m_, req.requestBlock), req.taskBlock, req.requestBlock))
                return refuse("SVC 50: {}", transients_.lastFailure());
            return true;

        case 0x18:   // Set Transient Area Not Busy
            if (!transients_.setNotBusy()) return refuse("SVC 18: the queued {}", transients_.lastFailure());
            return true;

        case 0x4C: {   // Action Control Element Build and Queue
            int ace = aces_.buildAndQueue(req.requestBlock, req.taskBlock, req.q, req.inline1);
            if (ace == 0)
                return refuse("SVC 4C: the element builder could not build and queue an action control element (queue header {})",
                              req.inline1);
            return true;
        }

        case 0x40: case 0x41: case 0x42: case 0x43:
        case 0x44: case 0x45: case 0x46: case 0x48: {
            // Every delayed call becomes an action control element before
            // the device sees it.  The queue header number is not an inline
            // parameter on the device calls, so the request is built and
            // tracked without being chained to a header.
            int ace = aces_.allocate();
            if (ace != 0) {
                ActionControlElement::build(m_, ace, req.requestBlock, req.taskBlock, req.q);
                int ecmField = RequestBlock::readXr1Field(m_, req.requestBlock);
                if (!aces_.rememberEcm(ace, ecmField, true)) {
                    trace_.ace("device SVC {:02X}: cannot resolve ECM/IOB {:06X} for ace {:04X}", req.r, ecmField, ace);
                    aces_.release(ace);
                    return deviceSvcThenWait(req, 0);
                }
                // The delayed device-SVC family shares Q bit 3 with SVC 4C:
                // completion belongs to the TB supplied in XR2, applied after
                // build has captured XR2.
                ActionControlElement::applyTaskAssociation(m_, ace, req.q);
                // The event type at ace+22 is set per SVC, by the machine's
                // own rule (SvcTable::deviceEventType).
                const int eventType = SvcTable::deviceEventType(microcodeIdentity(), req.r, req.q,
                                                                RequestBlock::readWr(m_, req.requestBlock, 6));
                if (eventType != 0)
                    m_.writeHalf(ace + ActionControlElement::kOffEventType, static_cast<uint16_t>(eventType));
                trace_.ace("device SVC {:02X} -> ace {:04X}{}", req.r, ace,
                           eventType != 0 ? fmt::format(", event type {:04X}", eventType) : std::string());
            }
            return deviceSvcThenWait(req, ace);
        }

        case 0x00: return generalWait(req);
        case 0x17: return asynchronousTaskWait(req);
        case 0x1E: return taskWait(req);
        case 0x25: return asynchronousTaskReadyCheck(req);
        case 0x30: return quickLock(req);
        case 0x20: return specificResourceDequeue(req);
        case 0x21: return resourceEnqueueDequeue(req);
        case 0x2E: return timeOfDay(req);
        case 0x31: return attachTask(req);
        case 0x32: return detachTask(req);
        case 0x01: return generalPost(req);
        case 0x02: return eventWait(req);
        case 0x03: return eventPost(req);
        case 0x08: return incrementSystemEventCounters(req);
        case 0x0B: return postActionControllerStatusWord(req);
        case 0x19: return postActionControlElement(req);
        case 0x1A: return logTraceInformation(req);
        case 0x1B: return scanSystemQueue(req);
        case 0x1D: return taskPost(req);
        case 0x23: return testAndSet(req);
        case 0x24: return taskBlockPriorityQueue(req);
        case 0x2B: return postTaskByTaskId(req);
        case 0x04: return transferControlById(req);
        case 0x05: return freeSecondRequestBlock(req);
        case 0x0C: return fastTransfer(req);
        case 0x0D: return fastExit(req);
        case 0x10: return transferControlByAddress(req);
        case 0x14: return arrayTransfer(req);
        case 0x11: return mainStorageExit(req);
        case 0x22: return dumpTask(req);
        case 0x12: return getPage(req);
        case 0x13: return maintainUserAreaPages(req);
        case 0x26: return preparePrintBuffer(req);
        case 0x36: return smfc(req);
        case 0x33: return taskWorkAreaAllocate(req);
        case 0x34: return taskWorkAreaFree(req);
        case 0x35: return workSpaceMaintenance(req);
        case 0x52: return mainStorageRelocatingLoader(req);
        case SvcTable::kSpoolWriterSvc: return releaseTwoSpoolWriterCall(req);

        default:
            return refuse("SVC {:02X} ({}) is dispatched but not yet implemented - there is no handler for this R-byte",
                          req.r, svcClassName(classify(req.r)));
    }
}

// SVC 3F, issued only by SSP R2's spool writer (SvcTable.h has the evidence).
// It has no inline parameters, reads nothing and returns nothing: the call
// completes and control goes back to the instruction after it, with the
// request block - the caller's registers - and guest storage untouched.
bool As36ControlStorageProcessor::releaseTwoSpoolWriterCall(const SvcRequest& req)
{
    trace_.csp("SVC 3F q={:02X}: pre-A/36 spool-writer call (SSP R2 SPWRT); completes with no effect", req.q);
    return true;
}

// Set the caller's condition: clear the low three bits, then OR.  The mask
// is 0xF8.
void As36ControlStorageProcessor::setCondition(SvcRequest& req, uint8_t bits)
{
    uint8_t psr = static_cast<uint8_t>(m_.readByte(req.requestBlock + RequestBlock::kOffPsr) & 0xF8);
    m_.writeByte(req.requestBlock + RequestBlock::kOffPsr, static_cast<uint8_t>(psr | bits));
}

// ---- SVC 0F --------------------------------------------------------------------

// "This instruction allows a main storage user to access 2 or 3 bytes from a
// control storage direct area.  This routine also allows a main storage user
// to pick up 3 bytes from a system queue header in main storage."  Inline 1
// bit 0x02 SET selects the queue header (clear, a direct area); bit 0x80
// selects XR1 when set; bit 0x01 writes a direct area; bit 0x08 transfers
// the high byte too.  The queue header table is at guest 0xB00 + 4n and the
// 3-byte header at 0xB03 + 4n.
bool As36ControlStorageProcessor::systemControlBlockAccess(SvcRequest& req)
{
    constexpr uint8_t kQueueHeader = 0x02;
    constexpr uint8_t kIntoXr1 = 0x80;
    constexpr uint8_t kWrite = 0x01;
    constexpr uint8_t kThreeBytes = 0x08;

    bool xr1 = (req.inline1 & kIntoXr1) != 0;

    if ((req.inline1 & kQueueHeader) != 0) {
        int header = GuestLowStorage::kQueueHeaderTable + req.inline2 * 4;
        int value = m_.readAddr24(header + 1);   // the word's low three bytes
        writeIndexRegister(req.requestBlock, xr1, value, true);
        trace_.csp("SVC 0F: queue header {} at {:04X} -> {} = {:06X}", req.inline2, header + 1, xr1 ? "XR1" : "XR2",
                   value);
        return true;
    }

    int word = DirectArea::word(req.inline1, req.inline2);
    if (!DirectArea::inRange(word)) {
        // The System/36 microcode's NUSCB has no such test: it reaches any
        // control storage word, and nothing outside the direct area is
        // modelled here, so the call stops rather than answer a guess.
        if (microcodeIdentity())
            return refuse("SVC 0F: direct area word {} (area {}, displacement {:02X}) is outside the modelled direct "
                          "area {}..{}; the microcode does not bound it, but the control storage there is not modelled",
                          word, word >> 8, word & 0xFF, DirectArea::kFirstWord, DirectArea::kLastWord);
        trace_.csp("SVC 0F: direct area word {} (area {}, displacement {:02X}) is outside the SVC's own range {}..{}; it "
                   "raises error stop 79",
                   word, word >> 8, word & 0xFF, DirectArea::kFirstWord, DirectArea::kLastWord);
        return false;
    }

    // Word 41 is the load-module directory's sector, which a write may not
    // change (error stop 79).  On a System/36 system unit it is the control
    // storage microcode's word 0029, 0x0041 (MicrocodeDirectory.h); every
    // SSP before 7.5 reads it after the microcode link.  The Advanced/36's
    // internal code answers its own constant (48 for word 41), and SSP 7.5
    // never reads it.
    if (word == MicrocodeDirectory::kDirectoryWord) {
        if ((req.inline1 & kWrite) != 0) {
            trace_.csp("SVC 0F: direct area word {} is the load-module directory's sector, which the SVC does not let a "
                       "caller change; it raises error stop 79",
                       word);
            return false;
        }
        const bool microcode = microcodeIdentity();
        const int sector = microcode ? MicrocodeDirectory::kFirstSector : MicrocodeDirectory::kAdvanced36Word41;
        bool three = (req.inline1 & kThreeBytes) != 0;
        writeIndexRegister(req.requestBlock, xr1, sector, three);
        trace_.csp("SVC 0F: direct area word {} (area 0, displacement {:02X}) = {:06X} -> {}, {} byte(s) - the "
                   "load-module directory's sector ({})",
                   word, word & 0xFF, sector, xr1 ? "XR1" : "XR2", three ? 3 : 2,
                   microcode ? "the control storage microcode's word 0029" : "the A/36 host's constant");
        return true;
    }

    if ((req.inline1 & kWrite) != 0) {
        int value = xr1 ? RequestBlock::readXr1Field(m_, req.requestBlock) : RequestBlock::readXr2Field(m_, req.requestBlock);
        directArea_.write(word, value);
        trace_.csp("SVC 0F: {} = {:06X} -> direct area word {} (area {}, displacement {:02X}) - {}", xr1 ? "XR1" : "XR2",
                   value, word, word >> 8, word & 0xFF, DirectArea::describe(word));
        return true;
    }

    bool three = (req.inline1 & kThreeBytes) != 0;
    int read = directArea_.read(word);
    if (three) read |= directArea_.readHigh(word) << 16;
    writeIndexRegister(req.requestBlock, xr1, read, three);

    // Zero for a word nothing has written yet is said in the trace rather
    // than invented or refused.
    trace_.csp("SVC 0F: direct area word {} (area {}, displacement {:02X}) = {:06X} -> {}, {} byte(s) - {}{}", word,
               word >> 8, word & 0xFF, read, xr1 ? "XR1" : "XR2", three ? 3 : 2, DirectArea::describe(word),
               directArea_.wasWritten(word)
                   ? ""
                   : "; NOTHING HAS WRITTEN IT - its initial contents are a property of the emulator layer and are not "
                     "established");
    return true;
}

// An index register is a prefix byte and a low halfword, far apart in the
// request block.  The halfword is written always and the prefix byte only
// when the caller asked for three bytes.
void As36ControlStorageProcessor::writeIndexRegister(int rb, bool xr1, int value, bool withHighByte)
{
    int low = xr1 ? RequestBlock::kOffXr1Low : RequestBlock::kOffXr2Low;
    int high = xr1 ? RequestBlock::kOffXr1High : RequestBlock::kOffXr2High;
    m_.writeHalf(rb + low, static_cast<uint16_t>(value));
    if (withHighByte) m_.writeByte(rb + high, static_cast<uint8_t>(value >> 16));
}

// ---- SVC 0E and the queue engine ---------------------------------------------

// SVC 0E, Queue/Dequeue.  Inline 1 the system queue header number; inline 2
// the displacement of the chaining field's RIGHT byte; inline 3 bit 0x80
// priority, 0x40 system request, 0x20 dequeue, 0x10 LIFO, 0x0F the priority
// field's displacement; XR1 the control block; XR2 the queue header for
// non-system requests (right byte).  Both addresses are REAL: the high
// byte's 0x80 task-translated bit is dropped, which is why SA21-9436 says
// the operand "must be a real address" rather than checking one.
bool As36ControlStorageProcessor::queueDequeue(SvcRequest& req)
{
    constexpr uint8_t kSystemRequest = 0x40, kDequeue = 0x20;
    constexpr int kRealAddressMask = 0x7FFFFF;

    int block = RequestBlock::readXr1Field(m_, req.requestBlock) & kRealAddressMask;
    uint8_t flags = req.inline3;

    int header = (flags & kSystemRequest) != 0 ? GuestLowStorage::kQueueHeaderTable + 4 * req.inline1 + 3
                                                : RequestBlock::readXr2Field(m_, req.requestBlock) & kRealAddressMask;
    int headerField = header - 2;
    int chainField = block + req.inline2 - 2;

    trace_.csp("SVC 0E: {} block {:04X} {} queue header {} at {:04X}, chain at block+{}, flags {:02X}",
               (flags & kDequeue) != 0 ? "dequeue" : "queue", block, (flags & kDequeue) != 0 ? "from" : "on",
               (flags & kSystemRequest) != 0 ? std::to_string(req.inline1) : std::string("(XR2)"), headerField,
               req.inline2 - 2, flags);

    if (block == 0 || chainField < 0) {
        trace_.csp("SVC 0E: control block {:04X} with chain displacement {} is not addressable", block, req.inline2);
        return false;
    }

    bool ok = (flags & kDequeue) != 0 ? dequeueBlock(headerField, block, chainField)
                                      : queueBlock(headerField, block, chainField, flags);

    // Clear the PSR's low bits, then Equal for success and High for "already
    // there" / "not found", written to rb+23 because the request block IS
    // the register save area.
    setCondition(req, ok ? kPsrEqual : kPsrHigh);
    return true;
}

// One queue or dequeue in the internal form: the header named by the FIRST
// byte of its 3-byte value, the chain field named by its LAST byte, and the
// flags byte SVC 0E calls inline parameter 3.
bool As36ControlStorageProcessor::queueOperation(int headerField, int block, int chainLastByte, uint8_t flags)
{
    constexpr uint8_t kDequeue = 0x20;
    int chainField = block + chainLastByte - 2;
    return (flags & kDequeue) != 0 ? dequeueBlock(headerField, block, chainField)
                                   : queueBlock(headerField, block, chainField, flags);
}

// Queue FIFO, LIFO or by priority.  The walk does double duty: it refuses to
// queue a block that is already on the chain, and for a priority request it
// freezes the insertion point at the first element the new block outranks
// while still scanning the rest for a duplicate.  SA21-9436 3-86: FIFO by
// priority lands after its equals (strict outranking), LIFO by priority
// lands ahead of them (inclusive).  Absolute head insert is the plain LIFO
// case only; a priority request that outranks nothing falls to the tail.
bool As36ControlStorageProcessor::queueBlock(int headerField, int block, int chainField, uint8_t flags)
{
    constexpr uint8_t kPriority = 0x80, kLifo = 0x10;
    bool priorityReq = (flags & kPriority) != 0;
    bool lifo = (flags & kLifo) != 0;
    int priorityDisplacement = flags & 0x0F;
    uint8_t priority = m_.readByte(block + priorityDisplacement);

    int prevField = headerField;   // the field that points at `at`
    int at = m_.readAddr24(headerField);
    int insertBeforeField = 0;     // the field to relink; 0 = none found

    for (int steps = 0; at != 0; steps++) {
        if (at == block) {
            trace_.csp("SVC 0E: block {:04X} is already on this queue", block);
            return false;
        }
        if (!chainStepValid(at, steps, headerField)) return false;

        if (priorityReq && insertBeforeField == 0) {
            uint8_t elementPriority = m_.readByte(at + priorityDisplacement);
            if (elementPriority < priority || (lifo && elementPriority == priority)) insertBeforeField = prevField;
        }

        prevField = at + (chainField - block);
        at = m_.readAddr24(prevField);
    }

    if (insertBeforeField != 0) {
        m_.writeAddr24(chainField, m_.readAddr24(insertBeforeField));
        m_.writeAddr24(insertBeforeField, block);
        trace_.csp("SVC 0E: block {:04X} queued by priority {:02X} ({})", block, priority,
                   lifo ? "LIFO, front of equals" : "FIFO, after equals");
        return true;
    }

    if (lifo && !priorityReq) {
        m_.writeAddr24(chainField, m_.readAddr24(headerField));
        m_.writeAddr24(headerField, block);
        trace_.csp("SVC 0E: block {:04X} queued LIFO", block);
        return true;
    }

    m_.writeAddr24(chainField, 0);
    m_.writeAddr24(prevField, block);
    trace_.csp("SVC 0E: block {:04X} queued FIFO", block);
    return true;
}

// Dequeue removes the NAMED block rather than the head: each element is
// compared against XR1 and the one that matches is unlinked.
bool As36ControlStorageProcessor::dequeueBlock(int headerField, int block, int chainField)
{
    int prevField = headerField;
    int at = m_.readAddr24(headerField);

    for (int steps = 0; at != 0; steps++) {
        if (at == block) {
            m_.writeAddr24(prevField, m_.readAddr24(chainField));
            m_.writeAddr24(chainField, 0);
            trace_.csp("SVC 0E: block {:04X} dequeued", block);
            return true;
        }
        if (!chainStepValid(at, steps, headerField)) return false;
        prevField = at + (chainField - block);
        at = m_.readAddr24(prevField);
    }

    trace_.csp("SVC 0E: block {:04X} is not on this queue", block);
    return false;
}

// Every walk is guarded two ways: the step count is capped, and each chain
// pointer is range-checked against main storage, which is the honest bound
// on a machine whose heap placement is policy.
bool As36ControlStorageProcessor::chainStepValid(int at, int steps, int headerField)
{
    if (steps < kChainWalkLimit && at >= 0 && at + 3 <= m_.backingBytes()) return true;
    chainCorruption_ = fmt::format("chain from {:04X} is corrupt - {} at step {}", headerField,
                                   steps >= kChainWalkLimit ? std::string("no end after 100000 elements")
                                                            : fmt::format("{:06X} is outside storage", at),
                                   steps);
    trace_.csp("SVC 0E: {}", chainCorruption_);
    return false;
}

// ---- SVC 06 and 07 --------------------------------------------------------------

// SVC 06, Assign.  XR1 in is a byte length (a two-byte register; the PACT
// prefix beside it is not part of the count); XR1 out is the guest address
// of the assigned area, or zero when there is no space and Q bit 7 is off.
// Areas come in 16-byte multiples on 16-byte boundaries.  The length is
// validated first, for the chained and unchained arms alike: zero, more than
// 2K with a wait (SA21-9436 3-78: "A wait request to assign more than 2K
// bytes of space is invalid"), or more than 0xFFF0 without one, and each is
// the task-terminating error path.
bool As36ControlStorageProcessor::assign(SvcRequest& req)
{
    constexpr uint8_t kWaitForSpace = 0x01;       // Q bit 7
    constexpr uint8_t kChainToTaskBlock = 0x04;   // Q bit 5

    int length = RequestBlock::readXr1Count(m_, req.requestBlock);

    constexpr int kAssignStorageLengthError = 52;
    constexpr int kMaxWaitLength = 0x0800;
    constexpr int kMaxLength = 0xFFF0;
    int lengthCeiling = (req.q & kWaitForSpace) != 0 ? kMaxWaitLength : kMaxLength;
    if (length == 0 || length > lengthCeiling) {
        trace_.csp("SVC 06: length {} is invalid for a {} request (allowed 1..{:04X}) - the storage assign takes the SVC "
                   "error return, the task-terminating error path",
                   length, (req.q & kWaitForSpace) != 0 ? "wait" : "no-wait", lengthCeiling);
        return supervisorCallError(req, kAssignStorageLengthError, "SVC 06");
    }

    if ((req.q & kChainToTaskBlock) != 0) {
        // The chained arm: "the LAST 5 bytes assigned are then used to
        // maintain the queue", a 3-byte chain link and a 2-byte cell whose
        // content is INFERRED (the rounded total size) and traced as such.
        // The queue element is the last byte of the link and the anchor is
        // the task block's +49..51, so differently-sized areas share one
        // queue.
        constexpr uint8_t kChainToXr2Block = 0x20;   // Q bit 2; bit 5 must also be on
        int total = GuestHeap::roundedSize(length + 5);
        int chained = heap_.allocate(total);
        if (chained == 0) {
            trace_.csp("SVC 06: no space for {}+5 bytes (chained)", length);
            RequestBlock::writeXr1(m_, req.requestBlock, 0);
            return true;
        }
        int anchorTb = (req.q & kChainToXr2Block) != 0 ? RequestBlock::readXr2Field(m_, req.requestBlock) : req.taskBlock;
        int queueElement = chained + total - 3;
        queueOperation(anchorTb + TaskBlock::kOffMeasurementBlock, queueElement, 0, 0);
        m_.writeHalf(chained + total - 2, static_cast<uint16_t>(total));
        trace_.csp("SVC 06: assign {}+5 -> {} bytes at guest {:04X}, chained on tb {:04X}+49..51 as queue element {:04X} "
                   "(the chained assign); the trailing halfword = total size is INFERRED, not decoded",
                   length, total, chained, anchorTb, queueElement);
        RequestBlock::writeXr1(m_, req.requestBlock, chained);
        return true;
    }

    int at = heap_.allocate(length);
    if (at == 0 && (req.q & kWaitForSpace) != 0) {
        trace_.csp("SVC 06: no space for {} bytes and Q bit 7 asks to wait; there is no dispatcher to wait on", length);
        return false;
    }

    m_.writeByte(req.requestBlock + RequestBlock::kOffXr1High, static_cast<uint8_t>(at >> 16));
    m_.writeHalf(req.requestBlock + RequestBlock::kOffXr1Low, static_cast<uint16_t>(at));
    trace_.csp("SVC 06: assign {} bytes -> XR1 = {:06X}", length, at);
    return true;
}

// SVC 07, Free Assigned Areas: XR1 the area, WR6 its length.  The chained
// arm is the inverse of Assign's; the plain arm rounds the count to the
// 16-byte granularity (allocation-class rounding would extend a partial free
// into the allocation beside it).
bool As36ControlStorageProcessor::freeAssigned(SvcRequest& req)
{
    constexpr uint8_t kQueueToTaskBlock = 0x04;   // Q bit 5
    constexpr uint8_t kQueueToXr2Block = 0x20;    // Q bit 2

    int at = RequestBlock::readXr1Field(m_, req.requestBlock);
    int length = RequestBlock::readWr(m_, req.requestBlock, 6);

    if ((req.q & kQueueToTaskBlock) != 0) {
        int total = GuestHeap::roundedSize(length + 5);
        int anchorTb = (req.q & kQueueToXr2Block) != 0 ? RequestBlock::readXr2Field(m_, req.requestBlock) : req.taskBlock;
        int queueElement = at + total - 3;
        queueOperation(anchorTb + TaskBlock::kOffMeasurementBlock, queueElement, 0, ControlBlock::kQueueDequeue);
        heap_.free(at, total);
        trace_.csp("SVC 07: free {}+5 -> {} bytes at {:06X}, dequeued from tb {:04X}+49..51 as queue element {:06X} "
                   "(the chained free, the undo of the chained assign)",
                   length, total, at, anchorTb, queueElement);
        return true;
    }

    int rounded = (length + GuestHeap::kGranularity - 1) & ~(GuestHeap::kGranularity - 1);
    heap_.free(at, rounded, "SVC 07 plain free");
    trace_.csp("SVC 07: free {} -> {} bytes at {:06X}", length, rounded, at);
    return true;
}

// ---- the device path ------------------------------------------------------------

// The common tail of every delayed call in the SVC handler: after the
// device arm has run, Q bit 7 ("wait on this event", SA21-9436 3-132) enters
// the event wait for the issuing task with the request's own Q byte and XR1.
// So a request that has already completed has its element taken straight
// back off tb+45..47 by the event wait's specific match on ace+29..31 = XR1, and one
// still in flight suspends the task until the post readies it.  Without Q
// bit 7 the burst ends and the element waits for the task's own SVC 02.
bool As36ControlStorageProcessor::deviceSvcThenWait(SvcRequest& req, int ace)
{
    constexpr uint8_t kWaitOnThisEvent = 0x01;   // Q bit 7

    if (bool ok = deviceSvc(req, ace); !ok || (req.q & kWaitOnThisEvent) == 0) return ok;
    std::string call = fmt::format("SVC {:02X} Q bit 7", req.r);
    trace_.csp("{}: wait on this event - the SVC handler enters the event wait with the request's Q byte {:02X} and XR1 "
               "{:06X}",
               call, req.q, RequestBlock::readXr1Field(m_, req.requestBlock));
    return eventWait(req, call);
}

bool As36ControlStorageProcessor::deviceSvc(SvcRequest& req, int ace)
{
    // Capture the submitted block and command before dispatch.
    int submittedField = RequestBlock::readXr1Field(m_, req.requestBlock);
    int submittedBlock;
    if (!m_.resolveGuest24(submittedField, false, submittedBlock)) submittedBlock = 0;
    int submittedCommand = submittedBlock != 0 ? devices::WorkStationIob::command(m_, submittedBlock) : -1;

    const int outerBufferRequestBlock = deviceBufferRequestBlock_;
    deviceBufferRequestBlock_ = req.requestBlock;
    bool ok = devices_.deviceSvc(req);
    deviceBufferRequestBlock_ = outerBufferRequestBlock;
    const bool releaseOnly = submittedBlock != 0 && devices_.takeReleaseWithoutCompletion(submittedBlock);
    if (releaseOnly && ace != 0) {
        // The SVC handler: a read block handed back is not a request; its
        // element is freed and nothing is posted.
        trace_.ace("device SVC {:02X}: ace {:04X} freed without a completion (IOB {:06X})", req.r, ace, submittedBlock);
        aces_.release(ace);
        return ok;
    }
    if (!ok)
        refuse("SVC {:02X}: the device set refused the request (DeviceSvc returned false; IOB {:06X}, command {:02X}, ace "
               "{:04X})",
               req.r, submittedBlock, submittedCommand, ace);
    if (ace != 0 && submittedBlock != 0 && devices_.isPending(submittedBlock)) {
        pendingDeviceAces_[submittedBlock] = ace;
        trace_.ace("device SVC {:02X}: retained ace {:04X} with pending IOB {:06X}; no ECM post or task completion yet",
                   req.r, ace, submittedBlock);
        // If action 0 activated the native display before SSP issued its
        // unit-FF Invite, the invite's immediate scan consumes that
        // already-pending activation status here.  The response byte does
        // not complete or release this Invite IOB or its element.
        tryDeliverAction0ActivationStatus("SVC 43 unit-FF Invite immediate scan", false);
        return ok;
    }
    bool configurePowerOn = ok && req.r == 0x43 && submittedBlock != 0 &&
                        submittedCommand == devices::WorkStationIob::kCmdConfigureNewWorkStations &&
                        devices_.workStations().lastConfigureIncludedZeroAddress();

    // The ACE's event control mask IS the IOB (ace+13 is the caller's XR1),
    // so posting here rewrites the byte the device has just written.  Post
    // the DEVICE's completion code, never the dispatcher's opinion of whether
    // the call was answered: phase 1 has branches for completion 43 as well
    // as 40.
    if (ace != 0) {
        int ecm = 0;
        bool hasEcm = aces_.ecmAddress(ace, ecm);
        if (!aces_.post(ace, hasEcm && ecm != 0 && Ecm::isComplete(m_, ecm)
                                ? m_.readByte(ecm + Ecm::kOffCompletion) & 0x0F
                                : (ok ? 0 : 4))) {
            aces_.release(ace);
            return false;
        }

        // A delayed device request completes through its ACE even when the
        // requester is still running.  completeToTask always puts the element
        // on tb+45..47; postTaskCheck then either wakes an existing event wait
        // or deliberately leaves it there for the task's next SVC 02.  The
        // latter is load-bearing for SSP's spool writer: it issues SVC 42 and
        // only then enters a multiple-event wait, which cannot poll the IOB's
        // completed ECM directly.  A request with Q bit 7 takes its element
        // back at once, in deviceSvcThenWait.
        int target = m_.readAddr24(ace + ActionControlElement::kOffTaskBlock);
        if ((m_.readByte(ace + ActionControlElement::kOffFlags) & ActionControlElement::kFlagsBase) != 0 &&
            TaskBlock::isTaskBlock(m_, target))
            completeToTask(ace, 0, "device event post");
        else
            aces_.release(ace);
    }
    // The configure command's success tail is performed only AFTER the
    // controller has completed the request: with unit zero in the accepted
    // list the controller stores the power-on response through the unit
    // block supplied as the command's IOB and raises the internal condition
    // of the IPL/command task.  This is the legitimate power-on-aid producer.
    if (configurePowerOn && configurePowerOnAidExperiment) {
        int tub = submittedBlock;
        if (tub != 0) {
            int configuredTub = resolveConfiguredTubByUnit(m_.readByte(tub + 12));
            if (workStationDiagnosticObserver)
                workStationDiagnosticObserver("configure-f7-target", m_.readByte(tub + 12), tub, configuredTub);
            if (configurePowerOnAidConfiguredTargetExperiment) {
                int configured = configuredTub;
                if (configured != 0) {
                    trace_.csp("SVC 43 Configure experiment: redirect bootstrap TU {:06X} power-on aid to configured TU {:06X}",
                               tub, configured);
                    tub = configured;
                }
            }
            if (deferConfigurePowerOnAid) {
                // A real twinax device cannot answer instantly; deferring to
                // the next all-tasks-waiting boundary is a deterministic
                // stand-in for that latency, with no host clock.
                pendingConfigurePowerOnTub_ = tub;
                trace_.csp("SVC 43 Configure success tail: power-on AID for TU {:06X} deferred to the next idle boundary "
                           "(device-latency experiment)",
                           tub);
            } else {
                deliverWorkStationControllerFunction(tub, 0xF7, true, true, "SVC 43 Configure success tail", false);
            }
        }
    }
    return ok;
}

// ---- traced disk access ----------------------------------------------------------

void As36ControlStorageProcessor::diskRead(long long sector, uint8_t* dst, const std::string& what)
{
    trace_.diskIo("csp read  sector {} for {}", sector, what);
    disk_.readSector(sector, dst);
}

void As36ControlStorageProcessor::diskWrite(long long sector, const uint8_t* src, const std::string& what)
{
    trace_.diskIo("csp write sector {} for {}", sector, what);
    disk_.writeSector(sector, src);
}

// ---- the ATR file, which belongs to the request block --------------------------------

// Every request block that exists gets a translation file when it is built:
// one is taken from the pool, stamped with the request block, and the
// handle is stored into rb+56..58.  "This block has no ATR file" is not a
// state the machine has.
void As36ControlStorageProcessor::createTranslationFile(int rb, const std::string& call)
{
    const AtrFile* p = atrFiles_.allocate(rb);
    m_.writeAddr24(rb + RequestBlock::kOffTranslationHandle, p->handle());
    trace_.csp("{}: request block {:04X} owns ATR file {:04X} (rb+56..58; request block build, IPL)", call, rb,
               p->handle());
}

void As36ControlStorageProcessor::releaseTranslationFile(int rb, const std::string& call)
{
    int handle = m_.readAddr24(rb + RequestBlock::kOffTranslationHandle);
    if (atrFiles_.free(handle, rb))
        trace_.csp("{}: ATR file {:04X} released by request block {:04X} (request block free)", call, handle, rb);
    else
        trace_.csp("{}: request block {:04X} has no ATR file of its own to release - rb+56..58 = {:04X} names one owned "
                   "by another block, or none. Nothing freed (request block free)",
                   call, rb, handle);
}

// The "A5 PATR" operation (SA21-9436 1-29, "Fast task switch for ATRs"):
// make a request block's ATR file the LIVE one.  The file is REPOINTED on
// every change of current block, never rebuilt; here the file is real
// registers, so the image is copied into them.  The mismatch arm has no
// decoded outcome: all 32 registers are left protected so a translated
// access stops rather than using another program's mapping.
void As36ControlStorageProcessor::selectTranslationFile(int rb, const std::string& call)
{
    int b = machine::MachineState::kAtrTaskGroup0;
    int handle = m_.readAddr24(rb + RequestBlock::kOffTranslationHandle);
    const AtrFile* p = atrFiles_.owned(handle, rb);
    if (p == nullptr) {
        for (int i = 0; i < kAtrCount; i++) m_.atr[b + i] = machine::MachineState::kAtrProtect;
        trace_.csp("{}: request block {:04X} does not own ATR file {:04X} - AtrFile[0x128] names another block, so the A/36 "
                   "host would make the live file NULL. No decoded behaviour follows that; all 32 "
                   "registers are left protected so a translated access stops rather than using someone else's mapping",
                   call, rb, handle);
        return;
    }
    for (int i = 0; i < kAtrCount; i++) m_.atr[b + i] = p->atr[i];
}

// ---- the dispatcher ------------------------------------------------------------------

// The ready list, keyed on tb+7: system queue 40, chain field ending at
// tb+35, with the caller's flags byte.
void As36ControlStorageProcessor::readyQueueInsert(int tb, uint8_t flags)
{
    queueOperation(GuestLowStorage::queueHeader(kTaskReadyQueue), tb, TaskBlock::kChainLastQueue40, flags);
}

// dispatchIfRequested, raiseStorageProtection and controlStorageTerminate
// are defined with the dispatcher in As36Dispatch.cpp.

// ---- member attribution -------------------------------------------------------------

// The program block a task is currently executing: tb+65 is its live
// request block, and rb+41 is that frame's program block.
int As36ControlStorageProcessor::activeProgramBlock(int taskBlock) const
{
    if (taskBlock == 0) return 0;
    auto& m = const_cast<machine::MachineState&>(m_);
    int rb = m.readAddr24(taskBlock + kTbRequestBlock);
    if (rb == 0) return 0;
    return m.readAddr24(rb + RequestBlock::kOffProgramBlock);
}

bool As36ControlStorageProcessor::tryProgramBlockMember(int programBlock, int iar, LoadedMember& member,
                                                        int& offset) const
{
    offset = 0;
    if (programBlock == 0) return false;
    auto it = memberByProgramBlock_.find(programBlock);
    if (it == memberByProgramBlock_.end()) return false;
    member = it->second;
    offset = iar - member.logicalBase;
    return true;
}

bool As36ControlStorageProcessor::tryActiveMember(int taskBlock, int iar, LoadedMember& member, int& offset) const
{
    return tryProgramBlockMember(activeProgramBlock(taskBlock), iar, member, offset);
}

std::string As36ControlStorageProcessor::describeActiveMember(int taskBlock, int iar) const
{
    LoadedMember m;
    int off;
    if (!tryActiveMember(taskBlock, iar, m, off)) return std::string();
    return fmt::format("{}+{:04X} (extent {}, pb {:04X})", m.name, off, m.extentSector, activeProgramBlock(taskBlock));
}

// The task description and the member at the MSP's IAR, for the machine's
// traces and dumps and for module-filtered breakpoints (`break member
// <name>`, `breakm`).  The member is resolved for the current task, so the
// hooks survive the load-0x1000 aliasing.
IControlProcessor::DiagnosticDescribers As36ControlStorageProcessor::diagnosticDescribers()
{
    DiagnosticDescribers d;
    d.srcState = [this] { return describeSrcState(); };
    d.checkState = [this] { return describeCheckState(); };
    d.activeMember = [this] { return describeActiveMember(currentTaskBlock(), m_.msp.iar); };
    d.activeMemberName = [this] {
        LoadedMember member;
        int offset;
        return tryActiveMember(currentTaskBlock(), m_.msp.iar, member, offset) ? member.name : std::string();
    };
    return d;
}

// The physical machine removes power after #CCPW has completed shutdown and
// entered its final three-byte wait: JC condition-on 87 back by its own
// length (F1 87 03). On an emulator there is no power-control switch to
// satisfy that loop, so interpreting it forever is observably a hang.
//
// Restrict recognition to the loaded #CCPW member and to the exact self-loop.
// The panic dump which established this boundary had #CCPW+03E5 at logical
// 13E5, but the member-relative offset is deliberately not part of the test:
// it may move between SSP builds while the terminal instruction does not.
bool As36ControlStorageProcessor::detectSystemPowerOff()
{
    if (systemPowerOffRequested_ || msp_ == nullptr || msp_->stopped()) return systemPowerOffRequested_;

    LoadedMember member;
    int offset = 0;
    const uint16_t iar = m_.msp.iar;
    if (!tryActiveMember(currentTaskBlock_, iar, member, offset) || member.name != "#CCPW") return false;

    int physical = 0;
    if (!m_.resolve(iar, m_.msp.pactIar, machine::MachineState::kAtrTaskGroup0, false, physical)) return false;
    if (!m_.inRange(physical, 3) || m_.readByte(physical) != InstructionSet::kJumpBackwardOpcode ||
        m_.readByte(physical + 1) != 0x87 || m_.readByte(physical + 2) != 0x03)
        return false;

    systemPowerOffRequested_ = true;
    const std::string reason = fmt::format(
        "system powered off by SSP at #CCPW+{:04X} (final power-control wait F1 87 03)", offset);
    trace_.csp("{}", reason);
    msp_->halt(reason);
    return true;
}

// One-line description of the current task and the module running at the
// live IAR, for the M36-SRC state dump.
std::string As36ControlStorageProcessor::describeSrcState() const
{
    int tb = currentTaskBlock_;
    if (tb == 0) return "no dispatched task";
    auto& m = const_cast<machine::MachineState&>(m_);
    int id = m.readHalf(tb + TaskBlock::kOffTaskId);
    int rb = m.readAddr24(tb + TaskBlock::kOffRequestBlock);
    int pb = rb == 0 ? 0 : m.readAddr24(rb + RequestBlock::kOffProgramBlock);
    std::string member = describeActiveMember(tb, m_.msp.iar);
    return fmt::format("task {:04X} (id {:04X}), request block {:06X}, program block {:06X}{}", tb, id, rb, pb,
                       !member.empty() ? ", " + member : std::string(" (no member at IAR)"));
}

// Freeze the guest control blocks whose contents explain a processor check.
std::string As36ControlStorageProcessor::describeCheckState() const
{
    auto& m = const_cast<machine::MachineState&>(m_);
    std::string s;
    int tb = currentTaskBlock_;
    if (tb == 0) return "check-control-blocks: no current task\n";

    auto appendRange = [&](const std::string& label, int address, int length) {
        if (address < 0 || address >= m.backingBytes()) {
            s += fmt::format("{} {:06X}: outside main storage\n", label, address);
            return;
        }
        if (address + length > m.backingBytes()) length = m.backingBytes() - address;
        s += fmt::format("{} {:06X} ({} bytes)\n", label, address, length);
        for (int off = 0; off < length; off += 16) {
            s += fmt::format("  {:06X} ", address + off);
            for (int i = 0; i < 16 && off + i < length; i++) s += fmt::format(" {:02X}", m.readByte(address + off + i));
            s += "\n";
        }
    };

    appendRange("task-block", tb, 160);
    int rb = m.readAddr24(tb + TaskBlock::kOffRequestBlock);
    int depth = 0;
    while (rb != 0 && depth++ < 8) {
        int units = m.readByte(rb + RequestBlock::kOffLengthUnits);
        int bytes = std::max(64, std::min(units * GuestHeap::kGranularity, 4096));
        appendRange(depth == 1 ? "request-block" : "previous-request-block", rb, bytes);
        if (depth == 1) {
            int pb = m.readAddr24(rb + RequestBlock::kOffProgramBlock);
            if (pb != 0) appendRange("program-block", pb, 64);
        }
        rb = m.readAddr24(rb + RequestBlock::kOffPrevious);
    }

    int ws = m.readAddr24(tb + ControlBlock::kTaskWorkSpaceChain - 2);
    int guard = 0;
    while (ws != 0 && guard++ < 32) {
        uint16_t eye = m.readHalf(ws);
        int bytes = eye == GuestLowStorage::kEyeProgramBlock ? 64 : 48;
        appendRange("task-workspace", ws, bytes);
        ws = m.readAddr24(ws + ProgramBlock::kOffChainLink);
    }
    return s;
}

}  // namespace sim36::processors::controlstorage
