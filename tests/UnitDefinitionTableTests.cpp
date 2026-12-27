// The 5362's 30 MB and 60 MB drives in the unit definition table SIM/36 writes: the
// fixed-disk and diskette records of a real 5362, field by field, and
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
#include "TempPath.h"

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
               ("sim36-udt-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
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

TEST_CASE("30 MB 5362: the configured fixed-disk record, field by field")
{
    const std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyte);
    CHECK(findRecord(udt, 0xA7) == -1);   // no Advanced/36 disk record
    const int disk = findRecord(udt, 0xA2);
    REQUIRE(disk > 0);
    CHECK(udt[disk + 1] == 0xFF);         // no class
    CHECK(udt[disk + 2] == 0xB0);         // data storage adapter 1
    CHECK(udt[disk + 3] == 0x01);         // device 1 on it
    CHECK(udt[disk + 4] == 0x01);         // unit: disk A
    CHECK(bytesAt(udt, disk + 5, 3) == std::vector<uint8_t>{0x64, 0x05, 0x12});   // configured, level 05 12
    REQUIRE(udt[disk + 8] == 3);          // three selectors
    REQUIRE(udt[disk + 9] == 13);         // code, cylinders, serial, drive id
    REQUIRE(udt[disk + 10] == 11);        // description
    CHECK(bytesAt(udt, disk + 11, 3) == std::vector<uint8_t>{0x41, 0x42, 0x45});
    CHECK(udt[disk + 14] == 0x82);        // one 30 MB drive on B0
    CHECK((udt[disk + 15] << 8 | udt[disk + 16]) == 444);   // cylinders
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(disk + 17), 9) == "S/N000000");
    CHECK(udt[disk + 26] == 0xA1);        // the drive on adapter 1
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(disk + 27), 11) == "21ED DISK A");
    CHECK(GuestLowStorage::thirtyMegabyteDiskRecord() == bytesAt(udt, disk, 38));
}

TEST_CASE("30 MB 5362: the configured 8-inch diskette record, field by field")
{
    const std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyte);
    const int dkt = findRecord(udt, 0xD2);
    REQUIRE(dkt > 0);
    CHECK(bytesAt(udt, dkt + 1, 4) == std::vector<uint8_t>{0xFF, 0xB0, 0x06, 0x01});   // adapter 1, device 6
    CHECK(bytesAt(udt, dkt + 5, 3) == std::vector<uint8_t>{0x60, 0x04, 0x03});         // configured, level 04 03
    REQUIRE(udt[dkt + 8] == 0);           // no selectors
    REQUIRE(udt[dkt + 9] == 1);
    REQUIRE(udt[dkt + 10] == 13);
    CHECK(udt[dkt + 11] == 0x40);         // 8-inch drive
    CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(dkt + 12), 13) == "51TD DISKETTE");
    CHECK(GuestLowStorage::eightInchDisketteRecord() == bytesAt(udt, dkt, 25));
}

TEST_CASE("5364: the 5.25-inch diskette record, field by field")
{
    const std::vector<uint8_t> r = GuestLowStorage::fiveInchDisketteRecord();
    REQUIRE(r.size() == 25);
    CHECK(bytesAt(r, 0, 5) == std::vector<uint8_t>{0xD2, 0xFF, 0xB0, 0x06, 0x01});
    CHECK(bytesAt(r, 5, 3) == std::vector<uint8_t>{0x60, 0x01, 0x11});   // configured, the 5364's level 01 11
    CHECK(bytesAt(r, 8, 3) == std::vector<uint8_t>{0, 1, 13});
    CHECK(r[11] == 0x80);                 // 5.25-inch drive
    CHECK(storage::Ebcdic::toAscii(r, 12, 13) == "5.25 DISKETTE");
}

TEST_CASE("30 MB 5362: the system entry's storage word and disk fields, and nothing else, change")
{
    const std::vector<uint8_t> a36 = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {1});
    // The Advanced/36's 8192K and the 5362's standard 128K, in 2K pages.
    CHECK((a36[0x0E] << 8 | a36[0x0F]) == 8192 / 2);
    {
        const std::vector<uint8_t> t = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {1}, DiskRecords::ThirtyMegabyte);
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

