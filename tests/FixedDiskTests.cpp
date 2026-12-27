// The fixed-disk device over a synthetic volume: IOB decode, the A0/A4
// completions, A1 reads into real and translated buffers, A2 writes, A3 scans.
#include <doctest/doctest.h>

#include <csignal>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>

#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "Devices/IoBlock.h"
#include "Devices/VirtualFixedDisk.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "Storage/ByteOrder.h"
#include "Storage/Ebcdic.h"
#include "Storage/Library.h"
#include "Storage/Vtoc.h"
#include "TempPath.h"

using namespace sim36;
using devices::IoBlock;
using devices::VirtualFixedDisk;
using processors::controlstorage::Ecm;
using storage::DiskBackend;

namespace {

struct Volume {
    std::filesystem::path path;
    explicit Volume(int sectors)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-disk-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> img(static_cast<std::size_t>(sectors) * DiskBackend::kSectorBytes, 0);
        for (int s = 0; s < sectors; ++s)
            for (int i = 0; i < DiskBackend::kSectorBytes; ++i)
                img[static_cast<std::size_t>(s) * DiskBackend::kSectorBytes + static_cast<std::size_t>(i)] =
                    static_cast<uint8_t>((s * 7 + i) & 0xFF);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    }
    Volume(const Volume&) = delete;
    Volume& operator=(const Volume&) = delete;
    ~Volume() { std::filesystem::remove(path); }
};

void buildIob(machine::MachineState& m, int iob, int command, int modifier, int sector0, int count, int buffer)
{
    for (int i = 0; i < 48; ++i) m.writeByte(iob + i, 0);
    m.writeByte(iob + IoBlock::kOffCommand, static_cast<uint8_t>(command));
    m.writeByte(iob + IoBlock::kOffCommandModifier, static_cast<uint8_t>(modifier));
    m.writeAddr24(iob + IoBlock::kOffDiskSector, sector0 + 1);   // 1-based on the wire
    m.writeAddr24(iob + IoBlock::kOffDiskCount, count - 1);
    m.writeAddr24(iob + IoBlock::kOffDataBuffer, buffer);
}

}  // namespace

TEST_CASE("fixed disk: command 00, A0 and A4 complete without a transfer")
{
    Volume v(100);
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    DiskBackend d(v.path.string(), storage::VolumeMode::ReadOnly);
    VirtualFixedDisk disk(m, d, t);
    const int iob = 0x600;
    for (int command : {VirtualFixedDisk::kCommandCompleteDefault,
                        VirtualFixedDisk::kCommandComplete,
                        VirtualFixedDisk::kCommandCompleteAlt}) {
        buildIob(m, iob, command, 0, 5, 1, 0x2000);
        CHECK(disk.execute(iob, 0));
        CHECK(Ecm::isComplete(m, iob));
        CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x40);
        CHECK(m.readAddr24(iob + IoBlock::kOffDiskSectorWork) == 6);
    }
    CHECK(disk.readsIssued() == 0);
}

TEST_CASE("fixed disk: A1 reads sectors into a real buffer and leaves the work sector on the last one")
{
    Volume v(100);
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    DiskBackend d(v.path.string(), storage::VolumeMode::ReadOnly);
    VirtualFixedDisk disk(m, d, t);
    const int iob = 0x600;
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, 10, 2, 0x2000);
    REQUIRE(disk.execute(iob, 0));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x40);
    CHECK(m.readByte(0x2000) == static_cast<uint8_t>((10 * 7) & 0xFF));
    CHECK(m.readByte(0x2100) == static_cast<uint8_t>((11 * 7) & 0xFF));
    CHECK(m.readAddr24(iob + IoBlock::kOffDiskSectorWork) == 12);   // 1-based last sector
    CHECK(disk.sectorsRead() == 2);
    CHECK(disk.lastReadSector() == 10);
    CHECK(disk.lastRead().size() == 512);
    // A 1-based sector of zero is a resident page, not an error.
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, -1, 1, 0x3000);
    CHECK(disk.execute(iob, 0));
    CHECK(m.readByte(0x3000) == 0);
    // Past the end of the volume is refused with completion 4.
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, 99, 2, 0x3000);
    CHECK_FALSE(disk.execute(iob, 0));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x44);
}

