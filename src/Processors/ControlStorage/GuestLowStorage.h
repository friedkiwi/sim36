// The guest low-storage map the control processor builds before it starts
// the main storage processor.
//
// Every address here is one the Advanced/36 control processor's own IPL
// routine writes at a literal displacement from the guest storage base,
// rather than one inferred from SSP's reads.  Only what that routine
// demonstrably writes is written; fields whose contents are not established
// are left zero and named in the trace rather than guessed.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"

namespace sim36::processors::controlstorage {

class GuestLowStorage {
public:
    // Two-letter EBCDIC eyecatchers.  The machine validates these itself - a
    // task post refuses a task block whose first halfword is not "TB" - so an
    // emulator that builds them can be checked the same way the real machine
    // checks itself.
    static constexpr uint16_t kEyeAce = 0xC1C3;           // "AC" action control element
    static constexpr uint16_t kEyeTaskBlock = 0xE3C2;     // "TB" task block
    static constexpr uint16_t kEyeDiskIob = 0xC9C6;       // "IF" disk I/O block
    static constexpr uint16_t kEyeSystemBlock = 0xE2C2;   // "SB" system block
    static constexpr uint16_t kEyeRequestBlock = 0xD9C2;  // "RB" request block
    static constexpr uint16_t kEyeProgramBlock = 0xD7C2;  // "PB" program block

    // Ten ACEs, 32 bytes apart; "AC" is written at each of these.
    static constexpr int kAceCount = 10;
    static const int kAceAddresses[kAceCount];

    // Six disk IOBs, 48 bytes apart.  0x560 is the one to know: the IPL disk
    // read substitutes it when its IOB argument is null.
    static constexpr int kDiskIobCount = 6;
    static const int kDiskIobAddresses[kDiskIobCount];

    static constexpr int kTaskBlock = 0xF00;
    static constexpr int kSystemBlock = 0x6000;
    static constexpr int kDefaultDiskIob = 0x560;

    // Low storage proper: the base every one of the IPL routine's byte stores
    // reaches guest 0x08nn through.  Guest 0x0800..0801 is the system's own
    // MIC field.
    static constexpr int kLowStorage = 0x800;

    // Queue header table base.  Header n occupies the 4 bytes at 0xB00 + 4n,
    // with the 3-byte value in the last three of them.
    static constexpr int kQueueHeaderTable = 0xB00;

    // ace+19, decimal: the 24-bit task block address.
    static constexpr int kAceTaskBlockPointer = 19;

    // Queue headers the IPL initialises with the task block's guest address
    // (37 and 39).  Queue 39 is corroborated from the other side: the task
    // block carries a chain link for it at tb+25.
    static constexpr int kTaskBlockQueueHeaderCount = 2;
    static const int kTaskBlockQueueHeaders[kTaskBlockQueueHeaderCount];

    // Guest 0x092A..0x092C and 0x092D..0x092F: where the IPL records the guest
    // address of the system CONSOLE terminal unit block and the system PRINTER
    // unit block (the System/34's SCADMTUB / SCADPTUB pair, LY21-0049-7 figure
    // 2-251, widened from two bytes to three).  Only the console pointer is
    // written at IPL; the printer pointer stays zero.
    static constexpr int kSystemConsoleUnitBlockPointer = 0x092A;
    static constexpr int kSystemPrinterUnitBlockPointer = 0x092D;
    // Guest 0x0915..0x0917: the storage block of the work station work space,
    // the one the display manager assigns output areas from.  The controller
    // reads it through the emulator layer's host pointer to 0x0800, at
    // +277..279, in the work-station controller and in the display and
    // printer error router's release of a unit block's work-space area.
    static constexpr int kWorkStationWorkSpacePointer = 0x0915;

    // 192 bytes, out of the system queue space.
    static constexpr int kSystemUnitBlockBytes = 192;

    // Queue headers the unit block is queued onto: 49 and 50 for a terminal
    // block, 51 and 50 for a printer one.
    static constexpr int kConsoleUnitBlockQueue = 49;
    static constexpr int kPrinterUnitBlockQueue = 51;
    static constexpr int kSharedUnitBlockQueue = 50;

    // Station/session activation blocks consumed by the work-station display
    // control task; its activation scan is seeded from the header at guest
    // 0x0CC1.
    static constexpr int kWorkStationActivationQueue = 112;

    // The last sector of the IPL / transient region (guest 0x0A78..0x0A7A) and
    // the fixed disk's exclusive 1-based end (0x0A84..0x0A86).  Both are
    // SECTORS, not addresses.  Phase 1 relocates its own transfer control
    // table entry by adding 0x0A7A, so an unbuilt region end hands SVC 10 the
    // shipped 00 00 01.
    static constexpr int kTransientRegionEnd = 0x0A78;
    static constexpr int kFixedDiskEnd = 0x0A84;
    static constexpr int kTransientRegionLastSector = 8191;