TEST_CASE("5362: SIM/36 recognises each of its tables, whatever identity it carries")
{
    for (DiskRecords drive : {DiskRecords::Advanced36, DiskRecords::ThirtyMegabyte, DiskRecords::SixtyMegabyteR2toR4,
                              DiskRecords::SixtyMegabyteR5}) {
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
    std::vector<uint8_t> t = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyte);
    t[static_cast<std::size_t>(findRecord(t, 0xA2) + 5)] ^= 0x01;
    CHECK_FALSE(GuestLowStorage::emulatorDiskRecords(t.data(), static_cast<int>(t.size())).has_value());
}

TEST_CASE("The IPL diskette's owner names the release family")
{
    using G = GuestLowStorage;
    using F = GuestLowStorage::ReleaseFamily;
    CHECK(G::releaseFamilyForIplDisketteOwner("6001SS1R4VOL01") == F::R2toR4);
    CHECK(G::releaseFamilyForIplDisketteOwner("5727SS1R3VOL01") == F::R2toR4);
    CHECK(G::releaseFamilyForIplDisketteOwner("5727SS1R2VOL01") == F::R2toR4);
    CHECK(G::releaseFamilyForIplDisketteOwner("5727SS1R590V01") == F::R5);
    CHECK(G::releaseFamilyForIplDisketteOwner("5727SS15190V01") == F::R5);
    CHECK(G::releaseFamilyForIplDisketteOwner("5727SS65190V01") == F::R5);
    CHECK_FALSE(G::releaseFamilyForIplDisketteOwner("5727RG1R3VOL01").has_value());
    CHECK_FALSE(G::releaseFamilyForIplDisketteOwner("").has_value());
}

TEST_CASE("30 MB 5362: only a 5362 with a 30 MB volume gets the 30 MB records")
{
    const long long thirty = GuestLowStorage::kThirtyMegabyteSectors;
    CHECK(thirty == 122880);
    const std::vector<uint8_t> a36 = persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F));
    const std::vector<uint8_t> configured =
        persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyte));

    // A blank 30 MB disk IPLed from the disk, and one with SIM/36's table.
    CHECK(tableAfterIpl("5362", thirty) == configured);
    CHECK(tableAfterIpl("5362", thirty, configured) == configured);
    // An Advanced/36 table from before is replaced by the 30 MB one.
    CHECK(tableAfterIpl("5362", thirty, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F)) == configured);
    // Other sizes, and other models on 30 MB, keep the Advanced/36 records.
    CHECK(tableAfterIpl("5362", thirty + 10 * 2048) == a36);
    CHECK(tableAfterIpl("5362", 9000) == a36);
    std::vector<uint8_t> a36as5364 = persisted(GuestLowStorage::synthesizeUnitDefinitionTable(
        0x8D, {}, DiskRecords::Advanced36, GuestLowStorage::kStandardStorageKb5364));
    CHECK(tableAfterIpl("5364", thirty) == a36as5364);
    // A 30 MB table on a volume a 5364 now IPLs goes back to the Advanced/36's.
    CHECK(tableAfterIpl("5364", thirty, configured) == a36as5364);
}

TEST_CASE("30 MB 5362: what the IPL's walk makes of the 30 MB records")
{
    const std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::ThirtyMegabyte);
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

// ---- the 5362's 60 MB drive -------------------------------------------------

