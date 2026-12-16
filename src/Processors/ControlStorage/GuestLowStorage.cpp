#include "Processors/ControlStorage/GuestLowStorage.h"

#include <fmt/format.h>

#include "Devices/WorkStationController.h"
#include "Storage/Ebcdic.h"

namespace sim36::processors::controlstorage {

const int GuestLowStorage::kAceAddresses[GuestLowStorage::kAceCount] =
    { 0x2C0, 0x2E0, 0x3C0, 0x3E0, 0x400, 0x420, 0x440, 0x4A0, 0x4C0, 0x4E0 };

const int GuestLowStorage::kDiskIobAddresses[GuestLowStorage::kDiskIobCount] =
    { 0x300, 0x330, 0x360, 0x500, 0x530, 0x560 };

const int GuestLowStorage::kTaskBlockQueueHeaders[GuestLowStorage::kTaskBlockQueueHeaderCount] = { 37, 39 };

namespace {

// The four ACEs the IPL gives a task-block pointer at ace+19.
const int kAcesPointingAtTaskBlock[] = { 0x3C0, 0x400, 0x440, 0x4E0 };

// Two halfword constants the IPL sets to -1 from one register.  0904 is
// verified against a storage dump of a running Advanced/36.
constexpr int kMinusOne0904 = 0x0904;
constexpr int kMinusOne3FFE = 0x3FFE;

// Host identity bytes; see GuestLowStorage::HostInfo.
constexpr int kHostModel08E2 = 0x08E2;         // ..08E4, three EBCDIC characters
constexpr int kHostFeatureHigh08E6 = 0x08E6;   // packed BCD, two digits
constexpr int kHostFeatureLow08E7 = 0x08E7;    // packed BCD, two digits
constexpr int kHostProcModel0A88 = 0x0A88;     // ..0A8A, three EBCDIC characters

// Unit definition table record header.
constexpr int kUdtL1 = 8;
constexpr int kUdtL2 = 9;
constexpr int kUdtL3 = 10;
constexpr int kUdtHeaderBytes = 11;

// Low-storage bytes the walk touches.  Every one is a displacement from the
// guest storage base + 0x800.
constexpr int kDeviceFlags080B = 0x080B;    // class 0x40 sets 0x9F here
constexpr int kCommFlags0820 = 0x0820;      // three bytes the comm arm ORs into
constexpr int kWsControllerFlags = 0x0849;  // |= the wkstn controller's configure[0]
constexpr int kDiskStorageSize = 0x084A;    // the system entry's configure[7]
constexpr int kWsPortCount = 0x084E;        // system-wide work-station port count
constexpr int kWsAddressableDevices = 0x084F; // usable positions across those ports
constexpr int kSystemCustomize1 = 0x0850;   // ...and its customize[0]
constexpr int kDiskUnitCount = 0x0851;      // one per device id A7
constexpr int kCommUnitTable = 0x086B;      // + 5n, five bytes of configure per unit
constexpr int kCommInterface086E = 0x086E;  // comm units 5..8, by interface code
constexpr int kCommInterface086F = 0x086F;  // comm units 1..4, by interface code
constexpr int kTapeUnitFlags = 0x086C;      // device id B1: 01 for unit 0, 02 for unit 1
constexpr int kSerialDigits = 0x0898;       // name[9..12] and name[13..14]
constexpr int kLanUnitTable = 0x0899;       // + 5n, five bytes of configure per unit
constexpr int kDeviceFlags08AF = 0x08AF;    // 02 from an interface-21 comm line
constexpr int kDeviceFlags08B0 = 0x08B0;    // 04 diskette absent, 08 LAN, 40 see below
constexpr int kDeviceFlags08B1 = 0x08B1;    // 10 class 0x40, 20 device id B2
constexpr int kDeviceFlags08B2 = 0x08B2;    // 80 class 0x40, 40 class 0xC0
constexpr int kDeviceFlags08B6 = 0x08B6;    // 08 when BOTH id-B1 units are present
constexpr int kDeviceFlags08BC = 0x08BC;    // 02 and 08
constexpr int kSystemCustomize1Copy = 0x08BD;
constexpr int kSerialPrefix = 0x08BF;       // name[5..8]
constexpr int kMaxDevices08C3 = 0x08C3;     // ..08C6, the controllers' device counts
constexpr int kLanUnit7Configure = 0x08DB;  // ..08DF
constexpr int kPersonality08E0 = 0x08E0;    // bit 0x80 when the machine is NOT a /36
constexpr int kLanguageId = 0x097F;         // ..0980
constexpr int kDiskAddressSlots = 0x0A7B;   // 0A7B / 0A7E / 0A81, three bytes each

// csipl's unit-bit table: at c1831db8..c1831dcc the IPL builds the
// doubleword 80 40 20 10 08 04 02 01 and stores it at r1+104, so the
// comm and LAN arms' "stack[103 + unit]" is 0x80 >> (unit - 1) for units
// 1..8.  Unit 0 reads r1+103, which only the class-C0 arm writes (a
// controller lookup input), and units above 8 read past the table: neither
// value is established, so both are taken as no bit.
uint8_t unitBit(uint8_t unit)
{
    return unit >= 1 && unit <= 8 ? static_cast<uint8_t>(0x80 >> (unit - 1)) : static_cast<uint8_t>(0);
}

}  // namespace

// One record, in the three-pointers-and-a-length form the IPL sets up.  Each
// area pointer is left absent (-1) when its length field is zero, which is
// why an arm that reads a field of an area a record does not have would
// fault on the real machine as well.
struct GuestLowStorage::UdtRecord {
    const uint8_t* table = nullptr;
    int tableLength = 0;
    int offset = 0, length = 0;
    uint8_t id = 0, cls = 0, unit = 0;
    int customize = -1, configure = -1, name = -1;   // absolute, or -1 when absent

    uint8_t head(int i) const { return table[offset + i]; }

