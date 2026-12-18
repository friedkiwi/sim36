// The paths only SSP 7.5 on an Advanced/36 reaches, which no volume that
// autoinstall builds from the bitsavers media exercises:
//
// - the unit definition table records only an Advanced/36's own power-on
//   writes (the LAN unit, the CSP and MSP storage records, the 3487 console)
//   and the walk's other arms no generated table has;
// - transient 3E, the hosted-M36 TFRM36 transfer list a display lent by the
//   host signs on with;
// - transient 37 operation 04, the date and time SSP 7.5's attended IPL sets.
//
// Every input here is synthetic, built from what the code reads: no bytes of
// an IBM volume or module.
#include <doctest/doctest.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/WorkStationIob.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"

using namespace sim36;
using namespace sim36::processors::controlstorage;

namespace {

// What the tracer wrote, read back from a temporary file.
struct Trace {
    // The tracer writes with fmt::print, which on glibc and Apple libc writes
    // straight into the FILE's buffer.  Reading back through the same FILE
    // and then writing again is not reliable there (macOS dropped every line
    // written after the first read), so the tracer gets a write-only stream
    // and text() reads the file through a separate handle.
    std::filesystem::path path;
    std::FILE* file = nullptr;
    monitor::Tracer tracer;

    Trace()
    {
        static std::atomic<int> serial{0};
        path = std::filesystem::temp_directory_path() /
               ("sim36-a36only-" + std::to_string(serial++) + "-" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".trace");
        file = std::fopen(path.string().c_str(), "wb");
        REQUIRE(file != nullptr);
        tracer.to(file);
        tracer.flags = monitor::TraceCsp;
    }
    Trace(const Trace&) = delete;
    Trace& operator=(const Trace&) = delete;
    ~Trace()
    {
        if (file != nullptr) std::fclose(file);
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
    std::string text() const
    {
        std::fflush(file);
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    bool has(const std::string& needle) const { return text().find(needle) != std::string::npos; }
};

// ---- unit definition table records ------------------------------------------

// One record: device id, class, record byte 3 (the disk arm's slot
// selector), unit, then the customize, configure and name areas, each
// preceded in the header by its length.
std::vector<uint8_t> udtRecord(uint8_t id, uint8_t cls, uint8_t unit, const std::vector<uint8_t>& customize = {},
                               const std::vector<uint8_t>& configure = {}, const std::vector<uint8_t>& name = {},
                               uint8_t byte3 = 0xFF)
{
    std::vector<uint8_t> r = {id, cls, 0xFF, byte3, unit, 0, 0, 0, static_cast<uint8_t>(customize.size()),
                              static_cast<uint8_t>(configure.size()), static_cast<uint8_t>(name.size())};
    r.insert(r.end(), customize.begin(), customize.end());
    r.insert(r.end(), configure.begin(), configure.end());
    r.insert(r.end(), name.begin(), name.end());
    return r;
}

// A system entry the walk accepts: customize[0] is the system identity,
// configure[7] the disk size byte, configure[8] bit 20 the 08B0 bit 40 gate,
// name[5..14] the serial number.
std::vector<uint8_t> systemEntry(uint8_t configure8 = 0x00)
{
    std::vector<uint8_t> configure(10, 0);
    configure[7] = 0x5A;
    configure[8] = configure8;
    std::vector<uint8_t> name = storage::Ebcdic::fromAscii("TEST SN/ABCDEFGHIJ");
    return udtRecord(0x01, 0xFF, 0xFF, {0x89}, configure, name);
}

// The 4 KB the IPL reads: the records, a zero device id, zeros.
std::vector<uint8_t> udtTable(const std::vector<std::vector<uint8_t>>& records)
{
    std::vector<uint8_t> table;
    for (const auto& r : records) table.insert(table.end(), r.begin(), r.end());
    table.resize(4096, 0);
    return table;
}

struct Walk {
    machine::MachineState m{1024 * 1024};
    Trace trace;

    explicit Walk(const std::vector<std::vector<uint8_t>>& records, bool hostedM36 = true)
    {
        std::vector<uint8_t> table = udtTable(records);
        GuestLowStorage::walkUnitDefinitionTable(m, trace.tracer, table.data(), static_cast<int>(table.size()),
                                                 hostedM36);
    }
    uint8_t at(int address) { return m.readByte(address); }
};

}  // namespace

TEST_CASE("UDT walk: a LAN unit 7 record files its configure bytes at 08DB and sets 086B bit 01 and 08B0 bit 08")
{
    Walk w({systemEntry(), udtRecord(0x75, 0xFF, 0x07, {}, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66})});
    CHECK(w.at(0x08DB) == 0x11);
    CHECK(w.at(0x08DC) == 0x22);
    CHECK(w.at(0x08DD) == 0x33);
    CHECK(w.at(0x08DE) == 0x44);
    CHECK(w.at(0x08DF) == 0x55);
    CHECK(w.at(0x08E0) == 0x80);   // the system entry's hosted bit; the sixth byte is not copied
    CHECK(w.at(0x086B) == 0x01);
    CHECK((w.at(0x08B0) & 0x08) == 0x08);
    CHECK(w.trace.has("LAN unit 7 (c1832450): 08DB..08DF=11 22 33 44 55, 086B |= 01, 08B0 |= 08"));
    CHECK(w.trace.has("UDT: 2 record(s) walked"));
}

TEST_CASE("UDT walk: LAN units 1 and 2 have slots at 0899 + 5n and unit bits; other units are ignored")
{
    Walk w({udtRecord(0x75, 0xFF, 0x01, {}, {0xA1, 0xA2, 0xA3, 0xA4, 0xA5}),
            udtRecord(0x75, 0xFF, 0x02, {}, {0xB1, 0xB2, 0xB3, 0xB4, 0xB5}),
            udtRecord(0x75, 0xFF, 0x03, {}, {0xC1, 0xC2, 0xC3, 0xC4, 0xC5})});
    for (int i = 0; i < 5; i++) {
        CAPTURE(i);
        CHECK(w.at(0x089E + i) == 0xA1 + i);
        CHECK(w.at(0x08A3 + i) == 0xB1 + i);
    }
    CHECK(w.at(0x086B) == (0x80 | 0x40));
    CHECK((w.at(0x08B0) & 0x08) == 0x08);
    CHECK(w.trace.has("LAN unit address 03 is none of 1, 2 or 7"));
    CHECK(w.at(0x08DB) == 0x00);
}

TEST_CASE("UDT walk: the CSP and MSP storage records (ids 10 and 20) are stepped over by their lengths")
{
    // Lengths of the storage records' own shape, 24 and 26 bytes; the disk
    // record after them must still be found at the right offset.
    const std::vector<uint8_t> csp = udtRecord(0x10, 0xFF, 0x00, {0x01, 0x02}, std::vector<uint8_t>(5, 0x33),
                                               std::vector<uint8_t>(6, 0x40));
    const std::vector<uint8_t> msp = udtRecord(0x20, 0xFF, 0x00, {0x01, 0x02, 0x03}, std::vector<uint8_t>(6, 0x44),
                                               std::vector<uint8_t>(6, 0x40));
    REQUIRE(csp.size() == 24);
    REQUIRE(msp.size() == 26);
    const std::vector<uint8_t> entry = systemEntry();
    Walk w({entry, csp, msp, udtRecord(0xA7, 0xFE, 0x01, {}, {0x00, 0x01, 0x02, 0x03}, {}, 0x01)});
    CHECK(w.trace.has("UDT: record 2 at +" + std::to_string(entry.size()) +
                      ", id 10 class FF, 24 bytes -> ignored (02..60 have no arm)"));
    CHECK(w.trace.has("UDT: record 3 at +" + std::to_string(entry.size() + 24) +
                      ", id 20 class FF, 26 bytes -> ignored (02..60 have no arm)"));
    CHECK(w.trace.has("UDT: record 4 at +" + std::to_string(entry.size() + 50) + ", id A7"));
    CHECK(w.at(0x0851) == 1);
    const std::size_t total = entry.size() + 24 + 26 + 15;
    CHECK(w.trace.has("UDT: 4 record(s) walked, " + std::to_string(total) + " bytes"));
}

TEST_CASE("UDT walk: the 3487 console (id C2, class C0) never reaches the class dispatch")
{
    Walk w({udtRecord(0xC2, 0xC0, 0xFF, {0x00, 0x17, 0x05}, {0x45})});
    CHECK(w.trace.has("id C2 class C0, 15 bytes -> ignored (B3..D1 have no arm)"));
    // The class C0 arm would have written the language id and 08B2 bit 40.
    CHECK(w.at(0x097F) == 0x00);
    CHECK(w.at(0x0849) == 0x00);
    CHECK((w.at(0x08B2) & 0x40) == 0x00);
}

TEST_CASE("UDT walk: the system entry files the identity, disk size and serial, and gates 08B0 bit 40")
{
    Walk plain({systemEntry(0x00)}, false);
    CHECK(plain.at(0x0850) == 0x89);
    CHECK(plain.at(0x08BD) == 0x89);
    CHECK(plain.at(0x084A) == 0x5A);
    // "TEST SN/ABCDEFGHIJ": name[5..8] = "SN/A", [9..12] = "BCDE", [13..14] = "FG".
    const std::vector<uint8_t> name = storage::Ebcdic::fromAscii("TEST SN/ABCDEFGHIJ");
    for (int i = 0; i < 4; i++) CHECK(plain.at(0x08BF + i) == name[static_cast<std::size_t>(5 + i)]);
    for (int i = 0; i < 6; i++) CHECK(plain.at(0x0898 + i) == name[static_cast<std::size_t>(9 + i)]);
    CHECK((plain.at(0x08B0) & 0x40) == 0x00);
    CHECK((plain.at(0x08E0) & 0x80) == 0x00);   // not hosted

    Walk gated({systemEntry(0x20)});
    CHECK((gated.at(0x08B0) & 0x40) == 0x40);
    CHECK((gated.at(0x08E0) & 0x80) == 0x80);
}

TEST_CASE("UDT walk: the class arms of device id 61 and the language substitution")
{
    // Class 40, class C0 with language 23 (substituted to 32), classes 90,
    // A0, B0 and a class none of them matches.
    Walk w({udtRecord(0x61, 0x40, 0xFF), udtRecord(0x61, 0xC0, 0xFF, {0x00, 23, 0x07}, {0x05}),
            udtRecord(0x61, 0x90, 0xFF), udtRecord(0x61, 0xA0, 0xFF), udtRecord(0x61, 0xB0, 0xFF),
            udtRecord(0x61, 0x50, 0xFF), udtRecord(0xB2, 0xFF, 0x10)});
    CHECK(w.at(0x080B) == 0x9F);
    CHECK(w.at(0x097F) == 32);
    CHECK(w.at(0x0980) == 0x07);
    CHECK(w.at(0x0849) == (0x05 | 0x20));
    CHECK(w.at(0x08B1) == (0x10 | 0x20));
    CHECK(w.at(0x08B2) == (0x80 | 0x40));
    CHECK((w.at(0x08BC) & 0x0A) == 0x0A);
    CHECK(w.trace.has("class 90 (c183232c): 0849 |= 20"));
    CHECK(w.trace.has("08C4 NOT written"));
    CHECK(w.trace.has("08C5 NOT written"));
    CHECK(w.trace.has("08C6 NOT written"));
    CHECK(w.trace.has("device id 61 class 50 matches none of 40/C0/90/A0/B0"));

    // The other substitutions, and a right-to-left language sets 0849 bit 02.
    const std::pair<uint8_t, uint8_t> mapped[] = {{64, 16}, {65, 34}, {71, 34}, {66, 54}, {72, 54},
                                                  {70, 147}, {151, 160}, {9, 9}};
    for (const auto& p : mapped) {
        CAPTURE(int(p.first));
        Walk lang({udtRecord(0x61, 0xC0, 0xFF, {0x00, p.first, 0x00}, {0x00})});
        CHECK(lang.at(0x097F) == p.second);
        CHECK((lang.at(0x0849) & 0x02) == 0x00);
    }
    for (uint8_t rtl : {uint8_t{36}, uint8_t{37}, uint8_t{38}, uint8_t{98}}) {
        CAPTURE(int(rtl));
        Walk lang({udtRecord(0x61, 0xC0, 0xFF, {0x00, rtl, 0x00}, {0x00})});
        CHECK((lang.at(0x0849) & 0x02) == 0x02);
    }
}

TEST_CASE("UDT walk: disk address slots, both tape units and device id 71")
{
    Walk w({udtRecord(0xA7, 0xFE, 0x01, {}, {0x00, 0x11, 0x12, 0x13}, {}, 0x02),
            udtRecord(0xA7, 0xFE, 0x02, {}, {0x00, 0x21, 0x22, 0x23}, {}, 0x03),
            udtRecord(0xA7, 0xFE, 0x03, {}, {0x00, 0x31, 0x32, 0x33}, {}, 0x04),
            udtRecord(0xB1, 0xFF, 0x00), udtRecord(0xB1, 0xFF, 0x01), udtRecord(0xB1, 0xFF, 0x05),
            udtRecord(0x71, 0xFF, 0x00), udtRecord(0xA9, 0xFF, 0x00), udtRecord(0x72, 0xFF, 0x00),
            udtRecord(0x7A, 0xFF, 0x00), udtRecord(0xD3, 0xFF, 0x00)});
    CHECK(w.at(0x0851) == 3);
    const uint8_t slots[] = {0x11, 0x12, 0x13, 0x21, 0x22, 0x23, 0x31, 0x32, 0x33};
    for (int i = 0; i < 9; i++) CHECK(w.at(0x0A7B + i) == slots[i]);
    CHECK(w.at(0x086C) == 0x03);
    CHECK(w.at(0x08B6) == 0x08);
    CHECK((w.at(0x08BC) & 0x02) == 0x02);
    CHECK(w.trace.has("unit 05 -> no 086C bit"));
    CHECK((w.at(0x08B0) & 0x08) == 0x08);
    CHECK(w.trace.has("jump table entry 2 for device id A9 is c1832028, the advance tail"));
    CHECK(w.trace.has("62..70 and 72..74 have no arm"));
    CHECK(w.trace.has("76..7F and 83..A6 have no arm"));
    CHECK(w.trace.has("device id is outside 1..210"));
    // No diskette record: the walk's "no diskette" bit stays set.
    CHECK((w.at(0x08B0) & 0x04) == 0x04);
}

TEST_CASE("UDT walk: communications interface codes 21 and AC, and units above 4")
{
    Walk w({udtRecord(0x80, 0xFF, 0x01, {}, {0x02, 0x00, 0x21, 0x00, 0x00}),
            udtRecord(0x81, 0xFF, 0x02, {}, {0x00, 0x00, 0xAC, 0x00, 0x00}),
            udtRecord(0x82, 0xFF, 0x05, {}, {0x00, 0x00, 0x24, 0x00, 0x00}),
            udtRecord(0x82, 0xFF, 0x06, {}, {0x00, 0x00, 0x99, 0x00, 0x00})});
    // Unit 1, code 21: the bit and the bit shifted right four, and 08AF bit
    // 02 because configure[0] has 02.  Unit 2, code AC: the shifted bit only.
    CHECK(w.at(0x086F) == (0x80 | 0x08 | 0x04));
    CHECK(w.at(0x08AF) == 0x02);
    // Unit 5, code 24: its bit (08) shifted left four into 086E.
    CHECK(w.at(0x086E) == 0x80);
    // Every unit's bit in 0820..0822; unit 6 files no interface bit.
    for (int i = 0; i < 3; i++) CHECK(w.at(0x0820 + i) == (0x80 | 0x40 | 0x08 | 0x04));
    CHECK(w.trace.has("interface code 99 -> no interface bit"));
    CHECK(w.at(0x0870) == 0x02);   // unit 1's slot at 086B + 5
}

// ---- transients 3E and 37 -----------------------------------------------------

namespace {

struct EmptyVolume {
    std::filesystem::path path;

