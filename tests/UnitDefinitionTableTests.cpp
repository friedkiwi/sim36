// The 5362's 30 MB drive in the unit definition table SIM/36 writes: the
// fixed-disk and diskette records of a real 30 MB 5362, field by field, and
// which volumes get them.
#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Machine/MachineState.h"
#include "Machine/ModelDetection.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"

using namespace sim36;
using processors::controlstorage::As36ControlStorageProcessor;
using processors::controlstorage::GuestLowStorage;
using DiskRecords = GuestLowStorage::DiskRecords;

namespace {

// The offset of the first record of type `type`, or -1.
int findRecord(const std::vector<uint8_t>& udt, uint8_t type)
{
    std::size_t off = 0;
    while (off + 11 <= udt.size() && udt[off] != 0) {
        if (udt[off] == type) return static_cast<int>(off);
        off += 11u + udt[off + 8] + udt[off + 9] + udt[off + 10];
    }
    return -1;
}

std::vector<uint8_t> bytesAt(const std::vector<uint8_t>& udt, int at, int length)
{
    return std::vector<uint8_t>(udt.begin() + at, udt.begin() + at + length);
}

struct SparseVolume {
    std::filesystem::path path;
    explicit SparseVolume(long long sectors)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-udt-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        { std::ofstream out(path, std::ios::binary); }
        std::filesystem::resize_file(path, static_cast<std::uintmax_t>(sectors) * storage::DiskBackend::kSectorBytes);
    }
    SparseVolume(const SparseVolume&) = delete;
    SparseVolume& operator=(const SparseVolume&) = delete;
    ~SparseVolume() { std::filesystem::remove(path); }
};

// Power a machine of `model` on with a volume of `sectors` sectors whose UDT
// area holds `previous` (if any), IPL it from the disk and return the table
// the power-on persisted.
std::vector<uint8_t> tableAfterIpl(const char* model, long long sectors, const std::vector<uint8_t>& previous = {})
{
    SparseVolume volume(sectors);
    configuration::EmulatorConfig config;
    config.model = model;
    config.applyModelHostDefaults();
    config.commLines.clear();
    machine::MachineState state(1024 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    if (!previous.empty())
        for (int i = 0; i < As36ControlStorageProcessor::kUdtPersistedSectors; i++)
            REQUIRE(disk.writeSector(As36ControlStorageProcessor::kUdtSector + i,
                                     previous.data() + i * storage::DiskBackend::kSectorBytes));
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);
    csp.bringUpControlProcessor();
    csp.iplMainProcessor();
    std::vector<uint8_t> udt(static_cast<std::size_t>(GuestLowStorage::kUdtPersistedBytes));
    for (int i = 0; i < As36ControlStorageProcessor::kUdtPersistedSectors; i++)
        REQUIRE(disk.readSector(As36ControlStorageProcessor::kUdtSector + i,
                                udt.data() + i * storage::DiskBackend::kSectorBytes));
    return udt;
}

std::vector<uint8_t> persisted(const std::vector<uint8_t>& udt)
{
    return std::vector<uint8_t>(udt.begin(), udt.begin() + GuestLowStorage::kUdtPersistedBytes);
}

}  // namespace

TEST_CASE("30 MB 5362, R2-R4: the fixed-disk record, field by field")
{
    const std::vector<uint8_t> udt =
        GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR2toR4);
    CHECK(findRecord(udt, 0xA7) == -1);   // no Advanced/36 disk record
    const int at = findRecord(udt, 0xA2);
    REQUIRE(at > 0);
    CHECK(udt[at + 1] == 0xFF);           // no class
    CHECK(udt[at + 2] == 0xB0);           // data storage adapter 1
    CHECK(udt[at + 3] == 0x01);           // device 1 on it
    CHECK(udt[at + 4] == 0x01);           // unit: disk A
    CHECK(bytesAt(udt, at + 5, 3) == std::vector<uint8_t>{0x66, 0x04, 0x03});   // level fields
    REQUIRE(udt[at + 8] == 3);            // customize: three selectors
    REQUIRE(udt[at + 9] == 4);            // configure: size code, cylinders, A1
    REQUIRE(udt[at + 10] == 11);          // description
    CHECK(bytesAt(udt, at + 11, 3) == std::vector<uint8_t>{0x44, 0x42, 0x45});
    CHECK(udt[at + 14] == 0x82);          // size code
    CHECK((udt[at + 15] << 8 | udt[at + 16]) == 444);   // cylinders
    CHECK(udt[at + 17] == 0xA1);
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(at + 18), 11) == "21ED DISK A");
    CHECK(GuestLowStorage::thirtyMegabyteDiskRecord(DiskRecords::ThirtyMegabyteR2toR4) == bytesAt(udt, at, 29));
}

