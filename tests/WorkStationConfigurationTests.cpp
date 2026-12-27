// The WSC table is found through the pointer record and the system
// configuration record, over synthetic volumes the test builds itself.
#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Storage/ByteOrder.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"
#include "Storage/WorkStationConfiguration.h"
#include "TempPath.h"

using namespace sim36::storage;
using WSC = WorkStationConfiguration;

namespace {

struct TempVolume {
    std::filesystem::path path;
    explicit TempVolume(const std::vector<uint8_t>& image)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-wsc-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
    }
    TempVolume(const TempVolume&) = delete;
    TempVolume& operator=(const TempVolume&) = delete;
    ~TempVolume() { std::filesystem::remove(path); }
};

uint8_t* at(std::vector<uint8_t>& img, long long sector) { return img.data() + sector * DiskBackend::kSectorBytes; }

// A volume with the pointer record naming the configuration record at
// 1-based `configOneBased`, which puts the WSC table `relative` sectors on,
// holding the given station IDs in order.
std::vector<uint8_t> synthetic(uint32_t configOneBased, uint32_t relative, const std::vector<std::string>& ids)
{
    std::vector<uint8_t> img(9000 * static_cast<std::size_t>(DiskBackend::kSectorBytes), 0);
    putBe24(at(img, WSC::kPointerRecordSector) + WSC::kOffConfigurationRecord, configOneBased);
    uint8_t* config = at(img, configOneBased - 1);
    const auto lib = Ebcdic::fromAscii("#CNFGLIB");
    std::copy(lib.begin(), lib.end(), config + WSC::kOffLibraryName);
    putBe24(config + WSC::kOffTableOffset, relative);
    uint8_t* table = at(img, configOneBased - 1 + relative);
    std::fill_n(table, WSC::kRecordBytes, 0x40);
    int slot = 1;
    for (const std::string& id : ids) {
        uint8_t* rec = table + slot * WSC::kRecordBytes;
        const auto key = Ebcdic::fromAscii(id);
        rec[0] = 0x31;
        rec[1] = key[0];
        rec[2] = key[1];
        rec[3] = id[0] == 'P' ? 0xE1 : 0xC0;
        rec[4] = 0xC0;
        slot++;
    }
    return img;
}

}  // namespace

TEST_CASE("wsc: the table is found through the configuration record (SSP 7.5's layout)")
{
    TempVolume v(synthetic(8231, 4, {"W1", "W2", "W3", "W4", "W5", "W6", "W7"}));
    DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
    CHECK(WSC::configurationRecordSector(disk) == 8230);
    CHECK(WSC::tableSector(disk) == 8234);
    auto w1 = WSC::findRecord(disk, "W1");
    REQUIRE(w1);
    CHECK(w1->sector == 8234);
    CHECK(w1->offset == 0x40);
    // Slots run on across sectors: W7 is slot 7, sector + 1 at C0.
    auto w7 = WSC::findRecord(disk, "w7");
    REQUIRE(w7);
    CHECK(w7->sector == 8235);
    CHECK(w7->offset == 0xC0);
}

TEST_CASE("wsc: an autoinstall layout moves the table and nothing is assumed")
{
    TempVolume v(synthetic(8231, 3, {"W1", "P1"}));
    DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
    CHECK(WSC::tableSector(disk) == 8233);
    auto p1 = WSC::findRecord(disk, "P1");
    REQUIRE(p1);
    CHECK(p1->sector == 8233);
    CHECK(p1->offset == 0x80);
    // The terminator ends the search: W2 is not configured.
    std::string why;
    CHECK_FALSE(WSC::findRecord(disk, "W2", &why));
    CHECK(why == "the WSC table at sector 8233 has no record for work station W2");
}

TEST_CASE("wsc: a moved configuration record is followed")
{
    TempVolume v(synthetic(8300, 5, {"W1", "W2"}));
    DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
    CHECK(WSC::configurationRecordSector(disk) == 8299);
    auto w2 = WSC::findRecord(disk, "W2");
    REQUIRE(w2);
    CHECK(w2->sector == 8304);
    CHECK(w2->offset == 0x80);
}

TEST_CASE("wsc: a volume without the records is refused, not guessed")
{
    SUBCASE("no configuration record behind the pointer")
    {
        auto img = synthetic(8231, 3, {"W1"});
        std::fill_n(at(img, 8230) + WSC::kOffLibraryName, 8, 0);
        TempVolume v(img);
        DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
        std::string why;
        CHECK_FALSE(WSC::findRecord(disk, "W1", &why));
        CHECK(why.find("not a system configuration record") != std::string::npos);
    }
    SUBCASE("the offset does not land on the table's blank slot")
    {
        auto img = synthetic(8231, 3, {"W1"});
        putBe24(at(img, 8230) + WSC::kOffTableOffset, 2);
        TempVolume v(img);
        DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
        std::string why;
        CHECK_FALSE(WSC::tableSector(disk, &why));
        CHECK(why.find("blank slot") != std::string::npos);
    }
    SUBCASE("the pointer names a sector past the end")
    {
        auto img = synthetic(8231, 3, {"W1"});
        putBe24(at(img, WSC::kPointerRecordSector) + WSC::kOffConfigurationRecord, 0x7FFFFF);
        TempVolume v(img);
        DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
        CHECK_FALSE(WSC::configurationRecordSector(disk));
    }
    SUBCASE("an ID longer than two characters")
    {
        TempVolume v(synthetic(8231, 3, {"W1"}));
        DiskBackend disk(v.path.string(), VolumeMode::ReadOnly);
        CHECK_FALSE(WSC::findRecord(disk, "W10"));
    }
}