    // A byte of one of the three areas.  The IPL does not length-check these -
    // it reads straight on into the next record's bytes, because the whole
    // table is one 4 KB buffer - so the only bound applied here is the
    // buffer's.
    uint8_t field(int area, int i) const
    {
        if (area < 0) return 0;
        int at = area + i;
        return at >= 0 && at < tableLength ? table[at] : static_cast<uint8_t>(0);
    }
};

// The IPL decides its record length as 11 + L1 + L2 + L3 and terminates on a
// zero device id.
int GuestLowStorage::recordLength(const uint8_t* udt, int off)
{
    return kUdtHeaderBytes + udt[off + kUdtL1] + udt[off + kUdtL2] + udt[off + kUdtL3];
}

void GuestLowStorage::orByte(machine::MachineState& m, int addr, uint8_t bits)
{
    m.writeByte(addr, static_cast<uint8_t>(m.readByte(addr) | bits));
}

void GuestLowStorage::andNot(machine::MachineState& m, int addr, uint8_t bits)
{
    m.writeByte(addr, static_cast<uint8_t>(m.readByte(addr) & ~bits));
}

// Three EBCDIC characters, space-padded, as the hardware holds them.
// F1 F5 F0 is "150" in code page 500.
void GuestLowStorage::writeEbcdic3(machine::MachineState& m, int at, const std::string& s)
{
    std::string padded = s;
    while (padded.size() < 3) padded.push_back(' ');
    padded = padded.substr(0, 3);
    std::vector<uint8_t> b = storage::Ebcdic::fromAscii(padded, storage::Ebcdic::CodePage::Cp500);
    for (int i = 0; i < 3; i++) m.writeByte(at + i, i < static_cast<int>(b.size()) ? b[i] : 0x40);
}

// Seven bytes of host machine identity.  Two of the three fields are EBCDIC
// text; only 08E6/08E7 is packed BCD.  Nothing in the IPL reads any of the
// seven, so they change no behaviour; 08E5 is not written because nothing
// stores it.
void GuestLowStorage::setHostProcessorInfo(machine::MachineState& m, monitor::Tracer& trace, const HostInfo& host)
{
    if (!host.present) {
        trace.csp("host processor info: not written - this machine type has no host processor, so "
                  "08E2..08E7 and 0A88..0A8A stay zero");
        return;
    }
    writeEbcdic3(m, kHostModel08E2, host.model);
    m.writeByte(kHostFeatureHigh08E6, static_cast<uint8_t>((host.processorFeature >> 8) & 0xFF));
    m.writeByte(kHostFeatureLow08E7, static_cast<uint8_t>(host.processorFeature & 0xFF));
    writeEbcdic3(m, kHostProcModel0A88, host.processorModel);
    trace.csp("host processor info: 08E2..08E4 = \"{}\", 08E6/08E7 = {:04X} packed BCD, "
              "0A88..0A8A = \"{}\" (setHostProcessorInfo c180fc90; measured by DUMP MAIN "
              "on a running A/36). 08E5 is not written - nothing stores it.",
              host.model, host.processorFeature, host.processorModel);
}

bool GuestLowStorage::build(machine::MachineState& m, monitor::Tracer& trace, int volumeSectors,
                            const HostInfo& host, uint8_t systemCustomize1, int mainStorageKb,
                            std::string& error)
{
    error.clear();
    setHostProcessorInfo(m, trace, host);

    // This is pre-UDT configuration, not a reload workaround.  Real hardware
    // obtains the byte during system configuration before SSP generation can
    // run.  buildFromUnitDefinitionTable() follows this call and overwrites
    // the seed from an installed volume (for example, SSP 7.5 supplies 89).
    m.writeByte(kSystemCustomize1, systemCustomize1);
    m.writeByte(kSystemCustomize1Copy, systemCustomize1);
    trace.csp("low storage: 0850 and 08BD = {:02X}, model-derived system customize seed; a disk UDT system entry "
              "overrides both",
              systemCustomize1);

    // This is a capability of the live emulator controller, not an inventory
    // of stations in the machine definition.  The UDT controller record below
    // refreshes it; seeding it here also keeps the value available if a
    // malformed, nonblank third-party UDT omits that record.
    m.writeByte(kMaxDevices08C3,
                static_cast<uint8_t>(devices::WorkStationController::kMaxDevices));
    trace.csp("low storage: {:04X} = {} - emulator work-station controller maximum capacity, "
              "independent of the number of configured stations",
              kMaxDevices08C3, devices::WorkStationController::kMaxDevices);

    // One register holding -1 is stored as a halfword to BOTH guest 0x0904
    // and guest 0x3FFE.  A storage dump of a running Advanced/36 reads FF FF
    // at 0904; a zero field looks like an absent one, which is exactly the
    // failure this whole exercise exists to stop.
    m.writeHalf(kMinusOne0904, 0xFFFF);
    m.writeHalf(kMinusOne3FFE, 0xFFFF);
    trace.csp("low storage: 0904 and 3FFE = FFFF (csipl c18316f8/c18316fc, r20 = -1 "
              "from c18316d0; 0904 verified against a DUMP MAIN on real hardware)");

    for (int ace : kAceAddresses) m.writeHalf(ace, kEyeAce);

    for (int ace : kAcesPointingAtTaskBlock) m.writeAddr24(ace + kAceTaskBlockPointer, kTaskBlock);

    for (int iob : kDiskIobAddresses) m.writeHalf(iob, kEyeDiskIob);

    m.writeHalf(kSystemBlock, kEyeSystemBlock);
    m.writeHalf(kTaskBlock, kEyeTaskBlock);

    for (int n : kTaskBlockQueueHeaders) m.writeAddr24(queueHeader(n), kTaskBlock);

    // The main-storage size block.  csipl writes 0x1000 pages (8192K) as a
    // literal on every Advanced/36; a System/36 system unit's IPL describes
    // the storage installed.  The derived fields are written as the
    // derivation rather than as their answer.
    const int pages = mainStorageKb / kStoragePageKb;
    m.writeByte(kMainStorageBlockStart, 0x10);
    m.writeHalf(kMainStoragePagesCopy, static_cast<uint16_t>(pages));
    m.writeHalf(kMainStoragePages, m.readHalf(kMainStoragePagesCopy));
    m.writeHalf(kMainStoragePagesSaved, m.readHalf(kMainStoragePages));
    m.writeHalf(kUserAreaPages, static_cast<uint16_t>(m.readHalf(kMainStoragePagesCopy) - kSystemAreaPages));
    m.writeByte(0x084B, 0x07);
    m.writeByte(0x084C, 0x05);
    // CNFIGSSP validates a proposed master configuration against these two
    // hardware capability bytes.  A real machine's native configuration
    // layer supplies them before the SSP program runs.  Leaving both zero is
    // not an absence marker: CNFIGSSP treats the zero port count as wrapped
    // 16 (maximum port 15), but the zero device count literally as none.
    // Advertise the emulator's complete 8-by-7 address grid.
    m.writeByte(kWsPortCount,
                static_cast<uint8_t>(devices::WorkStationController::kPortCount));
    m.writeByte(kWsAddressableDevices,
                static_cast<uint8_t>(devices::WorkStationController::kAddressableDevices));
    trace.csp("low storage: main-storage size block 0840..0846, 084B, 084C, 0852 "
              "(csipl c1831764) - 0841/0843 = {:04X} ({}K), 0845 = {:04X}; "
              "084E/084F = {}/{} work-station ports/addressable devices",
              m.readHalf(kMainStoragePages), mainStorageKb, m.readHalf(kUserAreaPages),
              devices::WorkStationController::kPortCount,
              devices::WorkStationController::kAddressableDevices);

    // The IPL region's end is a literal 8191; the fixed disk's end is the
    // EXCLUSIVE 1-based end, not the count or last physical sector: a real
    // machine publishes 0C8001 for a 0C8000-sector medium.  SSP proves the
    // convention when it subtracts the IPL-region end 001FFF: the resulting
    // sector count must be divisible into ten-sector blocks, and publishing
    // the raw image count instead yields the guest's own SYS-2848 "Number of
    // blocks on drive is not a multiple of 10".
    m.writeAddr24(kTransientRegionEnd, kTransientRegionLastSector);
    // Only three bytes of the end are stored.  Refuse silent wrap at the
    // representable boundary; ordinary images are much smaller than this.
    if (volumeSectors < 0 || volumeSectors >= 0xFFFFFF) {
        error = fmt::format("a fixed-disk volume of {} sectors is too large: low storage holds its exclusive end in "
                            "24 bits, so the volume must have 0 to {} sectors",
                            volumeSectors, 0xFFFFFE);
        return false;
    }
    int fixedDiskExclusiveEnd = volumeSectors + 1;
    m.writeAddr24(kFixedDiskEnd, fixedDiskExclusiveEnd);
    trace.csp("low storage: setfd - {:04X} = {} (IPL region end, a literal), "
              "{:04X} = {} (fixed disk exclusive 1-based end = "
              "{} image sectors + 1)",
              kTransientRegionEnd, kTransientRegionLastSector,
              kFixedDiskEnd, fixedDiskExclusiveEnd, volumeSectors);

    trace.csp("low storage: {} ACEs {:03X}-{:03X}, {} disk IOBs {:03X}-{:03X}, "
              "system block {:04X}, task block {:03X}",
              kAceCount, kAceAddresses[0], kAceAddresses[kAceCount - 1],
              kDiskIobCount, kDiskIobAddresses[0], kDiskIobAddresses[kDiskIobCount - 1],
              kSystemBlock, kTaskBlock);

    trace.csp("low storage: queue headers {} and {} = task block {:03X}",
              kTaskBlockQueueHeaders[0], kTaskBlockQueueHeaders[1], kTaskBlock);

    // Say what is NOT built, so a failure downstream is attributable.
    //
    // Queue headers 50, 34 and 53 - the ones phase 1 reads through SVC 0F -
    // are deliberately NOT built: the IPL initialises 37, 39 and 46 and
    // nothing else, so a zero header is what phase 1 is supposed to see at
    // this point.  Queue 50 is the program-block hash chain a transfer
    // searches, legitimately empty before the first transfer.
    //
    // Queue header 46's "QH" blocks are the task work area queue and are
    // built on demand by the control storage processor's task work area
    // code, so that a caller which has already put its own chain at 0x0BB9
    // keeps it - exactly the condition the IPL's own build is under.
    trace.csp("low storage: the 0x2000/0x4000 region sentinels, ace+5 and the "
              "error recovery blocks are NOT built - csipl's writes for them are "
              "mapped but their contents are only partly read. Queue header 46's "
              "\"QH\" blocks are the task work area queue and are built on first use");
    return true;
}

// ====================================================================
// The unit definition table walk
// ====================================================================
//
// The IPL reads the UDT into guest 0x1000 (16 sectors from 1-based 27) and
// walks it, dispatching on the device id and - for one id - on the device
// class.  What follows is that walk, transcribed.

bool GuestLowStorage::isEmulatorUnitDefinitionTable(const uint8_t* udt, int length)
{
    if (length < kUdtPersistedBytes) return false;
    // The communications lines are configuration, so a table that differs
    // from ours only in its line records is still ours.  Any identity will
    // do for the template: the comparison skips that byte.
    const std::vector<uint8_t> table = withoutCommLines(std::vector<uint8_t>(udt, udt + length));
    const std::vector<uint8_t> generated =
        withoutCommLines(synthesizeUnitDefinitionTable(0));
    if (generated.size() < static_cast<std::size_t>(kUdtPersistedBytes)) return false;
    for (int i = 0; i < kUdtPersistedBytes; i++)
        if (i != kUdtSystemCustomize1 && table[static_cast<std::size_t>(i)] != generated[static_cast<std::size_t>(i)])
            return false;
    return true;
}

// A communications line record.  NuComm::buildUdtEntry (c1837910) copies
// a 37-byte template out of SLIC's TOC and patches it; the TOC is not
// relocated in the decoded image, so the template's own bytes are known only
// from the records a running Advanced/36 wrote ("2609 COMM CMN01" and
// "CMN02" in its power-on UDT).  Each field below names which of the two it
// comes from.
std::vector<uint8_t> GuestLowStorage::commLineRecord(int line)
{
    std::vector<uint8_t> r(kCommRecordBytes, 0);
    // Header.
    r[0] = kCommDeviceId;           // template; csipl's comm arm takes ids 80..82 (c1831f30..c1831f3c)
    r[1] = 0xFF;                    // class: template, as observed
    // (line + 3) * 16: c1837948 ADDI 5,29,3 / c1837954 RLDICR x16 /
    // c1837980 STB 3,2(4).  Lines 1 and 2 read 40 and 50 on real hardware.
    r[2] = static_cast<uint8_t>((line + 3) << 4);
    // Template 01, as observed.  buildUdtEntry stores 03 here for interface
    // code 21 and 04 for 35 (c18379a0..c18379d0); EC keeps the template's.
    r[3] = 0x01;
    r[4] = static_cast<uint8_t>(line);   // unit address = line: c18379d8 STB 29,4(5)
    // +5..+7 zero, as observed.
    r[8] = 1;                       // L1 customize length  } the record is 11 + 1 + 5 + 20 = 37 bytes,
    r[9] = 5;                       // L2 configure length  } which is buildUdtEntry's own advance of
    r[10] = 20;                     // L3 name length       } the table pointer (c1837acc ADDI 30,5,37)
    // customize[0]: template, as observed.  Nothing in csipl reads it.
    r[11] = 0x68;
    // configure[0..4] -> low storage 086B + 5n (csipl c1831f40).
    r[12] = 0x01;                   // configure[0]: template, as observed
    r[13] = 0x4A;                   // configure[1]: template, as observed
    // configure[2]: the port's interface code, NuPersistHostIoDev byte +17
    // (c1837ce4 -> c18379e0 STB 3,14(4)).  EC on the observed 2609 lines;
    // csipl files it as a line bit in 086F (c1831fc0..c1832494), and SSP's
    // STATUS COMM reports that line's hardware configuration as EIA/CCITT.
    r[14] = kCommInterfaceEia232;
    // configure[3]: 20 when NuMach::queryWorldTrade (c18379ec..c1837a08),
    // OR the persisted device code's low three bits (c1837a28..c1837a38).
    // A domestic machine with device code 0, as observed: 00.
    r[15] = 0x00;
    r[16] = 0x15;                   // configure[4]: template, as observed
    // Name: the device type at +17 (NuDev::getDeviceType, c1837a70), the
    // template's " COMM " at +21 and the S/36 device name at +27
    // (NuDev::getS36DeviceName, c1837aa8), ten characters, blank padded.
    std::string name = fmt::format("2609 COMM CMN{:02d}", line);
    name.resize(20, ' ');
    std::vector<uint8_t> e = storage::Ebcdic::fromAscii(name, storage::Ebcdic::CodePage::Cp500);
    std::copy(e.begin(), e.end(), r.begin() + 17);
    return r;
}

std::vector<uint8_t> GuestLowStorage::withoutCommLines(const std::vector<uint8_t>& udt)
{
    std::vector<uint8_t> out;
    out.reserve(udt.size());
    std::size_t off = 0;
    const std::size_t size = udt.size();
    while (off + kUdtHeaderBytes <= size && udt[off + kUdtDeviceId] != 0) {
        std::size_t length = static_cast<std::size_t>(recordLength(udt.data(), static_cast<int>(off)));
        if (off + length > size) break;
        uint8_t id = udt[off + kUdtDeviceId];
        if (id < 0x80 || id > 0x82)
            out.insert(out.end(), udt.begin() + static_cast<std::ptrdiff_t>(off),
                       udt.begin() + static_cast<std::ptrdiff_t>(off + length));
        off += length;
    }
    out.resize(size, 0);
    return out;
}

std::vector<uint8_t> GuestLowStorage::replaceCommLines(const std::vector<uint8_t>& udt,
                                                       const std::vector<int>& commLines)
{
    std::vector<uint8_t> base = withoutCommLines(udt);
    if (base.size() < kUdtHeaderBytes || base[kUdtDeviceId] == 0) return {};
    std::size_t first = static_cast<std::size_t>(recordLength(base.data(), 0));
    std::size_t used = 0;
    while (used + kUdtHeaderBytes <= base.size() && base[used + kUdtDeviceId] != 0)
        used += static_cast<std::size_t>(recordLength(base.data(), static_cast<int>(used)));
    std::vector<uint8_t> lines;
    for (int line : commLines) {
        std::vector<uint8_t> r = commLineRecord(line);
        lines.insert(lines.end(), r.begin(), r.end());
    }
    // The terminator's zero device id must stay inside the persisted part.
    if (used + lines.size() + 1 > static_cast<std::size_t>(kUdtPersistedBytes)) return {};
    std::vector<uint8_t> out(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(used));
    out.insert(out.begin() + static_cast<std::ptrdiff_t>(first), lines.begin(), lines.end());
    out.resize(udt.size(), 0);
    return out;
}

std::vector<int> GuestLowStorage::commLinesDeclared(const std::vector<uint8_t>& udt)
{
    std::vector<int> lines;
    std::size_t off = 0;
    const std::size_t size = udt.size();
    while (off + kUdtHeaderBytes <= size && udt[off + kUdtDeviceId] != 0) {
        std::size_t length = static_cast<std::size_t>(recordLength(udt.data(), static_cast<int>(off)));
        uint8_t id = udt[off + kUdtDeviceId];
        if (id >= 0x80 && id <= 0x82) lines.push_back(udt[off + kUdtUnit]);
        off += length;
    }
    return lines;
}

std::vector<uint8_t> GuestLowStorage::synthesizeUnitDefinitionTable(uint8_t systemCustomize1,
                                                                    const std::vector<int>& commLines)
{
    // These records are the power-on descriptions of hardware SIM/36 really
    // implements: system, work-station controller, fixed disk, diskette,
    // tape, system console and the Advanced/36 ELCA controller.  Record
    // layouts and fixed fields are taken byte-for-byte from an Advanced/36
    // UDT; only the model-derived system customize byte is variable.
    std::vector<uint8_t> udt(4096, 0);
    std::vector<uint8_t> records = {
        0x01,0xFF,0xFF,0xFF,0xFF,0x00,0x01,0x00,0x01,0x26,0x0F,0x89,0x10,0x80,0x10,0x00,
        0x00,0x00,0xA7,0x31,0x80,0xD2,0xC2,0x00,0xEA,0x30,0x00,0x00,0x00,0x00,0x00,0x00,
        0x00,0x00,0x00,0x00,0x00,0x41,0x00,0x0A,0x00,0x1B,0x00,0x00,0x00,0x00,0x00,0x00,
        0x00,0x00,0xE2,0x61,0xF3,0xF6,0x40,0xE2,0xD5,0x61,0xF1,0xF0,0xF5,0xF9,0xF0,0xD4,0xC7,

        0x61,0xC0,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x0A,0x02,0x1A,0x0A,0x10,0x00,0xA8,0xA6,
        0xA7,0x0F,0x09,0x00,0x00,0x45,0x00,0xF0,0xF0,0xF0,0xF0,0x40,0xE6,0xD2,0xE2,0xE3,
        0xD5,0x40,0xC3,0xE3,0xD3,0xD9,0x40,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,

        0xA7,0xFE,0xB0,0x01,0x01,0x64,0x01,0x80,0x02,0x0A,0x14,0x41,0x4C,0x00,0x00,0x00,
        0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xF6,0xF6,0xF0,0xF6,0x40,0xC4,0xC9,0xE2,0xD2,
        0x40,0xC4,0xC4,0xF0,0xF0,0xF8,0x40,0x40,0x40,0x40,0x40,

        0xD2,0xFF,0xB0,0x06,0x01,0x00,0x00,0x00,0x00,0x01,0x18,0x80,0xF9,0xF3,0xF3,0xF1,
        0x40,0xC4,0xC9,0xE2,0xD2,0xC5,0xE3,0xE3,0xC5,0x40,0xC4,0xD2,0xE3,0xF0,0xF1,0x40,
        0x40,0x40,0x40,0x40,

        0xB2,0xFF,0xB0,0x02,0x10,0x00,0x00,0x00,0x02,0x01,0x14,0x00,0x00,0x03,0xF6,0xF3,
        0xF8,0xF0,0x40,0xE3,0xC1,0xD7,0xC5,0x40,0xE3,0xC1,0xD7,0xF0,0xF1,0x40,0x40,0x40,
        0x40,0x40,

        0xC2,0xC0,0xC0,0xFF,0x00,0x00,0x00,0x00,0x00,0x02,0x1E,0x10,0x00,0xF3,0xF4,0xF8,
        0xF7,0x40,0xE2,0xE8,0xE2,0xE3,0xC5,0xD4,0x40,0xC3,0xD6,0xD5,0xE2,0xD6,0xD3,0xC5,
        0x40,0xC4,0xE2,0xD7,0xF0,0xF1,0xF6,0x40,0x40,0x40,0x40,

        0x61,0x40,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0x02,0x0F,0x10,0x00,0xC5,0xD3,0xC3,
        0xC1,0x40,0xC3,0xD6,0xD5,0xE3,0xD9,0xD6,0xD3,0xD3,0xC5,0xD9
    };
    records[11] = systemCustomize1;
    // Communications lines follow the system entry, as NuMach::powerOn
    // builds them ahead of the controllers' records on a real machine.  The
    // walk does not depend on the order.
    constexpr std::size_t kSystemEntryBytes = 65;
    std::vector<uint8_t> lines;
    for (int line : commLines) {
        std::vector<uint8_t> r = commLineRecord(line);
        lines.insert(lines.end(), r.begin(), r.end());
    }
    records.insert(records.begin() + static_cast<std::ptrdiff_t>(kSystemEntryBytes), lines.begin(), lines.end());
    std::copy(records.begin(), records.end(), udt.begin());
    return udt;
}

void GuestLowStorage::walkUnitDefinitionTable(machine::MachineState& m, monitor::Tracer& trace,
                                              const uint8_t* udt, int udtLength, bool hostedM36)
{
    // Immediately before the loop: assume no diskette.  The device id D2 arm
    // is the only thing that clears it again.
    orByte(m, kDeviceFlags08B0, 0x04);
    trace.csp("UDT: 08B0 |= 04 before the walk (c1831dd0) - \"no diskette\", "
              "cleared again by the device id D2 arm");

    int off = 0, n = 0;
    while (off + kUdtHeaderBytes <= udtLength && udt[off + kUdtDeviceId] != 0) {
        UdtRecord r;
        r.table = udt;
        r.tableLength = udtLength;
        r.offset = off;
        r.id = udt[off + kUdtDeviceId];
        r.cls = udt[off + kUdtClass];
        r.unit = udt[off + kUdtUnit];
        r.length = recordLength(udt, off);
        r.customize = udt[off + kUdtL1] != 0 ? off + kUdtHeaderBytes : -1;
        r.configure = udt[off + kUdtL2] != 0 ? off + kUdtHeaderBytes + udt[off + kUdtL1] : -1;
        r.name = udt[off + kUdtL3] != 0
            ? off + kUdtHeaderBytes + udt[off + kUdtL1] + udt[off + kUdtL2] : -1;

        n++;
        dispatch(m, trace, r, n, hostedM36);

        if (r.length <= 0) break;             // a malformed record; the IPL would spin
        off += r.length;
    }

    trace.csp("UDT: {} record(s) walked, {} bytes, terminator at +{}", n, off, off);
}

// The device id dispatch, which is a comparison tree and not a table until it
// reaches ids A7..B2.  Transcribed branch for branch, including the ids that
// fall through to "advance and ignore" - those are as much a finding as the
// arms are.
void GuestLowStorage::dispatch(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n,
                               bool hostedM36)
{
    // Ids outside 1..210 are ignored.
    if (static_cast<unsigned>(r.id - 1) > 209) { ignore(trace, r, n, "device id is outside 1..210"); return; }

    if (r.id == 0x75) { lanArm(m, trace, r, n); return; }

    if (r.id > 0x75) {
        if (r.id >= 0xA7) {
            // Ids A7..B2 index a jump table.
            if (r.id <= 0xB2) { jumpTable(m, trace, r, n); return; }
            if (r.id < 0xD2) { ignore(trace, r, n, "B3..D1 have no arm"); return; }
            // Id D2: a diskette is present after all.
            andNot(m, kDeviceFlags08B0, 0x04);
            arm(trace, r, n, "diskette (c1832008)", "08B0 &= ~04");
            return;
        }
        if (r.id < 0x80 || r.id > 0x82) {
            ignore(trace, r, n, "76..7F and 83..A6 have no arm");
            return;
        }
        commArm(m, trace, r, n);
        return;
    }

    if (r.id == 0x61) { classDispatch(m, trace, r, n); return; }

    if (r.id > 0x61) {
        // Only id 71 does anything; 72, 73 and 74 are tested and rejected one
        // at a time, which is why they are worth recording.
        if (r.id != 0x71) { ignore(trace, r, n, "62..70 and 72..74 have no arm"); return; }
        orByte(m, kDeviceFlags08B0, 0x08);
        arm(trace, r, n, "device id 71 (c1831f14)", "08B0 |= 08");
        return;
    }

    if (r.id > 1) { ignore(trace, r, n, "02..60 have no arm"); return; }

    systemEntryArm(m, trace, r, n, hostedM36);
}

// The system entry, device id 01.  Six fields out of the record and one
// conditional flag.
void GuestLowStorage::systemEntryArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n,
                                     bool hostedM36)
{
    uint8_t customize1 = r.field(r.customize, 0);
    m.writeByte(kSystemCustomize1, customize1);
    m.writeByte(kSystemCustomize1Copy, customize1);

    // 08E0 bit 80 is set when the machine is NOT a plain physical System/36
    // personality but the hosted one; it does not ask what instruction set
    // the guest executes.  Every capture of a running Advanced/36 has the
    // bit set; a 5360, 5362, 5363 or 5364 has no host and leaves it clear.
    if (hostedM36) {
        m.writeByte(kPersonality08E0, static_cast<uint8_t>(m.readByte(kPersonality08E0) | 0x80));
        trace.csp("UDT: 08E0 bit 80 set - Advanced/36 hosted-M36 personality "
                  "(csipl / NuMach::is36Pers)");
    } else {
        trace.csp("UDT: 08E0 bit 80 left clear - the machine model is a System/36 system unit, not a "
                  "hosted M36 (csipl / NuMach::is36Pers)");
    }

    // The serial number, out of the name field.  "S/36 SN/10590MG" splits as
    // name[5..8] -> 08BF, name[9..12] -> 0898, name[13..14] -> 089C.
    for (int i = 0; i < 4; i++) m.writeByte(kSerialPrefix + i, r.field(r.name, 5 + i));
    for (int i = 0; i < 4; i++) m.writeByte(kSerialDigits + i, r.field(r.name, 9 + i));
    for (int i = 0; i < 2; i++) m.writeByte(kSerialDigits + 4 + i, r.field(r.name, 13 + i));

    uint8_t diskSize = r.field(r.configure, 7);
    m.writeByte(kDiskStorageSize, diskSize);

    // Configure byte 8 bit 0x20 - NOT the class byte - gates 08B0 bit 40,
    // which phase 1 branches on.
    uint8_t configure8 = r.field(r.configure, 8);
    bool bit40 = (configure8 & 0x20) != 0;
    if (bit40) orByte(m, kDeviceFlags08B0, 0x40);

    arm(trace, r, n, "system entry (c1831e68)",
        fmt::format("0850=08BD={:02X}, 084A={:02X}, 08BF..08C2={}, "
                    "0898..089D={}, configure[8]={:02X} -> 08B0 bit 40 {}",
                    customize1, diskSize,
                    hex(r, r.name, 5, 4), hex(r, r.name, 9, 6), configure8,
                    bit40 ? "SET" : "clear"));
}