TEST_CASE("30 MB 5362, R2-R4: the diskette record, field by field")
{
    const std::vector<uint8_t> udt =
        GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR2toR4);
    const int at = findRecord(udt, 0xD2);
    REQUIRE(at > 0);
    CHECK(udt[at + 1] == 0xFF);
    CHECK(udt[at + 2] == 0xB0);           // the same adapter as the disk
    CHECK(udt[at + 3] == 0x06);           // device 6
    CHECK(udt[at + 4] == 0x01);
    CHECK(bytesAt(udt, at + 5, 3) == std::vector<uint8_t>{0x67, 0x04, 0x03});
    REQUIRE(udt[at + 8] == 1);
    REQUIRE(udt[at + 9] == 2);
    REQUIRE(udt[at + 10] == 13);
    CHECK(udt[at + 11] == 0x00);          // customize
    CHECK(bytesAt(udt, at + 12, 2) == std::vector<uint8_t>{0x40, 0xA1});
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(at + 14), 13) == "51TD DISKETTE");
}

TEST_CASE("30 MB 5362, R5: the release's selectors, serial field and diskette shape")
{
    const std::vector<uint8_t> udt =
        GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR5);
    const int disk = findRecord(udt, 0xA2);
    REQUIRE(disk > 0);
    CHECK(bytesAt(udt, disk + 1, 4) == std::vector<uint8_t>{0xFF, 0xB0, 0x01, 0x01});
    CHECK(bytesAt(udt, disk + 5, 3) == std::vector<uint8_t>{0x64, 0x05, 0x12});
    REQUIRE(udt[disk + 8] == 3);
    REQUIRE(udt[disk + 9] == 13);
    REQUIRE(udt[disk + 10] == 11);
    CHECK(bytesAt(udt, disk + 11, 3) == std::vector<uint8_t>{0x41, 0x42, 0x45});
    CHECK(udt[disk + 14] == 0x82);
    CHECK((udt[disk + 15] << 8 | udt[disk + 16]) == 444);
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(disk + 17), 9) == "S/N000000");
    CHECK(udt[disk + 26] == 0xA1);
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(disk + 27), 11) == "21ED DISK A");

    const int dkt = findRecord(udt, 0xD2);
    REQUIRE(dkt > 0);
    CHECK(bytesAt(udt, dkt + 1, 4) == std::vector<uint8_t>{0xFF, 0xB0, 0x06, 0x01});
    CHECK(bytesAt(udt, dkt + 5, 3) == std::vector<uint8_t>{0x60, 0x04, 0x03});
    REQUIRE(udt[dkt + 8] == 0);
    REQUIRE(udt[dkt + 9] == 1);
    REQUIRE(udt[dkt + 10] == 13);
    CHECK(udt[dkt + 11] == 0x40);
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(dkt + 12), 13) == "51TD DISKETTE");
}