TEST_CASE("60 MB 5362: the adapter 2 and fixed-disk records, field by field")
{
    for (DiskRecords drive : {DiskRecords::SixtyMegabyteR2toR4, DiskRecords::SixtyMegabyteR5}) {
        CAPTURE(static_cast<int>(drive));
        const std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, drive);
        CHECK(findRecord(udt, 0xA7) == -1);
        const int dsa = findRecord(udt, 0x67);
        REQUIRE(dsa > 0);
        CHECK(bytesAt(udt, dsa + 1, 4) == std::vector<uint8_t>{0xFF, 0xA0, 0xFF, 0xFF});   // A0, the adapter itself
        CHECK(bytesAt(udt, dsa + 5, 3) == std::vector<uint8_t>{0x60, 0x05, 0x12});
        CHECK(bytesAt(udt, dsa + 8, 3) == std::vector<uint8_t>{0, 0, 10});   // no selectors, no configure area
        CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(dsa + 11), 10) == "DISK DSA 2");
        CHECK(GuestLowStorage::storageAdapter2Record() == bytesAt(udt, dsa, 21));

        const int disk = findRecord(udt, 0xA2);
        REQUIRE(disk == dsa + 21);            // the disk follows its adapter
        CHECK(bytesAt(udt, disk + 1, 4) == std::vector<uint8_t>{0xFF, 0xA0, 0x01, 0x01});  // A0, device 1, disk A
        CHECK(bytesAt(udt, disk + 5, 3) == std::vector<uint8_t>{0x64, 0x05, 0x12});
        CHECK(bytesAt(udt, disk + 8, 3) == std::vector<uint8_t>{3, 13, 11});
        const uint8_t blocks = drive == DiskRecords::SixtyMegabyteR5 ? 0x44 : 0x46;
        CHECK(bytesAt(udt, disk + 11, 3) == std::vector<uint8_t>{0x41, 0x43, blocks});
        CHECK(udt[disk + 14] == 0x81);        // one 60 MB drive on A0
        CHECK((udt[disk + 15] << 8 | udt[disk + 16]) == 887);   // cylinders
        CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(disk + 17), 9) == "S/N000000");
        CHECK(udt[disk + 26] == 0xA2);        // the first drive on adapter 2
        CHECK(storage::Ebcdic::toAscii(udt, static_cast<std::size_t>(disk + 27), 11) == "21ED DISK A");
        CHECK(GuestLowStorage::sixtyMegabyteDiskRecord(drive) == bytesAt(udt, disk, 38));

        // The diskette stays on adapter 1, as on a 30 MB 5362.
        const int dkt = findRecord(udt, 0xD2);
        REQUIRE(dkt == disk + 38);
        CHECK(bytesAt(udt, dkt, 25) == GuestLowStorage::eightInchDisketteRecord());
        // The system entry: 128K, and the disk's type and configuration code.
        CHECK((udt[0x0E] << 8 | udt[0x0F]) == 128 / 2);
        CHECK(udt[0x12] == 0xA2);
        CHECK(udt[0x13] == 0x81);
    }
}

TEST_CASE("60 MB 5362: only a 5362 with a 60 MB volume gets the 60 MB records")
{
    const long long sixty = GuestLowStorage::kSixtyMegabyteSectors;
    CHECK(sixty == 245760);
    const auto table = [](DiskRecords d) {
        return persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, d));
    };
    const std::vector<uint8_t> r2 = table(DiskRecords::SixtyMegabyteR2toR4);
    const std::vector<uint8_t> r5 = table(DiskRecords::SixtyMegabyteR5);
    const std::vector<uint8_t> a36 = table(DiskRecords::Advanced36);
    CHECK(r2 != r5);
    // A blank disk IPLed from the disk gets the R2-R4 records; after that the
    // release the volume's own table records is kept.
    CHECK(tableAfterIpl("5362", sixty) == r2);
    CHECK(tableAfterIpl("5362", sixty, r2) == r2);
    CHECK(tableAfterIpl("5362", sixty, r5) == r5);
    // A table with no 60 MB records says nothing about the release.
    CHECK(tableAfterIpl("5362", sixty, a36) == r2);
    CHECK(tableAfterIpl("5362", sixty, table(DiskRecords::ThirtyMegabyte)) == r2);
    // The sizes around it, and another model at this size.
    CHECK(tableAfterIpl("5362", sixty - 10) == a36);
    CHECK(tableAfterIpl("5362", sixty + 10) == a36);
    CHECK(tableAfterIpl("5364", sixty) == persisted(GuestLowStorage::synthesizeUnitDefinitionTable(
                                              0x8D, {}, DiskRecords::Advanced36,
                                              GuestLowStorage::kStandardStorageKb5364)));
}

TEST_CASE("60 MB 5362: what the IPL's walk makes of the 60 MB records")
{
    const std::vector<uint8_t> udt =
        GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::SixtyMegabyteR2toR4);
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()), false);
    CHECK(m.readByte(0x0851) == 0x01);        // one fixed disk: the adapter does not count
    CHECK(m.readByte(0x084A) == 0x81);
    CHECK((m.readByte(0x08B0) & 0x04) == 0);  // a diskette is present
}