// The class dispatch, reached for device id 61 and for no other id.  The
// 3487 SYSTEM CONSOLE on a typical volume carries class C0 but device id C2,
// and C2 is rejected before this - so it never reaches this dispatch.
void GuestLowStorage::classDispatch(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    switch (r.cls) {
    case 0x40:
        // Three flag bytes and nothing out of the record.
        orByte(m, kDeviceFlags08B2, 0x80);
        orByte(m, kDeviceFlags08B1, 0x10);
        orByte(m, kDeviceFlags080B, 0x9F);
        arm(trace, r, n, "class 40 (c18321c4)", "08B2 |= 80, 08B1 |= 10, 080B |= 9F");
        return;

    case 0xC0: controllerClassArm(m, trace, r, n); return;

    // Three arms whose whole content is a controller lookup and its device
    // count into 08C4, 08C5 and 08C6, plus one flag bit on the first.
    case 0x90:
        orByte(m, kWsControllerFlags, 0x20);
        arm(trace, r, n, "class 90 (c183232c)", "0849 |= 20");
        skipMaxDevices(trace, kMaxDevices08C3 + 1);
        return;
    case 0xA0:
        arm(trace, r, n, "class A0 (c183236c)", "nothing but the byte below");
        skipMaxDevices(trace, kMaxDevices08C3 + 2);
        return;
    case 0xB0:
        arm(trace, r, n, "class B0 (c183239c)", "nothing but the byte below");
        skipMaxDevices(trace, kMaxDevices08C3 + 3);
        return;

    default:
        ignore(trace, r, n, fmt::format("device id 61 class {:02X} matches none of 40/C0/90/A0/B0", r.cls));
        return;
    }
}