TEST_CASE("30 MB 5362: the system entry's storage word and disk fields, and nothing else, change")
{
    const std::vector<uint8_t> a36 = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {1});
    // The Advanced/36's 8192K and the 5362's standard 128K, in 2K pages.
    CHECK((a36[0x0E] << 8 | a36[0x0F]) == 8192 / 2);
    for (DiskRecords drive : {DiskRecords::ThirtyMegabyteR2toR4, DiskRecords::ThirtyMegabyteR5}) {
        CAPTURE(static_cast<int>(drive));
        const std::vector<uint8_t> t = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {1}, drive);
        REQUIRE(t.size() == a36.size());
        CHECK((t[0x0E] << 8 | t[0x0F]) == 128 / 2);
        // The fixed disk's type and size code, as the disk record has them.
        CHECK(a36[0x12] == 0xA7);
        CHECK(a36[0x13] == 0x31);
        CHECK(t[0x12] == 0xA2);
        CHECK(t[0x13] == 0x82);
        const int disk = findRecord(t, 0xA2);
        REQUIRE(disk > 0);
        CHECK(t[static_cast<std::size_t>(disk + 11 + t[static_cast<std::size_t>(disk + 8)])] == t[0x13]);
        // The rest of the system entry is the Advanced/36's.
        for (int i = 0; i < 65; i++)
            if (i != 0x0E && i != 0x0F && i != 0x12 && i != 0x13)
                CHECK(t[static_cast<std::size_t>(i)] == a36[static_cast<std::size_t>(i)]);
        // Every record but the disk and the diskette is the Advanced/36's, in
        // the same order.
        std::vector<uint8_t> left, right;
        for (const auto* udt : {&a36, &t}) {
            std::vector<uint8_t>& out = udt == &a36 ? left : right;
            std::size_t off = 0;
            while ((*udt)[off] != 0) {
                const std::size_t length = 11u + (*udt)[off + 8] + (*udt)[off + 9] + (*udt)[off + 10];
                const uint8_t type = (*udt)[off];
                if (off != 0 && type != 0xA7 && type != 0xA2 && type != 0xD2)
                    out.insert(out.end(), udt->begin() + static_cast<std::ptrdiff_t>(off),
                               udt->begin() + static_cast<std::ptrdiff_t>(off + length));
                off += length;
            }
        }
        CHECK(left == right);
        CHECK(GuestLowStorage::commLinesDeclared(t) == std::vector<int>{1});
    }
}

TEST_CASE("30 MB 5362: SIM/36 recognises each of its tables, whatever identity it carries")
{
    for (DiskRecords drive :
         {DiskRecords::Advanced36, DiskRecords::ThirtyMegabyteR2toR4, DiskRecords::ThirtyMegabyteR5}) {
        CAPTURE(static_cast<int>(drive));
        const std::vector<uint8_t> t = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {1, 2}, drive);
        CHECK(GuestLowStorage::isEmulatorUnitDefinitionTable(t.data(), static_cast<int>(t.size())));
        const auto found = GuestLowStorage::emulatorDiskRecords(t.data(), static_cast<int>(t.size()));
        REQUIRE(found.has_value());
        CHECK(*found == drive);
        const machine::UdtIdentity id = machine::identifyUnitDefinitionTable(persisted(t));
        CHECK(id.found);
        CHECK(id.emulatorWritten);
        CHECK(id.model == "5362");
    }
    // A table that is not one of SIM/36's: one level byte changed.
    std::vector<uint8_t> t =
        GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR2toR4);
    t[static_cast<std::size_t>(findRecord(t, 0xA2) + 5)] ^= 0x01;
    CHECK_FALSE(GuestLowStorage::emulatorDiskRecords(t.data(), static_cast<int>(t.size())).has_value());
}

TEST_CASE("30 MB 5362: the IPL diskette's owner names the release family")
{
    using G = GuestLowStorage;
    CHECK(G::thirtyMegabyteRecordsForIplDisketteOwner("6001SS1R4VOL01") == DiskRecords::ThirtyMegabyteR2toR4);
    CHECK(G::thirtyMegabyteRecordsForIplDisketteOwner("5727SS1R3VOL01") == DiskRecords::ThirtyMegabyteR2toR4);
    CHECK(G::thirtyMegabyteRecordsForIplDisketteOwner("5727SS1R2VOL01") == DiskRecords::ThirtyMegabyteR2toR4);
    CHECK(G::thirtyMegabyteRecordsForIplDisketteOwner("5727SS1R590V01") == DiskRecords::ThirtyMegabyteR5);
    CHECK(G::thirtyMegabyteRecordsForIplDisketteOwner("5727SS15190V01") == DiskRecords::ThirtyMegabyteR5);
    CHECK(G::thirtyMegabyteRecordsForIplDisketteOwner("5727SS65190V01") == DiskRecords::ThirtyMegabyteR5);
    CHECK_FALSE(G::thirtyMegabyteRecordsForIplDisketteOwner("5727RG1R3VOL01").has_value());
    CHECK_FALSE(G::thirtyMegabyteRecordsForIplDisketteOwner("").has_value());
}