    // The current number of pages in the user area of main storage, a
    // halfword - what SVC 13 returns in work register 6.
    static constexpr int kUserAreaPages = 0x0845;

    // The main-storage size block, 0840..0846, 084B, 084C and 0852.  The
    // halfwords at 0841, 0843 and 0852 carry the installed main storage in
    // 2K pages and 0845 the user-area pages (that count less
    // kSystemAreaPages); the rest are the IPL's literals.  SSP 5.1 CNFIGSSP
    // proposes its main storage size from 0841..0842 ($CNWD3 +1ADE).
    static constexpr int kMainStorageBlockStart = 0x0840;
    static constexpr int kMainStoragePages = 0x0841;
    static constexpr int kMainStoragePagesCopy = 0x0843;
    static constexpr int kMainStoragePagesSaved = 0x0852;
    static constexpr int kStoragePageKb = 2;
    static constexpr int kSystemAreaPages = 32;

    // Record header, decimal offsets: +0 device id, +1 class, +2..7 addresses
    // and unit, +8 L1 customize, +9 L2 configure, +10 L3 name, then the three
    // variable areas in that order.
    static constexpr int kUdtDeviceId = 0;
    static constexpr int kUdtClass = 1;
    static constexpr int kUdtUnit = 4;

    // Header n occupies the 4 bytes at 0xB00 + 4n; the 3-byte value is the
    // last three of them, so it ends at 0xB03 + 4n - the System/36's
    // rightmost-byte field convention.
    static constexpr int queueHeader(int n) { return kQueueHeaderTable + 4 * n + 1; }

    // Seven bytes of HOST machine identity written into MSP low storage: the
    // system underneath, not the System/36 image, which is why nothing on the
    // volume supplies them.  Measured on a running Advanced/36: "150", packed
    // BCD 2270, "440".
    struct HostInfo {
        // False on a machine with no host: a 5360, 5362, 5363 or 5364 has
        // no AS/400 underneath, so nothing writes the seven bytes.
        bool present = true;
        std::string model = "150";           // 08E2..08E4, three EBCDIC characters
        int processorFeature = 0x2270;       // 08E6/08E7, packed BCD
        std::string processorModel = "440";  // 0A88..0A8A, three EBCDIC characters
    };

    // Build it.  volumeSectors is the number of sectors in the host image;
    // the fixed disk end published to the guest is the exclusive 1-based end,
    // volumeSectors + 1.  Only three bytes of it are stored, so a value that
    // does not fit 24 bits is refused: false is returned and `error` carries
    // the reason.
    // mainStorageKb is the installed main storage the size block describes;
    // the Advanced/36's IPL always describes 8192K.
    static bool build(machine::MachineState& m, monitor::Tracer& trace, int volumeSectors,
                      const HostInfo& host, uint8_t systemCustomize1, int mainStorageKb, std::string& error);

    // Which fixed-disk and diskette records the synthesized table carries.
    //
    // Advanced36: the Advanced/36's own records (a 6606 disk on selectors
    // 41 4C, a 9331 diskette).  Every model and every disk size but the ones
    // below keeps them.
    //
    // ThirtyMegabyte: a 5362 whose fixed disk is its 30 MB drive gets the
    // records a running 30 MB 5362 has instead, because a 5362 running its
    // own control storage microcode links the disk support the fixed-disk
    // record's selectors name, and the Advanced/36 record leaves out the
    // unit control blocks the 30 MB drive's disk support needs.  A running
    // machine's records are the ones the 5362's System Initialize writes
    // ("configured"), the same in every release from R2 on; only the R2-R4
    // install diskettes ship an older shape, which the first System
    // Initialize replaces.  So every release gets the configured shape.
    //
    // SixtyMegabyte*: a 5362 whose fixed disk is one 60 MB drive.  A real
    // 5362 puts that drive on data storage adapter 2 (channel A0), where its
    // own disk support (selector 43) drives it, so the table also carries the
    // adapter's record.  The records are otherwise the same in every release,
    // but the module that holds the drive's unit control blocks is not:
    //   SixtyMegabyteR2toR4  selector 46;
    //   SixtyMegabyteR5      selector 44, R5 and 5.1.
    // The 5362's 90 and 120 MB configurations are two drives, which SIM/36's
    // one fixed disk cannot be, so a 5362 volume of any other size keeps the
    // Advanced/36 records.
    //
    // SolarII: a 5364 whose volume is its Solar II drive (an ESDI drive of
    // 580 data cylinders, 7 heads and 65 data sectors per track) keeps the
    // Advanced/36's record type, but with the drive's geometry, which the
    // 5364's own disk support reads out of the record, and the 5364's own
    // 5.25-inch diskette record.  Every other 5364 size keeps the
    // Advanced/36 records: the older ST-506 drives' disk support reads a
    // different, 40-byte record.
    enum class DiskRecords : uint8_t { Advanced36, ThirtyMegabyte, SixtyMegabyteR2toR4, SixtyMegabyteR5, SolarII };
    static constexpr bool isSixtyMegabyte(DiskRecords d)
    {
        return d == DiskRecords::SixtyMegabyteR2toR4 || d == DiskRecords::SixtyMegabyteR5;
    }
    // Whether the records are a 5362's own (its 21ED drive records and
    // 8-inch diskette record).
    static constexpr bool isModel5362(DiskRecords d)
    {
        return d == DiskRecords::ThirtyMegabyte || isSixtyMegabyte(d);
    }