// Class C0: the work station controller.  Its customize byte 1 is a language
// id, put through a substitution table before it lands at guest 0x097F and
// is tested for a right-to-left language.
void GuestLowStorage::controllerClassArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    uint8_t customize1 = r.field(r.customize, 1);
    uint8_t language = mapLanguageId(customize1);
    m.writeByte(kLanguageId, language);
    m.writeByte(kLanguageId + 1, r.field(r.customize, 2));

    uint8_t configure0 = r.field(r.configure, 0);
    orByte(m, kWsControllerFlags, configure0);

    // The right-to-left test is four compares and nothing else: 36, 37, 38
    // and 98.
    bool rtl = language == 36 || language == 37 || language == 38 || language == 98;
    if (rtl) orByte(m, kWsControllerFlags, 0x02);

    orByte(m, kDeviceFlags08B2, 0x40);

    arm(trace, r, n, "class C0, work station controller (c18321f8)",
        fmt::format("097F={:02X} (customize[1]={:02X}), 0980={:02X}, "
                    "0849 |= {:02X}{}, 08B2 |= 40",
                    language, customize1, r.field(r.customize, 2), configure0,
                    rtl ? " | 02 (right-to-left language)" : ""));

    // Refresh 0x08C3 with the work-station controller's capacity.  build()
    // already seeds it so the capacity does not depend on this UDT record
    // being present.  MSIPL phase 2 tests 08C3, 08C4, 08C5 and 08C6 in turn
    // to pick the controller base it subtracts from a unit address; a
    // NON-zero 08C3 leaves the base at zero, while a zero one falls through
    // to 0x08 and then 0x88, which makes every station's Configure New Work
    // Stations record fail with reason 3.  08C4/08C5/08C6 stay unwritten:
    // their arms are classes 90, A0 and B0, controllers this emulator has no
    // device count for.
    m.writeByte(kMaxDevices08C3,
                static_cast<uint8_t>(devices::WorkStationController::kMaxDevices));
    trace.csp("UDT: {:04X} = {} - NuController::getMaxDevices for the work station "
              "controller (c1832318). Phase 2 tests it at logical 1DCB/1DF3 to choose "
              "the controller base it subtracts from a unit address; zero here selects "
              "0x88 and makes every station's Configure record fail cnfws reason 3.",
              kMaxDevices08C3, devices::WorkStationController::kMaxDevices);
}