TEST_CASE("30 MB 5362: only a 5362 with a 30 MB volume gets the 30 MB records")
{
    const long long thirty = GuestLowStorage::kThirtyMegabyteSectors;
    CHECK(thirty == 122880);
    const std::vector<uint8_t> a36 = persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F));
    const std::vector<uint8_t> r2to4 =
        persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR2toR4));
    const std::vector<uint8_t> r5 =
        persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR5));

    // A blank 30 MB disk IPLed from the disk: no release to go by, R2-R4.
    CHECK(tableAfterIpl("5362", thirty) == r2to4);
    // The release an earlier IPL recorded is kept.
    CHECK(tableAfterIpl("5362", thirty, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR5)) ==
          r5);
    // An Advanced/36 table from before is replaced by the 30 MB one.
    CHECK(tableAfterIpl("5362", thirty, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F)) == r2to4);
    // Other sizes, and other models on 30 MB, keep the Advanced/36 records.
    CHECK(tableAfterIpl("5362", thirty + 10 * 2048) == a36);
    CHECK(tableAfterIpl("5362", 9000) == a36);
    std::vector<uint8_t> a36as5364 = persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8D));
    CHECK(tableAfterIpl("5364", thirty) == a36as5364);
    // A 30 MB table on a volume a 5364 now IPLs goes back to the Advanced/36's.
    CHECK(tableAfterIpl("5364", thirty, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR5)) ==
          a36as5364);
}

TEST_CASE("30 MB 5362: what the IPL's walk makes of the 30 MB records")
{
    const std::vector<uint8_t> udt =
        GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR2toR4);
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()), false);
    CHECK(m.readByte(0x0850) == 0x8F);
    // The diskette record still clears "no diskette".
    CHECK((m.readByte(0x08B0) & 0x04) == 0);
    // The disk record counts as the one fixed disk, and the system entry
    // files the 30 MB drive's size code.
    CHECK(m.readByte(0x0851) == 0x01);
    CHECK(m.readByte(0x084A) == 0x82);
    CHECK(m.readByte(0x0849) == 0x45);

    // The Advanced/36 table is walked as before.
    const std::vector<uint8_t> a36 = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F);
    machine::MachineState m2(1024 * 1024);
    GuestLowStorage::walkUnitDefinitionTable(m2, trace, a36.data(), static_cast<int>(a36.size()), false);
    CHECK(m2.readByte(0x0851) == 0x01);
    CHECK(m2.readByte(0x084A) == 0x31);
}

TEST_CASE("30 MB 5362: the attachment map marks the disk record's selectors")
{
    struct Case { long long sectors; std::vector<uint8_t> previous; std::vector<uint8_t> marked, unmarked; };
    const long long thirty = GuestLowStorage::kThirtyMegabyteSectors;
    const Case cases[] = {
        {thirty, {}, {0x0F, 0x42, 0x8F, 0x44, 0x45}, {0x41}},
        {thirty, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyteR5),
         {0x0F, 0x42, 0x8F, 0x41, 0x45}, {0x44}},
        {thirty + 10 * 2048, {}, {0x0F, 0x42, 0x8F}, {0x41, 0x44, 0x45}},
    };
    for (const Case& c : cases) {
        CAPTURE(c.sectors);
        SparseVolume volume(c.sectors);
        configuration::EmulatorConfig config;
        config.model = "5362";
        config.applyModelHostDefaults();
        machine::MachineState state(1024 * 1024);
        monitor::Tracer trace;
        storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
        if (!c.previous.empty())
            for (int i = 0; i < As36ControlStorageProcessor::kUdtPersistedSectors; i++)
                REQUIRE(disk.writeSector(As36ControlStorageProcessor::kUdtSector + i,
                                         c.previous.data() + i * storage::DiskBackend::kSectorBytes));
        devices::DeviceSet devices(state, disk, trace);
        As36ControlStorageProcessor csp(state, config, devices, disk, trace);
        csp.bringUpControlProcessor();
        csp.iplMainProcessor();
        for (uint8_t s : c.marked) CHECK(state.readByte(0x0E00 + s) == 0xFF);
        for (uint8_t s : c.unmarked) CHECK(state.readByte(0x0E00 + s) == 0x00);
    }
}