    // The SSP release family a machine installs or runs, which picks a 60 MB
    // 5362's records.
    enum class ReleaseFamily : uint8_t { R2toR4, R5 };

    // Standard main storage of the machine types whose system entry
    // describes it (see synthesizeUnitDefinitionTable), and the
    // Advanced/36's fixed 8192K.
    static constexpr int kStandardStorageKb5362 = 128;
    static constexpr int kStandardStorageKb5364 = 1024;
    static constexpr int kAdvanced36StorageKb = 8192;
    // The system entry's storage word: record bytes +0E/+0F.
    static constexpr int kSystemStorageWord = 0x0E;

    // Build the hardware description which Advanced/36 power-on places in
    // the disk UDT area before starting the SSP IPL.  The returned buffer has
    // the same 4 KB shape the IPL reads; its meaningful, persisted prefix is
    // four sectors.
    //
    // commLines lists the S/36 line numbers (1..8) of the communications
    // lines the machine has; each becomes one commLineRecord().  An empty
    // list gives exactly the table of a machine without lines.
    //
    // drive picks the fixed-disk and diskette records (see DiskRecords).
    // storageKb is the main storage the system entry describes; 0 gives the
    // 5362's standard 128K for its records and the Advanced/36's 8192K
    // otherwise.
    static std::vector<uint8_t> synthesizeUnitDefinitionTable(uint8_t systemCustomize1,
                                                              const std::vector<int>& commLines = {},
                                                              DiskRecords drive = DiskRecords::Advanced36,
                                                              int storageKb = 0);

    // The 5364's Solar II drive: its data geometry, and the volume size that
    // selects it, one 256-byte image sector per data sector (the drive's
    // private cylinder 0 and spare sectors are not in the image).
    static constexpr int kSolarCylinders = 580;
    static constexpr int kSolarHeads = 7;
    static constexpr int kSolarSectorsPerTrack = 65;
    static constexpr long long kSolarSectors = static_cast<long long>(kSolarCylinders) * kSolarHeads *
                                               kSolarSectorsPerTrack;
    static bool isSolarDisk(long long volumeSectors) { return volumeSectors == kSolarSectors; }
    static std::vector<uint8_t> solarDiskRecord();

    // The 5362's 30 MB drive: the volume size that selects it (`create disk0
    // <file> 30M`; the volume is a flat array of sectors, so its size is all
    // there is to go by) and the drive's cylinder count.
    static constexpr long long kThirtyMegabyteSectors = 30LL * 1024 * 1024 / 256;
    static constexpr int kThirtyMegabyteCylinders = 444;
    // The 5362's 60 MB drive: twice the 30 MB one (`create disk0 <file> 60M`).
    static constexpr long long kSixtyMegabyteSectors = 2 * kThirtyMegabyteSectors;
    static constexpr int kSixtyMegabyteCylinders = 887;
    // The 5362's fixed-disk record type, and the disk configuration codes
    // (one 30 MB drive on adapter 1, one 60 MB drive on adapter 2), which the
    // disk record and the system entry both carry.
    static constexpr uint8_t k5362DiskId = 0xA2;
    static constexpr uint8_t kSixtyMegabyteSizeCode = 0x81;
    static constexpr uint8_t kThirtyMegabyteSizeCode = 0x82;
    static bool isThirtyMegabyteDisk(long long volumeSectors) { return volumeSectors == kThirtyMegabyteSectors; }
    static bool isSixtyMegabyteDisk(long long volumeSectors) { return volumeSectors == kSixtyMegabyteSectors; }

    // The SSP release family an IPL diskette's VOL1 owner identifier names
    // (5727SS1R3VOL01, 6001SS1R4VOL01, 5727SS1R590V01, 5727SS15190V01,
    // 5727SS65190V01); nothing when the owner is not a base SSP volume.
    static std::optional<ReleaseFamily> releaseFamilyForIplDisketteOwner(const std::string& owner);