    EmptyVolume()
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-a36only-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    EmptyVolume(const EmptyVolume&) = delete;
    EmptyVolume& operator=(const EmptyVolume&) = delete;
    ~EmptyVolume() { std::filesystem::remove(path); }
};

// An Advanced/36 control processor over 128K of zeroed storage with one
// task block at 1000 whose request block is 1100, as the CSP tests use.
struct Csp {
    static constexpr int kTask = 0x1000;
    static constexpr int kRequest = 0x1100;
    EmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state{128 * 1024};
    Trace trace;
    storage::DiskBackend disk;
    devices::DeviceSet devices{state, disk, trace.tracer};
    As36ControlStorageProcessor csp{state, config, devices, disk, trace.tracer};

    explicit Csp(const std::string& iplType = "unattend") : disk(volume.path.string(), storage::VolumeMode::ReadOnly)
    {
        config.iplType = iplType;
        std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
        memory[kTask] = 0xE3;
        memory[kTask + 1] = 0xC2;
        memory[kTask + TaskBlock::kOffRequestBlock + 1] = static_cast<uint8_t>(kRequest >> 8);
        std::string failure;
        REQUIRE(csp.restoreCheckpointMemory(memory, kTask, kRequest, failure));
    }

    bool transient(uint8_t id, uint8_t inline2 = 0, uint8_t inline3 = 0)
    {
        SvcRequest r;
        r.r = 0x50;
        r.inline1 = id;
        r.inline2 = inline2;
        r.inline3 = inline3;
        return csp.svc(r);
    }