// Six substitutions and a default.
uint8_t GuestLowStorage::mapLanguageId(uint8_t id)
{
    switch (id) {
    case 23: return 32;
    case 64: return 16;
    case 65: case 71: return 34;
    case 66: case 72: return 54;
    case 70: return 147;
    case 151: return 160;
    default: return id;
    }
}

// The LAN / token ring arm, device id 75.  Units 1 and 2 get a five-byte slot
// in the table at 0x0899 + 5n; unit 7 gets a fixed one at 0x08DB; every other
// unit address falls through and is ignored.
void GuestLowStorage::lanArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    if (r.unit == 7) {
        for (int i = 0; i < 5; i++) m.writeByte(kLanUnit7Configure + i, r.field(r.configure, i));
        orByte(m, kCommUnitTable, 0x01);
        orByte(m, kDeviceFlags08B0, 0x08);
        arm(trace, r, n, "LAN unit 7 (c1832450)",
            fmt::format("08DB..08DF={}, 086B |= 01, 08B0 |= 08", hex(r, r.configure, 0, 5)));
        return;
    }

    if (r.unit != 1 && r.unit != 2) {
        ignore(trace, r, n, fmt::format("LAN unit address {:02X} is none of 1, 2 or 7", r.unit));
        return;
    }

    int slot = kLanUnitTable + 5 * r.unit;
    for (int i = 0; i < 5; i++) m.writeByte(slot + i, r.field(r.configure, i));
    uint8_t bit = unitBit(r.unit);
    orByte(m, kCommUnitTable, bit);
    orByte(m, kDeviceFlags08B0, 0x08);
    arm(trace, r, n, "LAN unit 1/2 (c18323fc)",
        fmt::format("{:04X}..{:04X}={}, 086B |= {:02X} (unit bit, c1832428), 08B0 |= 08",
                    slot, slot + 4, hex(r, r.configure, 0, 5), bit));
}