TEST_CASE("fixed disk: a translated buffer is resolved through task group 0 page by page")
{
    Volume v(100);
    machine::MachineState m(64 * 1024, 1024 * 1024);
    monitor::Tracer t;
    DiskBackend d(v.path.string(), storage::VolumeMode::ReadOnly);
    VirtualFixedDisk disk(m, d, t);
    m.atr[machine::MachineState::kAtrTaskGroup0 + 1] = 0x0030;   // logical 0x0800 -> real 0x18000
    m.atr[machine::MachineState::kAtrTaskGroup0 + 2] = 0x0007;   // logical 0x1000 -> real 0x03800
    const int iob = 0x600;
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, 3, 8, 0x800F00);   // 2 KB crossing the page boundary
    REQUIRE(disk.execute(iob, 0));
    CHECK(m.readByte(0x18700) == static_cast<uint8_t>((3 * 7) & 0xFF));   // logical 0F00 is page 1 offset 700
    CHECK(m.readByte(0x03800) == static_cast<uint8_t>(((3 + 1) * 7 + 0) & 0xFF));   // second sector's byte 0 lands on page 2
    // An unmapped page refuses the whole transfer.
    m.atr[machine::MachineState::kAtrTaskGroup0 + 2] = machine::MachineState::kAtrProtect;
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, 3, 8, 0x800F00);
    CHECK_FALSE(disk.execute(iob, 0));
}

TEST_CASE("fixed disk: A2 writes, fills and wraps; read-only volumes refuse")
{
    Volume v(100);
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    const int iob = 0x600;
    {
        DiskBackend d(v.path.string(), storage::VolumeMode::ReadOnly);
        VirtualFixedDisk disk(m, d, t);
        buildIob(m, iob, VirtualFixedDisk::kCommandWrite, 0, 1, 1, 0x2000);
        CHECK_FALSE(disk.execute(iob, 0));
        CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x44);
    }
    {
        DiskBackend d(v.path.string(), storage::VolumeMode::Overlay);
        VirtualFixedDisk disk(m, d, t);
        for (int i = 0; i < 256; ++i) m.writeByte(0x2000 + i, 0xAA);
        buildIob(m, iob, VirtualFixedDisk::kCommandWrite, 0, 1, 1, 0x2000);
        REQUIRE(disk.execute(iob, 0));
        uint8_t back[256];
        REQUIRE(d.readSector(1, back));
        CHECK(back[5] == 0xAA);
        // Fill: byte 13 is the fill character, not a buffer address.
        buildIob(m, iob, VirtualFixedDisk::kCommandWrite, IoBlock::kModifierFill, 2, 2, 0x5B0000);
        REQUIRE(disk.execute(iob, 0));
        REQUIRE(d.readSector(3, back));
        CHECK(back[0] == 0x5B);
        // Wrap: one 256-byte area is the source of every sector.
        for (int i = 0; i < 256; ++i) m.writeByte(0x2000 + i, 0x77);
        buildIob(m, iob, VirtualFixedDisk::kCommandWrite, IoBlock::kModifierWrap, 10, 3, 0x2000);
        REQUIRE(disk.execute(iob, 0));
        REQUIRE(d.readSector(12, back));
        CHECK(back[100] == 0x77);
        CHECK(disk.sectorsWritten() == 6);
    }
}