    // Transient 37 with its untranslated block at `block`.
    bool timeOfDay(int block)
    {
        state.msp.pactXr1 = 0x00;
        state.msp.xr1 = static_cast<uint16_t>(block);
        return transient(0x37);
    }

    // Transient 3E for the display at `unit`: function and subfunction
    // inline, the unit in WR4, the destination in XR1.  Returns WR5.
    uint16_t transferM36(uint8_t function, uint8_t subFunction, int unit, int destination, bool& ok)
    {
        state.msp.wr[4] = static_cast<uint16_t>(unit);
        state.msp.wr[5] = 0xEEEE;
        RequestBlock::writeWr(state, kRequest, 4, static_cast<uint16_t>(unit));
        RequestBlock::writeWr(state, kRequest, 5, 0xEEEE);
        state.msp.pactXr1 = 0x00;
        state.msp.xr1 = static_cast<uint16_t>(destination);
        ok = transient(0x3E, function, subFunction);
        return RequestBlock::readWr(state, kRequest, 5);
    }

    // A configured display's unit block on the shared unit block queue: the
    // TU eyecatcher, +5/+6 = 80 40, work-station class, the unit at +0C, and
    // a W-id at +4E that its OC block at +53 repeats after D6C3.
    int configuredDisplay(int unit, int tub = 0x4000, int oc = 0x4200, uint16_t key = 0x0101)
    {
        state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
        state.writeByte(tub + 5, 0x80);
        state.writeByte(tub + 6, 0x40);
        state.writeByte(tub + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
        state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, static_cast<uint8_t>(unit));
        state.writeAddr24(tub + 0x4B, 0);
        state.writeHalf(tub + 0x4E, key);
        state.writeAddr24(tub + 0x53, oc);
        state.writeHalf(oc, 0xD6C3);
        state.writeHalf(oc + 2, key);
        state.writeAddr24(GuestLowStorage::queueHeader(GuestLowStorage::kSharedUnitBlockQueue), tub);
        return tub;
    }
};

std::vector<uint8_t> bytesAt(machine::MachineState& m, int at, int length)
{
    std::vector<uint8_t> b;
    for (int i = 0; i < length; i++) b.push_back(m.readByte(at + i));
    return b;
}

}  // namespace

TEST_CASE("TFRM36 payload: flags, blank-filled names, the user at +8 and +40, thirty zeros")
{
    std::vector<uint8_t> p = As36ControlStorageProcessor::tfrm36GuestPayload(" ab c ", true);
    REQUIRE(p.size() == 80);
    CHECK(p[0] == 0x01);
    CHECK(p[1] == 0x01);
    for (int i = 2; i < 8; i++) CHECK(p[static_cast<std::size_t>(i)] == 0x00);
    const std::vector<uint8_t> user = storage::Ebcdic::fromAscii("ABC");
    for (int i = 0; i < 3; i++) {
        CHECK(p[static_cast<std::size_t>(8 + i)] == user[static_cast<std::size_t>(i)]);
        CHECK(p[static_cast<std::size_t>(40 + i)] == user[static_cast<std::size_t>(i)]);
    }
    for (int i = 11; i < 40; i++) CHECK(p[static_cast<std::size_t>(i)] == 0x40);
    for (int i = 43; i < 50; i++) CHECK(p[static_cast<std::size_t>(i)] == 0x40);
    for (int i = 50; i < 80; i++) CHECK(p[static_cast<std::size_t>(i)] == 0x00);

    // Eight characters fit the S/36 user, ten the OS/400 one.
    std::vector<uint8_t> longer = As36ControlStorageProcessor::tfrm36GuestPayload("abcdefghijkl", false);
    const std::vector<uint8_t> name = storage::Ebcdic::fromAscii("ABCDEFGHIJKL");
    CHECK(longer[0] == 0x00);
    for (int i = 0; i < 8; i++) CHECK(longer[static_cast<std::size_t>(8 + i)] == name[static_cast<std::size_t>(i)]);
    for (int i = 0; i < 10; i++) CHECK(longer[static_cast<std::size_t>(40 + i)] == name[static_cast<std::size_t>(i)]);
    CHECK(longer[16] == 0x40);   // menu, blank

    std::vector<uint8_t> nobody = As36ControlStorageProcessor::tfrm36GuestPayload("", false);
    for (int i = 8; i < 50; i++) CHECK(nobody[static_cast<std::size_t>(i)] == 0x40);
}

TEST_CASE("transient 3E answers no station, no transfer list, then the bound display's list")
{
    Csp m;
    constexpr int destination = 0x6000;
    bool ok = false;

    // A function other than 01 and 02 is refused.
    m.transferM36(0x03, 0x00, 0x01, destination, ok);
    CHECK_FALSE(ok);
    CHECK(m.csp.lastRefusal().find("function 03 is neither 01 (nuRtvTfrM36) nor 02 (nuEndTfrM36)") != std::string::npos);

    // No configured display at the unit: WR5 = 00FE.
    CHECK(m.transferM36(0x01, 0x02, 0x01, destination, ok) == 0x00FE);
    CHECK(ok);
    CHECK(m.trace.has("no station/display"));

    // A configured display that no transfer has been bound to: 00FF, and
    // nothing is copied.
    const int tub = m.configuredDisplay(0x01);
    CHECK(m.transferM36(0x01, 0x02, 0x01, destination, ok) == 0x00FF);
    CHECK(ok);
    CHECK(m.state.readByte(destination + 1) == 0x00);
    CHECK(m.trace.has("display has no transfer plist"));

    // The host lends the display with AUTOSIGNON(*YES): the list is present,
    // and subfunction 02 copies the 80 bytes to saved XR1.
    bool pending = true;
    REQUIRE(m.csp.beginM36WorkStationTransfer(tub, true, false, "test", pending));
    CHECK_FALSE(pending);
    CHECK(m.csp.isM36WorkStationTransferReady(tub, true));
    CHECK((m.state.readByte(tub + 0x87) & 0x0C) == 0x08);
    CHECK(m.transferM36(0x01, 0x02, 0x01, destination, ok) == 0x0003);
    CHECK(ok);
    // The bare machine has no station at the unit, so the user is blank.
    CHECK(bytesAt(m.state, destination, 80) == As36ControlStorageProcessor::tfrm36GuestPayload("", true));
    CHECK(m.trace.has("AUTOSIGNON(*YES)"));

    // Function 02 (end) and a retrieve with another subfunction answer 03
    // and copy nothing.
    m.state.writeByte(destination, 0x5A);
    CHECK(m.transferM36(0x02, 0x00, 0x01, destination, ok) == 0x0003);
    CHECK(m.transferM36(0x01, 0x01, 0x01, destination, ok) == 0x0003);
    CHECK(m.state.readByte(destination) == 0x5A);
    CHECK(m.trace.has("nuEndTfrM36 station 01"));

    // The lent display goes away: the next answer is "no list" again.
    REQUIRE(m.csp.endM36WorkStationTransfer(tub, "test"));
    CHECK(m.transferM36(0x01, 0x02, 0x01, destination, ok) == 0x00FF);
}

TEST_CASE("transient 3E: a bind pended behind controller work answers only once it completes")
{
    Csp m;
    constexpr int destination = 0x6000;
    const int tub = m.configuredDisplay(0x02);
    bool ok = false;
    bool pending = false;

    REQUIRE(m.csp.beginM36WorkStationTransfer(tub, false, true, "test", pending));
    CHECK(pending);
    CHECK(m.transferM36(0x01, 0x02, 0x02, destination, ok) == 0x00FF);

    REQUIRE(m.csp.completePendingM36WorkStationTransfer("test"));
    CHECK(m.csp.isM36WorkStationTransferReady(tub, false));
    CHECK(m.transferM36(0x01, 0x02, 0x02, destination, ok) == 0x0003);
    CHECK(m.state.readByte(destination) == 0x00);   // AUTOSIGNON(*NO)
    CHECK(m.state.readByte(destination + 1) == 0x01);

    // A unit block that is not a configured display is not bound.
    CHECK_FALSE(m.csp.beginM36WorkStationTransfer(0x5000, true, false, "test", pending));
}

TEST_CASE("transient 37 operation 04 sets the guest date and time from packed +2..+7")
{
    Csp m;
    constexpr int block = 0x2000;
    // 13:45:30 on 18 December 2026.
    const std::vector<uint8_t> when = {0x04, 0xEE, 0x13, 0x45, 0x30, 0x26, 0x12, 0x18};
    for (std::size_t i = 0; i < when.size(); i++) m.state.writeByte(block + static_cast<int>(i), when[i]);
    REQUIRE(m.timeOfDay(block));
    CHECK(m.state.readByte(block + 1) == 0x00);
    machine::GuestClock::Civil now = m.state.clock.timeOfDay();
    CHECK(now.year == 2026);
    CHECK(now.month == 12);
    CHECK(now.day == 18);
    CHECK(now.hour == 13);
    CHECK(now.minute == 45);
    CHECK(now.second >= 30);
    CHECK(now.second <= 35);
    CHECK(m.trace.has("operation 04 -> +1 = 00, guest clock set to 13:45:30 2026-12-18"));

    // Operation 05 reads back what 04 set.
    m.state.writeByte(block, 0x05);
    REQUIRE(m.timeOfDay(block));
    CHECK(m.state.readByte(block + 2) == 0x13);
    CHECK(m.state.readByte(block + 3) == 0x45);
    CHECK(m.state.readByte(block + 5) == 0x26);
    CHECK(m.state.readByte(block + 6) == 0x12);
    CHECK(m.state.readByte(block + 7) == 0x18);

    // A two-digit year of 40 or more is 19yy; 29 February in a leap year.
    const std::vector<uint8_t> leap = {0x04, 0xEE, 0x08, 0x00, 0x00, 0x88, 0x02, 0x29};
    for (std::size_t i = 0; i < leap.size(); i++) m.state.writeByte(block + static_cast<int>(i), leap[i]);
    REQUIRE(m.timeOfDay(block));
    now = m.state.clock.timeOfDay();
    CHECK(now.year == 1988);
    CHECK(now.month == 2);
    CHECK(now.day == 29);
}

TEST_CASE("transient 37 operation 04 refuses what is not a packed date and time and leaves the block")
{
    struct Bad { const char* why; std::vector<uint8_t> fields; };   // +2..+7
    const Bad cases[] = {
        {"29 February 2025", {0x10, 0x00, 0x00, 0x25, 0x02, 0x29}},
        {"hour 24", {0x24, 0x00, 0x00, 0x26, 0x01, 0x01}},
        {"minute 60", {0x10, 0x60, 0x00, 0x26, 0x01, 0x01}},
        {"month 13", {0x10, 0x00, 0x00, 0x26, 0x13, 0x01}},
        {"day 0", {0x10, 0x00, 0x00, 0x26, 0x01, 0x00}},
        {"31 April", {0x10, 0x00, 0x00, 0x26, 0x04, 0x31}},
        {"a digit above 9", {0x1A, 0x00, 0x00, 0x26, 0x01, 0x01}},
    };
    for (const Bad& b : cases) {
        CAPTURE(b.why);
        Csp m;
        constexpr int block = 0x2000;
        m.state.writeByte(block, 0x04);
        m.state.writeByte(block + 1, 0xEE);
        for (std::size_t i = 0; i < b.fields.size(); i++) m.state.writeByte(block + 2 + static_cast<int>(i), b.fields[i]);
        const machine::GuestClock::Civil before = m.state.clock.timeOfDay();
        CHECK_FALSE(m.timeOfDay(block));
        CHECK(m.csp.lastRefusal().find("which is not a packed time and date; block UNCHANGED") != std::string::npos);
        CHECK(m.state.readByte(block + 1) == 0xEE);
        CHECK(m.state.clock.timeOfDay().year == before.year);
    }
}

TEST_CASE("transient 37: operations outside 01..0B answer 80; operation 0A reports the manual key")
{
    for (uint8_t op : {uint8_t{0x00}, uint8_t{0x0C}, uint8_t{0xFF}}) {
        CAPTURE(int(op));
        Csp m;
        m.state.writeByte(0x2000, op);
        REQUIRE(m.timeOfDay(0x2000));
        CHECK(m.state.readByte(0x2001) == 0x80);
    }

    Csp unattended("unattend");
    unattended.state.writeByte(0x2000, 0x0A);
    unattended.state.writeByte(0x2001, 0xEE);
    REQUIRE(unattended.timeOfDay(0x2000));
    CHECK(unattended.state.readByte(0x2001) == 0x00);

    Csp attended("attend");
    attended.state.writeByte(0x2000, 0x0A);
    REQUIRE(attended.timeOfDay(0x2000));
    CHECK(attended.state.readByte(0x2001) == 0x02);
}