// The communications arm, device ids 80..82 (csipl c1831f40..c1831fe8).
//
// - configure[0..4] go to the per-unit slot at 0x086B + 5n.
// - The unit's line bit is OR-ed into 0x0820, 0x0821 and 0x0822.
// - Then the line bit is filed once more, in 0x086F for units 1..4 or,
//   shifted left four, in 0x086E for units 5..8, according to configure[2]
//   (the line's interface code, NuComm::buildUdtEntry c1837984):
//     EC, 24, 35  the bit itself                            (c1832488)
//     21          the bit and the bit shifted right four,   (c1832498)
//                 and 0x08AF |= 02 when configure[0] & 02
//     AC          only the bit shifted right four           (c18324d0)
//     otherwise   nothing more.
void GuestLowStorage::commArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    int slot = kCommUnitTable + 5 * r.unit;
    for (int i = 0; i < 5; i++) m.writeByte(slot + i, r.field(r.configure, i));

    uint8_t bit = unitBit(r.unit);
    for (int i = 0; i < 3; i++) orByte(m, kCommFlags0820 + i, bit);

    // c1831fa4..c1831fbc: units above 4 use the high nibble of the byte
    // before.
    int interfaceByte = r.unit > 4 ? kCommInterface086E : kCommInterface086F;
    uint8_t interfaceBit = r.unit > 4 ? static_cast<uint8_t>((bit << 4) & 0xF0) : bit;
    uint8_t interfaceCode = r.field(r.configure, 2);
    uint8_t filed = 0;
    bool flag08AF = false;
    switch (interfaceCode) {
    case 0xEC: case 0x24: case 0x35:
        filed = interfaceBit;
        break;
    case 0x21:
        filed = static_cast<uint8_t>(interfaceBit | (interfaceBit >> 4));
        flag08AF = (r.field(r.configure, 0) & 0x02) != 0;
        break;
    case 0xAC:
        filed = static_cast<uint8_t>(interfaceBit >> 4);
        break;
    default:
        break;
    }
    if (filed != 0) orByte(m, interfaceByte, filed);
    if (flag08AF) orByte(m, kDeviceFlags08AF, 0x02);

    arm(trace, r, n, "communications (c1831f40)",
        fmt::format("{:04X}..{:04X}={}, 0820/0821/0822 |= {:02X} (unit bit), interface code {:02X} -> {}{}",
                    slot, slot + 4, hex(r, r.configure, 0, 5), bit, interfaceCode,
                    filed != 0 ? fmt::format("{:04X} |= {:02X}", interfaceByte, filed)
                               : std::string("no interface bit"),
                    flag08AF ? ", 08AF |= 02" : ""));
}