TEST_CASE("fixed disk: A3 scan finds a key and reports equal versus satisfied")
{
    Volume v(100);
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    DiskBackend d(v.path.string(), storage::VolumeMode::Overlay);
    VirtualFixedDisk disk(m, d, t);
    // Lay five 51-byte entries per sector with 9-byte keys, as a library
    // directory does, into sectors 20..22.
    uint8_t sector[256] = {0};
    for (int s = 0; s < 3; ++s) {
        for (int e = 0; e < 5; ++e) {
            const uint8_t key = static_cast<uint8_t>(0xC1 + s * 5 + e);   // 'A'..
            for (int k = 0; k < 9; ++k) sector[e * 51 + k] = key;
        }
        d.writeSector(20 + s, sector);
    }
    const int iob = 0x600;
    auto scanFor = [&](uint8_t key, int relation) {
        buildIob(m, iob, VirtualFixedDisk::kCommandScan, relation, 20, 3, 0x2000);
        m.writeByte(iob + IoBlock::kOffScanFirstKey, 0);
        m.writeByte(iob + IoBlock::kOffScanKeyLength, 8);
        m.writeByte(iob + IoBlock::kOffScanLastKey, 0xD4);
        m.writeByte(iob + IoBlock::kOffScanKeyGap, 0x2A);
        for (int k = 0; k < 9; ++k) m.writeByte(0x2000 + k, key);
        return disk.execute(iob, 0);
    };
    REQUIRE(scanFor(0xC8, IoBlock::kScanEqual));                 // 'H', sector 21 entry 2
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x44);
    CHECK(m.readAddr24(iob + IoBlock::kOffDiskSectorWork) == 22);   // 1-based sector 21
    CHECK(m.readByte(iob + IoBlock::kOffScanHit) == 2 * 51 + 8);
    CHECK(m.readByte(0x2000 + 51) == 0xC7);                     // the whole sector replaced the argument
    REQUIRE(scanFor(0xC8, IoBlock::kScanHighOrEqual));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x44);
    REQUIRE(scanFor(0xC0, IoBlock::kScanHighOrEqual));         // below every key: first key satisfies
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x40);
    REQUIRE(scanFor(0xF0, IoBlock::kScanEqual));                // no hit is code 2, not an error
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x42);
    CHECK_FALSE(scanFor(0xC8, IoBlock::kScanId));
}

TEST_CASE("fixed disk: a sector the host cannot read is a permanent error and never reaches the guest")
{
    Volume v(100);
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    DiskBackend d(v.path.string(), storage::VolumeMode::ReadOnly);
    VirtualFixedDisk disk(m, d, t);
    // The image shrinks under the attach: sectors 50.. are still inside the
    // volume the guest was told about, but the host has nothing to read.
    std::filesystem::resize_file(v.path, 50 * DiskBackend::kSectorBytes);
    const int iob = 0x600;

    for (int i = 0; i < 512; ++i) m.writeByte(0x2000 + i, 0xEE);
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, 49, 2, 0x2000);
    CHECK_FALSE(disk.execute(iob, 0));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == (0x40 | VirtualFixedDisk::kCompletionPermanentError));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x41);
    CHECK(m.readByte(0x2000) == 0xEE);   // not even the sector that did read
    CHECK(m.readByte(0x2100) == 0xEE);
    CHECK(disk.sectorsRead() == 0);

    // The buffer is validated before the volume is read: a bad buffer is
    // the refusal (44), not the data check the unreadable sector would be.
    buildIob(m, iob, VirtualFixedDisk::kCommandRead, 0, 60, 1, 0x7FFF00);
    CHECK_FALSE(disk.execute(iob, 0));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x44);

    // Scan: the unreadable sector stops the scan with the same error; the
    // buffer keeps its argument and no stale or uninitialised image lands.
    buildIob(m, iob, VirtualFixedDisk::kCommandScan, IoBlock::kScanHighOrEqual, 49, 3, 0x2000);
    m.writeByte(iob + IoBlock::kOffScanFirstKey, 0);
    m.writeByte(iob + IoBlock::kOffScanKeyLength, 0);
    m.writeByte(iob + IoBlock::kOffScanLastKey, 0);
    m.writeByte(iob + IoBlock::kOffScanKeyGap, 0);
    m.writeByte(0x2000, 0xFF);   // above every byte of sector 49, so sector 50 is reached
    for (int i = 1; i < 256; ++i) m.writeByte(0x2000 + i, 0xEE);
    CHECK_FALSE(disk.execute(iob, 0));
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x41);
    CHECK(m.readByte(0x2000) == 0xFF);
    CHECK(m.readByte(0x2001) == 0xEE);
}