TEST_CASE("5362: the attachment map marks the disk record's selectors")
{
    struct Case { long long sectors; std::vector<uint8_t> previous; std::vector<uint8_t> marked, unmarked; };
    const long long thirty = GuestLowStorage::kThirtyMegabyteSectors;
    const Case cases[] = {
        {thirty, {}, {0x0F, 0x42, 0x8F, 0x41, 0x45}, {0x43, 0x44}},
        {thirty + 10 * 2048, {}, {0x0F, 0x42, 0x8F}, {0x41, 0x44, 0x45}},
        // The 60 MB drive's disk support (43) in place of the 30 MB one's (42).
        {2 * thirty, {}, {0x0F, 0x43, 0x8F, 0x41, 0x46}, {0x42, 0x44, 0x45}},
        {2 * thirty, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F, {}, DiskRecords::SixtyMegabyteR5),
         {0x0F, 0x43, 0x8F, 0x41, 0x44}, {0x42, 0x45, 0x46}},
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

// ---- the 5364: its standard storage, and its Solar II drive ----------------

TEST_CASE("5364: the system entry describes the 5364's standard 1024K on every 5364")
{
    const std::vector<uint8_t> t = GuestLowStorage::synthesizeUnitDefinitionTable(
        0x8D, {}, DiskRecords::Advanced36, GuestLowStorage::kStandardStorageKb5364);
    CHECK((t[0x0E] << 8 | t[0x0F]) == 1024 / 2);
    CHECK(t[0x0E] == 0x02);
    CHECK(t[0x0F] == 0x00);
    // Whatever disk and whatever installed storage: the word is the type's
    // standard storage, not the installed amount.
    for (long long sectors : {9000LL, GuestLowStorage::kThirtyMegabyteSectors, GuestLowStorage::kSolarSectors,
                              200LL * 1024 * 1024 / 256}) {
        for (int kb : {256, 1024}) {
            CAPTURE(sectors);
            CAPTURE(kb);
            SparseVolume volume(sectors);
            configuration::EmulatorConfig config;
            config.model = "5364";
            config.applyModelHostDefaults();
            config.mainStorageKb = kb;
            config.commLines.clear();
            machine::MachineState state(1024 * 1024);
            monitor::Tracer trace;
            storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
            devices::DeviceSet devices(state, disk, trace);
            As36ControlStorageProcessor csp(state, config, devices, disk, trace);
            csp.bringUpControlProcessor();
            csp.iplMainProcessor();
            std::vector<uint8_t> udt(256);
            REQUIRE(disk.readSector(As36ControlStorageProcessor::kUdtSector, udt.data()));
            CHECK(udt[0x0E] == 0x02);
            CHECK(udt[0x0F] == 0x00);
            // The size block still describes the installed storage.
            CHECK(state.readHalf(0x0841) == kb / 2);
        }
    }
    // Other models keep the Advanced/36's 8192K, the 30 MB 5362 its 128K.
    CHECK(persisted(tableAfterIpl("5362", 9000))[0x0E] == 0x10);
    CHECK(persisted(tableAfterIpl("5360", 9000))[0x0E] == 0x10);
    CHECK(persisted(tableAfterIpl("advanced36", 9000))[0x0E] == 0x10);
}

TEST_CASE("5364 Solar II: the 30-byte disk record, field by field")
{
    CHECK(GuestLowStorage::kSolarSectors == 263900);
    const std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(
        0x8D, {}, DiskRecords::SolarII, GuestLowStorage::kStandardStorageKb5364);
    const int at = findRecord(udt, 0xA7);
    REQUIRE(at > 0);
    const std::vector<uint8_t> r = GuestLowStorage::solarDiskRecord();
    REQUIRE(r.size() == 30);
    CHECK(bytesAt(udt, at, 30) == r);
    CHECK(r[0] == 0xA7);
    CHECK(r[1] == 0xFF);                  // no class
    CHECK(r[2] == 0xB0);                  // the disk attachment
    CHECK(r[3] == 0x01);                  // drive 1
    CHECK(r[4] == 0x01);                  // disk A
    CHECK(bytesAt(udt, at + 5, 3) == std::vector<uint8_t>{0x64, 0x01, 0x11});
    CHECK(r[8] == 2);
    CHECK(r[9] == 10);
    CHECK(r[10] == 7);
    CHECK(r[11] == 0x41);                 // selectors
    CHECK(r[12] == 0x44);
    CHECK(r[13] == 0x31);                 // size code
    CHECK((r[14] << 16 | r[15] << 8 | r[16]) == 263900);   // capacity
    CHECK((r[17] << 8 | r[18]) == 580);   // data cylinders
    CHECK(r[19] == 7);                    // heads
    CHECK(r[20] == 65);                   // data sectors per track
    CHECK((r[21] << 8 | r[22]) == 455);   // data sectors per cylinder
    CHECK(storage::Ebcdic::toAscii(r, 23, 7) == " DISK A");
    // Only the disk and diskette records differ from the Advanced/36 table:
    // the diskette is the 5364's own 5.25-inch record.
    const std::vector<uint8_t> a36 = GuestLowStorage::synthesizeUnitDefinitionTable(
        0x8D, {}, DiskRecords::Advanced36, GuestLowStorage::kStandardStorageKb5364);
    const int old = findRecord(a36, 0xA7);
    CHECK(old == at);
    CHECK(bytesAt(a36, 0, at) == bytesAt(udt, 0, at));
    const int oldLength = 11 + a36[old + 8] + a36[old + 9] + a36[old + 10];
    CHECK(oldLength == 43);
    const int dkt = findRecord(udt, 0xD2);
    CHECK(dkt == at + 30);
    CHECK(bytesAt(udt, dkt, 25) == GuestLowStorage::fiveInchDisketteRecord());
    const int oldDkt = findRecord(a36, 0xD2);
    CHECK(oldDkt == old + oldLength);
    const int oldDktLength = 11 + a36[oldDkt + 8] + a36[oldDkt + 9] + a36[oldDkt + 10];
    CHECK(oldDktLength == 36);
    CHECK(std::vector<uint8_t>(a36.begin() + oldDkt + oldDktLength, a36.begin() + 600) ==
          std::vector<uint8_t>(udt.begin() + dkt + 25, udt.begin() + 600 - 13 - 11));
    // SIM/36 recognises it as its own.
    const auto found = GuestLowStorage::emulatorDiskRecords(udt.data(), static_cast<int>(udt.size()));
    REQUIRE(found.has_value());
    CHECK(*found == DiskRecords::SolarII);
    // The walk counts it as the fixed disk; the system entry's disk byte is 31.
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()), false);
    CHECK(m.readByte(0x0851) == 0x01);
    CHECK(m.readByte(0x084A) == 0x31);
}