    // The 5362's fixed-disk and diskette records, and the 5364's diskette
    // record, built from their fields (GuestLowStorage.cpp says what each
    // one is).
    static std::vector<uint8_t> thirtyMegabyteDiskRecord();
    static std::vector<uint8_t> sixtyMegabyteDiskRecord(DiskRecords drive);
    // The record of data storage adapter 2, which a 60 MB drive sits on.
    static std::vector<uint8_t> storageAdapter2Record();
    // The microcode selectors the fixed-disk record names (its customize
    // area); empty for the Advanced/36 records.
    static std::vector<uint8_t> diskRecordSelectors(DiskRecords drive);
    static std::vector<uint8_t> eightInchDisketteRecord();
    static std::vector<uint8_t> fiveInchDisketteRecord();

    // One communications line's UDT record, as the communications layer builds
    // it for a 2609 SDLC line on its EIA-232/V.24 port.  37 bytes.
    static constexpr int kCommRecordBytes = 37;
    static constexpr uint8_t kCommDeviceId = 0x82;
    static constexpr uint8_t kCommInterfaceEia232 = 0xEC;
    static std::vector<uint8_t> commLineRecord(int line);

    // The table with every communications line record (device ids 80..82)
    // removed, so two tables that differ only in their lines compare equal.
    // Stops at the terminator; the result is padded to the input's size.
    static std::vector<uint8_t> withoutCommLines(const std::vector<uint8_t>& udt);

    // The table with its communications records replaced by one
    // commLineRecord() per line, placed after the first (system) record.
    // Empty when the result would not fit the persisted kUdtPersistedBytes.
    static constexpr int kUdtPersistedBytes = 1024;
    static std::vector<uint8_t> replaceCommLines(const std::vector<uint8_t>& udt, const std::vector<int>& commLines);

    // The S/36 line numbers the table's communications records declare, in
    // table order.
    static std::vector<int> commLinesDeclared(const std::vector<uint8_t>& udt);

    // The unit definition table's system entry: device id 01 in the first
    // record, its customize[0] (the system identity) at byte 11.
    static constexpr uint8_t kUdtSystemEntry = 0x01;
    static constexpr int kUdtSystemCustomize1 = 11;

    // True when `udt` is a table SIM/36 itself wrote: byte for byte the
    // synthesized table over the persisted prefix, apart from the system
    // identity, which records the model the machine last ran as.  A table
    // written by IBM's power-on or customize procedure never matches.
    static bool isEmulatorUnitDefinitionTable(const uint8_t* udt, int length);

    // Which of SIM/36's tables `udt` is, by the same comparison; nothing
    // when SIM/36 did not write it.
    static std::optional<DiskRecords> emulatorDiskRecords(const uint8_t* udt, int length);

    // Walk the unit definition table exactly as the IPL does.  `udt` is the
    // 4 KB the IPL disk read fetches (16 sectors from 1-based 27), which the
    // real machine leaves at guest 0x1000 until phase 1 is loaded over it.
    // Reading it from a buffer instead is the only deviation: nothing in the
    // walk depends on the table being addressable by the guest.
    // hostedM36 is the A/36 host's S/36-personality test inverted: true on
    // an Advanced/36, where the system entry arm sets 0x08E0 bit 0x80.
    static void walkUnitDefinitionTable(machine::MachineState& m, monitor::Tracer& trace,
                                        const uint8_t* udt, int udtLength, bool hostedM36 = true);

private:
    struct UdtRecord;
    static int recordLength(const uint8_t* udt, int off);
    static void setHostProcessorInfo(machine::MachineState& m, monitor::Tracer& trace, const HostInfo& host);
    static void writeEbcdic3(machine::MachineState& m, int at, const std::string& s);
    static void orByte(machine::MachineState& m, int addr, uint8_t bits);
    static void andNot(machine::MachineState& m, int addr, uint8_t bits);
    static void dispatch(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n,
                         bool hostedM36);
    static void systemEntryArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n,
                               bool hostedM36);
    static void classDispatch(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static void controllerClassArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static uint8_t mapLanguageId(uint8_t id);
    static void lanArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static void commArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static void jumpTable(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static void diskArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static void tapeUnitArm(machine::MachineState& m, monitor::Tracer& trace, const UdtRecord& r, int n);
    static void skipMaxDevices(monitor::Tracer& trace, int addr);
    static std::string hex(const UdtRecord& r, int area, int at, int len);
    static void arm(monitor::Tracer& trace, const UdtRecord& r, int n, const char* arm, const std::string& what);
    static void ignore(monitor::Tracer& trace, const UdtRecord& r, int n, const std::string& why);
};

}  // namespace sim36::processors::controlstorage