#ifndef _WIN32
TEST_CASE("fixed disk: a sector the host cannot write is a permanent error, not completion 0")
{
    Volume v(100);
    machine::MachineState m(64 * 1024);
    monitor::Tracer t;
    const int iob = 0x600;
    DiskBackend d(v.path.string(), storage::VolumeMode::ReadWrite);
    VirtualFixedDisk disk(m, d, t);
    for (int i = 0; i < 512; ++i) m.writeByte(0x2000 + i, 0xAA);

    // A file-size limit below the target makes the host write fail with
    // EFBIG, the way a full or failing disk would.
    rlimit saved{};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &saved) == 0);
    auto* previous = std::signal(SIGXFSZ, SIG_IGN);
    rlimit small = saved;
    small.rlim_cur = 20 * DiskBackend::kSectorBytes + 1;
    REQUIRE(setrlimit(RLIMIT_FSIZE, &small) == 0);
    buildIob(m, iob, VirtualFixedDisk::kCommandWrite, 0, 19, 2, 0x2000);   // sector 19 fits, 20 does not
    const bool accepted = disk.execute(iob, 0);
    setrlimit(RLIMIT_FSIZE, &saved);
    std::signal(SIGXFSZ, previous);

    CHECK_FALSE(accepted);
    CHECK(m.readByte(iob + Ecm::kOffCompletion) == 0x41);
    CHECK(m.readAddr24(iob + IoBlock::kOffDiskSectorWork) == 20);   // 1-based: sector 19 was written
    CHECK(disk.sectorsWritten() == 0);
    CHECK(d.sync());
}
#endif

namespace {

// Separate path per test so concurrent test binaries never share a lock.
std::filesystem::path scratchImage(const char* tag, std::size_t bytes)
{
    auto path = std::filesystem::temp_directory_path() /
                (std::string("sim36-lock-") + tag + "-" + std::to_string(std::random_device{}()) + ".img");
    std::ofstream out(path, std::ios::binary);
    std::vector<char> zero(bytes, 0);
    out.write(zero.data(), static_cast<std::streamsize>(zero.size()));
    return path;
}

// A one-sided 3740 "Diskette 1": a 26 x 128 label track carrying VOL1 in
// label sector 7 with a blank (128-byte) physical record length code, and
// one 26 x 128 data cylinder.
std::filesystem::path scratchDiskette(const char* tag)
{
    auto path = scratchImage(tag, 0);
    std::vector<uint8_t> img(2 * 26 * 128, 0x40);
    uint8_t* vol1 = img.data() + 6 * 128;
    vol1[0] = 0xE5; vol1[1] = 0xD6; vol1[2] = 0xD3; vol1[3] = 0xF1;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
    return path;
}

}  // namespace

TEST_CASE("disk backend: one writer or any number of readers, locked on the image itself")
{
    using storage::VolumeMode;
    const auto path = scratchImage("fixed", 20 * DiskBackend::kSectorBytes);
    const std::string p = path.string();
    // A sidecar left by an older build, or by a crash, blocks nothing.
    { std::ofstream stale(p + ".lock"); stale << "99999\n"; }
    {
        DiskBackend writer(p, VolumeMode::ReadWrite);
        CHECK_THROWS_WITH_AS(DiskBackend(p, VolumeMode::ReadWrite),
                             doctest::Contains("already attached by another emulator"), std::runtime_error);
        CHECK_THROWS_AS(DiskBackend(p, VolumeMode::ReadOnly), std::runtime_error);
        CHECK_THROWS_AS(DiskBackend(p, VolumeMode::Overlay), std::runtime_error);
        // The lock follows the file, not how its path is spelled.
        const std::string other = (path.parent_path() / "." / path.filename()).string();
        CHECK_THROWS_AS(DiskBackend(other, VolumeMode::ReadWrite), std::runtime_error);
        uint8_t sector[DiskBackend::kSectorBytes] = {};
        CHECK(writer.writeSector(3, sector));
        CHECK(writer.sync());
    }
    {
        DiskBackend a(p, VolumeMode::ReadOnly);
        DiskBackend b(p, VolumeMode::Overlay);
        CHECK_THROWS_WITH_AS(DiskBackend(p, VolumeMode::ReadWrite),
                             doctest::Contains("already attached by another emulator"), std::runtime_error);
    }
    // Released on detach.
    CHECK_NOTHROW(DiskBackend(p, VolumeMode::ReadWrite));
    std::filesystem::remove(p + ".lock");
    std::filesystem::remove(path);
}