// Device ids A7..B2, the one part of the dispatch that IS a jump table.  Its
// twelve entries: A7 disk; A8..B0 the record-advance tail (nine ids with no
// arm); B1 the two-unit device; B2 flags only.
void GuestLowStorage::jumpTable(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    if (r.id == 0xA7) { diskArm(m, trace, r, n); return; }
    if (r.id == 0xB1) { tapeUnitArm(m, trace, r, n); return; }
    if (r.id == 0xB2) {
        orByte(m, kDeviceFlags08B1, 0x20);
        orByte(m, kDeviceFlags08BC, 0x08);
        orByte(m, kDeviceFlags08BC, 0x02);
        arm(trace, r, n, "device id B2 (c18325e8)", "08B1 |= 20, 08BC |= 08 | 02");
        return;
    }
    ignore(trace, r, n, fmt::format("jump table entry {} for device id {:02X} is c1832028, the advance tail",
                                    r.id - 0xA7, r.id));
}

// Disk, device id A7.  Counts the unit and files three bytes of its configure
// area in one of three slots chosen by record byte 3.  Record byte 3 equal to
// 1 matches no slot, so the count is then the arm's whole effect.
void GuestLowStorage::diskArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    m.writeByte(kDiskUnitCount, static_cast<uint8_t>(m.readByte(kDiskUnitCount) + 1));

    uint8_t selector = r.head(3);
    int slot = selector == 2 ? kDiskAddressSlots
             : selector == 3 ? kDiskAddressSlots + 3
             : selector == 4 ? kDiskAddressSlots + 6 : 0;

    if (slot != 0)
        for (int i = 0; i < 3; i++) m.writeByte(slot + i, r.field(r.configure, 1 + i));

    arm(trace, r, n, "disk (c18324e4)",
        fmt::format("0851 -> {}; record+3 = {:02X} -> {}",
                    m.readByte(kDiskUnitCount), selector,
                    slot == 0
                        ? std::string("no address slot (only 2, 3 and 4 have one)")
                        : fmt::format("{:04X}..{:04X} = {}", slot, slot + 2, hex(r, r.configure, 1, 3))));
}

