#include "Storage/WorkStationConfiguration.h"

#include <algorithm>
#include <cctype>
#include <vector>

#include <fmt/format.h>

#include "Storage/ByteOrder.h"
#include "Storage/Ebcdic.h"

namespace sim36::storage {

namespace {

void setWhy(std::string* why, std::string text)
{
    if (why != nullptr) *why = std::move(text);
}

}  // namespace

std::optional<long long> WorkStationConfiguration::configurationRecordSector(const SectorReader& v, std::string* why)
{
    std::vector<uint8_t> pointers(DiskBackend::kSectorBytes);
    if (!v.readSector(kPointerRecordSector, pointers.data())) {
        setWhy(why, fmt::format("the volume has no system-area pointer record (sector {})", kPointerRecordSector));
        return std::nullopt;
    }
    const long long oneBased = be24(pointers.data() + kOffConfigurationRecord);
    std::vector<uint8_t> record(DiskBackend::kSectorBytes);
    if (oneBased < 1 || !v.readSector(oneBased - 1, record.data())) {
        setWhy(why, fmt::format("the pointer record at sector {} names sector {:06X}, outside the volume",
                                kPointerRecordSector, oneBased));
        return std::nullopt;
    }
    const std::vector<uint8_t> library = Ebcdic::fromAscii("#CNFGLIB");
    if (!std::equal(library.begin(), library.end(), record.begin() + kOffLibraryName)) {
        setWhy(why, fmt::format("sector {} is not a system configuration record: no #CNFGLIB at +{:02X}",
                                oneBased - 1, kOffLibraryName));
        return std::nullopt;
    }
    return oneBased - 1;
}

std::optional<long long> WorkStationConfiguration::tableSector(const SectorReader& v, std::string* why)
{
    const auto record = configurationRecordSector(v, why);
    if (!record.has_value()) return std::nullopt;
    std::vector<uint8_t> data(DiskBackend::kSectorBytes);
    v.readSector(*record, data.data());
    const long long relative = be24(data.data() + kOffTableOffset);
    // Relative to the record's 1-based sector, so the 0-based table is the
    // record's 0-based sector plus the offset.
    const long long table = *record + relative;
    std::vector<uint8_t> slot0(DiskBackend::kSectorBytes);
    if (relative == 0 || !v.readSector(table, slot0.data())) {
        setWhy(why, fmt::format("configuration record sector {} gives WSC table offset {}, outside the volume", *record,
                                relative));
        return std::nullopt;
    }
    if (!std::all_of(slot0.begin(), slot0.begin() + kRecordBytes, [](uint8_t b) { return b == 0x40; })) {
        setWhy(why, fmt::format("sector {} does not open with the WSC table's blank slot", table));
        return std::nullopt;
    }
    return table;
}

std::optional<WorkStationConfiguration::Location> WorkStationConfiguration::findRecord(const SectorReader& v,
                                                                                      const std::string& id,
                                                                                      std::string* why)
{
    if (id.empty() || id.size() > 2) {
        setWhy(why, "a work station ID is one or two characters");
        return std::nullopt;
    }
    std::string padded = id;
    for (char& c : padded) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (padded.size() == 1) padded.push_back(' ');
    const std::vector<uint8_t> key = Ebcdic::fromAscii(padded);

    const auto table = tableSector(v, why);
    if (!table.has_value()) return std::nullopt;
    std::vector<uint8_t> data(DiskBackend::kSectorBytes);
    for (int slot = 1; slot < kMaxTableSectors * kRecordsPerSector; slot++) {
        const long long sector = *table + slot / kRecordsPerSector;
        const int offset = (slot % kRecordsPerSector) * kRecordBytes;
        if (!v.readSector(sector, data.data())) break;
        const uint8_t* rec = data.data() + offset;
        if (std::all_of(rec, rec + 4, [](uint8_t b) { return b == 0; })) break;   // the terminator
        if (rec[1] == key[0] && rec[2] == key[1]) return Location{sector, offset};
    }
    setWhy(why, fmt::format("the WSC table at sector {} has no record for work station {}", *table, padded));
    return std::nullopt;
}

std::optional<std::vector<WorkStationConfiguration::Station>> WorkStationConfiguration::stations(const SectorReader& v,
                                                                                                std::string* why)
{
    const auto table = tableSector(v, why);
    if (!table.has_value()) return std::nullopt;
    std::vector<Station> found;
    std::vector<uint8_t> data(DiskBackend::kSectorBytes);
    for (int slot = 1; slot < kMaxTableSectors * kRecordsPerSector; slot++) {
        if (!v.readSector(*table + slot / kRecordsPerSector, data.data())) break;
        const uint8_t* rec = data.data() + (slot % kRecordsPerSector) * kRecordBytes;
        if (std::all_of(rec, rec + 4, [](uint8_t b) { return b == 0; })) break;   // the terminator
        if (rec[4] == 0x80 || (rec[5] & 0x88) != 0) continue;
        Station s;
        s.id = Ebcdic::toAscii(rec + 1, 2);
        if ((rec[3] & 0x30) == 0x20) s.kind = Kind::Printer;
        else if (rec[3] == 0xC0 && (rec[0x14] & 0x80) != 0) s.kind = Kind::Display;
        s.port = rec[5] >> 4;
        s.address = rec[5] & 0x0F;
        found.push_back(std::move(s));
    }
    return found;
}

}  // namespace sim36::storage