TEST_CASE("disk backend: an image that is not a whole number of sectors is refused")
{
    const auto path = scratchImage("partial", 20 * DiskBackend::kSectorBytes + 100);
    CHECK_THROWS_WITH_AS(DiskBackend(path.string(), storage::VolumeMode::ReadOnly),
                         doctest::Contains("not a whole number of 256-byte sectors"), std::runtime_error);
    // Refusing it released the lock.
    std::filesystem::resize_file(path, 20 * DiskBackend::kSectorBytes);
    {
        // Detached before the file is removed: Windows will not remove an open file.
        DiskBackend d(path.string(), storage::VolumeMode::ReadWrite);
        CHECK(d.sectorCount() == 20);
    }
    std::filesystem::remove(path);
}

TEST_CASE("diskette backend: a writable medium is locked exclusive, a read-only one shared")
{
    using storage::DisketteBackend;
    const auto path = scratchDiskette("diskette");
    const std::string p = path.string();
    std::string why;
    {
        auto writer = DisketteBackend::open(p, false, why);
        REQUIRE_MESSAGE(writer, why);
        CHECK_FALSE(DisketteBackend::open(p, false, why));
        CHECK(why.find("already inserted") != std::string::npos);
        CHECK_FALSE(DisketteBackend::open(p, true, why));
        CHECK_THROWS_AS(DiskBackend(p, storage::VolumeMode::ReadOnly), std::runtime_error);
        const uint8_t record[128] = {0x5A};
        REQUIRE(writer->writeRecord(1, 0, 1, record, 128, why));
        CHECK(writer->sync());
    }
    {
        auto a = DisketteBackend::open(p, true, why);
        REQUIRE_MESSAGE(a, why);
        auto b = DisketteBackend::open(p, true, why);
        REQUIRE_MESSAGE(b, why);
        CHECK_FALSE(DisketteBackend::open(p, false, why));
        std::vector<uint8_t> back;
        REQUIRE(a->readRecord(1, 0, 1, back));
        CHECK(back[0] == 0x5A);
    }
    auto again = DisketteBackend::open(p, false, why);
    CHECK(again);
    again.reset();
    std::filesystem::remove(path);
}

TEST_CASE("library directory: entries are relative to the extent and stop past the directory")
{
    Volume v(200);
    DiskBackend d(v.path.string(), storage::VolumeMode::Overlay);
    storage::VtocEntry lib;
    lib.name = "#RPGLIB";
    lib.type = storage::VtocEntryType::Library;
    lib.extentSector = 100;
    lib.allocatedSectors = 50;
    uint8_t sector[256] = {0};
    // Sector 101: two entries, O #AU002 at relative 10 (12 sectors, link 0800) and P PROC1.
    auto entry = [&](int e, uint8_t type, const char* name, int rel, int sectors, int link) {
        uint8_t* o = sector + e * 51;
        o[0] = type;
        auto n = storage::Ebcdic::fromAscii(name);
        for (int i = 0; i < 8; ++i) o[1 + i] = i < static_cast<int>(n.size()) ? n[i] : 0x40;
        storage::putBe24(o + 9, static_cast<uint32_t>(rel));
        o[12] = static_cast<uint8_t>(sectors);
        storage::putBe16(o + 13, static_cast<uint16_t>(link));
        o[0x13] = 0x00;
    };
    entry(0, 0xD6, "#AU002", 10, 12, 0x0800);
    entry(1, 0xD7, "PROC1", 30, 2, 0);
    entry(2, 0xD6, "BOGUS", 99, 1, 0);   // relative sector past the extent: skipped
    d.writeSector(101, sector);
    std::fill(sector, sector + 256, 0);
    d.writeSector(102, sector);           // an empty sector ends the directory
    entry(0, 0xE2, "LATE", 20, 1, 0);
    d.writeSector(103, sector);           // never reached
    auto members = storage::LibraryDirectory::read(d, lib, 64);
    REQUIRE(members.size() == 2);
    CHECK(members[0].kind == 'O');
    CHECK(members[0].name == "#AU002");
    CHECK(members[0].relativeSector == 10);
    CHECK(members[0].sectors == 12);
    CHECK(members[0].linkAddress == 0x0800);
    CHECK(members[0].absoluteSector(lib) == 110);
    CHECK(members[1].kind == 'P');
}