// Device id B1.  A two-unit device: unit 0 and unit 1 each own a bit of
// 0x086C, and when both are present 0x08B6 gets bit 08.  Every unit address,
// including the ones with no bit, sets 0x08BC bit 02.
void GuestLowStorage::tapeUnitArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n)
{
    uint8_t bit = r.unit == 0 ? 0x01 : r.unit == 1 ? 0x02 : 0x00;
    if (bit != 0) orByte(m, kTapeUnitFlags, bit);
    orByte(m, kDeviceFlags08BC, 0x02);

    bool both = (m.readByte(kTapeUnitFlags) & 0x03) == 0x03;
    if (both) orByte(m, kDeviceFlags08B6, 0x08);

    arm(trace, r, n, "device id B1 (c183256c)",
        fmt::format("unit {:02X} -> {}, 08BC |= 02{}", r.unit,
                    bit == 0 ? std::string("no 086C bit") : fmt::format("086C |= {:02X}", bit),
                    both ? ", both units present -> 08B6 |= 08" : ""));
}

// ---- what the walk does NOT build, and why -----------------------------

// The device count of the controller a class arm just found, stored at
// 0x08C3..0x08C6 by the four class arms.  Nothing in the unit definition
// table carries the answer, and inventing a device count is a guess.
void GuestLowStorage::skipMaxDevices(monitor::Tracer& trace, int addr)
{
    trace.csp("UDT: {:04X} NOT written - it is NuController::getMaxDevices for the "
              "controller NuControllerMap::findController returns, a live host "
              "object with nothing on the volume behind it", addr);
}

// ---- tracing -----------------------------------------------------------

std::string GuestLowStorage::hex(const UdtRecord& r, int area, int at, int len)
{
    std::string s;
    for (int i = 0; i < len; i++) {
        if (i != 0) s.push_back(' ');
        s += fmt::format("{:02X}", r.field(area, at + i));
    }
    return s;
}

void GuestLowStorage::arm(monitor::Tracer& trace, const UdtRecord& r, int n, const char* arm, const std::string& what)
{
    trace.csp("UDT: record {} at +{}, id {:02X} class {:02X} unit {:02X}, {} bytes "
              "-> {}: {}", n, r.offset, r.id, r.cls, r.unit, r.length, arm, what);
}

void GuestLowStorage::ignore(monitor::Tracer& trace, const UdtRecord& r, int n, const std::string& why)
{
    trace.csp("UDT: record {} at +{}, id {:02X} class {:02X}, {} bytes -> ignored "
              "({})", n, r.offset, r.id, r.cls, r.length, why);
}

}  // namespace sim36::processors::controlstorage