TEST_CASE("5364 Solar II: only a 5364 with a Solar II-sized volume gets the record")
{
    const long long solar = GuestLowStorage::kSolarSectors;
    const std::vector<uint8_t> withSolar = persisted(GuestLowStorage::synthesizeUnitDefinitionTable(
        0x8D, {}, DiskRecords::SolarII, GuestLowStorage::kStandardStorageKb5364));
    const std::vector<uint8_t> without = persisted(GuestLowStorage::synthesizeUnitDefinitionTable(
        0x8D, {}, DiskRecords::Advanced36, GuestLowStorage::kStandardStorageKb5364));
    CHECK(tableAfterIpl("5364", solar) == withSolar);
    CHECK(tableAfterIpl("5364", solar + 10) == without);
    CHECK(tableAfterIpl("5364", solar - 10) == without);
    CHECK(tableAfterIpl("5364", 200LL * 1024 * 1024 / 256) == without);
    // A Solar II-sized volume on another model keeps that model's table.
    CHECK(tableAfterIpl("5362", solar) == persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F)));
    // A 5364 table on a volume a 5362 now IPLs, and the reverse, are SIM/36's
    // and are rewritten.
    CHECK(tableAfterIpl("5362", solar, GuestLowStorage::synthesizeUnitDefinitionTable(
                                           0x8D, {}, DiskRecords::SolarII, GuestLowStorage::kStandardStorageKb5364)) ==
          persisted(GuestLowStorage::synthesizeUnitDefinitionTable(0x8F)));
    CHECK(tableAfterIpl("5364", solar, GuestLowStorage::synthesizeUnitDefinitionTable(0x8F)) == withSolar);
}

TEST_CASE("5364 Solar II: the attachment map marks the disk record's selectors")
{
    for (long long sectors : {GuestLowStorage::kSolarSectors, GuestLowStorage::kSolarSectors + 10}) {
        CAPTURE(sectors);
        SparseVolume volume(sectors);
        configuration::EmulatorConfig config;
        config.model = "5364";
        config.applyModelHostDefaults();
        machine::MachineState state(1024 * 1024);
        monitor::Tracer trace;
        storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
        devices::DeviceSet devices(state, disk, trace);
        As36ControlStorageProcessor csp(state, config, devices, disk, trace);
        csp.bringUpControlProcessor();
        csp.iplMainProcessor();
        CHECK(state.readByte(0x0E00 + 0x44) == 0xFF);   // the model's own disk support
        CHECK(state.readByte(0x0E00 + 0x41) == (sectors == GuestLowStorage::kSolarSectors ? 0xFF : 0x00));
    }
}
