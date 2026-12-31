// SSP's work-station configuration (WSC) table on a volume, found the way
// IPL finds it rather than at one release's sector.
//
// Phase 1 occupies the 16 sectors of the IPL region from 0-based 8191; the
// sector after them, 8207, is the system-area pointer record.  Its +0F..11
// is the 1-based sector of the system configuration record (#MSNIP copies
// it to SCA 0A12..0A14), which names its configuration library, #CNFGLIB,
// at +50.  The record's +0E..10 is the WSC table's sector relative to the
// record's own 1-based sector (#MSTWA relocates it at 1219 and reads the
// table from it at 17B3).  The table is 64-byte slots: slot 0 is blank, then
// one record per configured station, keyed by its two-character EBCDIC ID
// at +1..2, up to an all-zero terminator.
//
// SSP 7.5's volumes put the table at 0-based 8234; volumes built by
// autoinstall (R1 through SSP 5.1) at 8233.  Neither number is assumed.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "Storage/DiskBackend.h"

namespace sim36::storage {

class WorkStationConfiguration {
public:
    static constexpr long long kPointerRecordSector = 8207;
    static constexpr int kOffConfigurationRecord = 0x0F;   // pointer record, 3 bytes, 1-based
    static constexpr int kOffLibraryName = 0x50;           // configuration record, 8 bytes
    static constexpr int kOffTableOffset = 0x0E;           // configuration record, 3 bytes
    static constexpr int kRecordBytes = 64;
    static constexpr int kRecordsPerSector = DiskBackend::kSectorBytes / kRecordBytes;
    // #MSTWA writes the table back as at most 243 sectors.
    static constexpr int kMaxTableSectors = 243;

    struct Location {
        long long sector = 0;   // 0-based
        int offset = 0;         // byte within the sector
    };

    // The 0-based sector of the system configuration record, or nullopt
    // with the reason in *why.
    static std::optional<long long> configurationRecordSector(const SectorReader& v, std::string* why = nullptr);

    // The 0-based sector of the WSC table (its blank slot 0).
    static std::optional<long long> tableSector(const SectorReader& v, std::string* why = nullptr);

    // The record keyed by the one- or two-character work station ID (ASCII,
    // matched as EBCDIC, a one-character ID padded with a blank).
    static std::optional<Location> findRecord(const SectorReader& v, const std::string& id, std::string* why = nullptr);

    // A station on the first controller.  Record +3 is its class: C0 until a
    // printer answers at the address, then the printer's own, whose bits 30
    // are 20.  Bit 80 at +14 marks a display that has identified itself.
    // Record +5 is the unit address, the port in its high digit.  Records
    // with +4 = 80 are found by another key and are left out.
    enum class Kind { Unknown, Display, Printer };
    struct Station {
        std::string id;
        Kind kind = Kind::Unknown;
        int port = 0;
        int address = 0;
    };
    // The table's stations in order; nullopt without a table.
    static std::optional<std::vector<Station>> stations(const SectorReader& v, std::string* why = nullptr);
};

}  // namespace sim36::storage
