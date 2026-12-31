// Work space allocation (SVC 2C/2D) as the translation heap and the emulator
// layer do it: a space grows by moving when a run ends past sb+16, a Q bit 7
// request waits for space and is issued again when a free posts it, map
// entries are bounded by sb+18 from their displacement, and a translated
// device buffer is resolved through the request block's map table.  All
// storage here is synthetic.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/VirtualWorkstation.h"
#include "Devices/WorkStationIob.h"
#include "Host/StationBackend.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/GuestHeap.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/MapParameterList.h"
#include "Processors/ControlStorage/ProgramBlock.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Processors/ControlStorage/TaskWorkArea.h"
#include "Processors/ControlStorage/WrkParameterList.h"
#include "Storage/DiskBackend.h"

namespace sim36::processors::controlstorage {

// The test's view of the private steps a transfer would have taken.
struct WorkSpaceTestAccess {
    static void ownTranslationFile(As36ControlStorageProcessor& c, int rb) { c.createTranslationFile(rb, "test"); }
    static bool complete(As36ControlStorageProcessor& c, int iob)
    {
        return c.postRetainedWorkStationCompletion(iob, nullptr, "test");
    }
    static void rebuild(As36ControlStorageProcessor& c, int tb) { c.buildTranslationRegisters(tb); }
};

}  // namespace sim36::processors::controlstorage

using namespace sim36;
using namespace sim36::processors::controlstorage;

namespace {

constexpr int kPage = machine::MachineState::kPageBytes;

struct WorkSpaceVolume {
    std::filesystem::path path;
    explicit WorkSpaceVolume(int sectors)
    {
        // A blank volume in the test's working directory, not the shared
        // temporary directory.
        path = std::filesystem::current_path() /
               ("sim36-ws-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(static_cast<std::size_t>(sectors) * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    WorkSpaceVolume(const WorkSpaceVolume&) = delete;
    WorkSpaceVolume& operator=(const WorkSpaceVolume&) = delete;
    ~WorkSpaceVolume() { std::filesystem::remove(path); }
};

// Two tasks over 8 MB: A (priority 80) is running, B (priority 40) is ready
// behind it.  Each has a request block, a program block whose module is
// pages 1E..1F, and a map table at rb+64.  A task work area extent with base
// identifier 0 starts at sector 16 of a scratch volume, so the factory's
// swap areas (relative sector + 1) resolve.
struct WorkSpaceCsp {
    // Clear of the system queue space (2000..FFFF), which the factory uses.
    static constexpr int kTaskA = 0x30000, kRbA = 0x30100, kPbA = 0x30400;
    static constexpr int kTaskB = 0x30800, kRbB = 0x30900, kPbB = 0x30C00;
    static constexpr int kQh = 0x31000;
    static constexpr int kList = 0x1E00;   // below the system queue space
    static constexpr int kLoadPage = 0x1E;   // the modules: logical and real F000..FFFF
    static constexpr int kBaseSector = 16;

    WorkSpaceVolume volume{256};
    configuration::EmulatorConfig config;
    machine::MachineState state{8 * 1024 * 1024};   // module and work space frames live at 700000..7FFFFF
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadWrite};
    devices::DeviceSet devices{state, disk, trace};
    As36ControlStorageProcessor csp{state, config, devices, disk, trace};

    WorkSpaceCsp()
    {
        std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
        std::string failure;
        REQUIRE(csp.restoreCheckpointMemory(memory, kTaskA, kRbA, failure));
        task(kTaskA, kRbA, kPbA, 0x80);
        task(kTaskB, kRbB, kPbB, 0x40);
        // Both on queue 39 (all tasks) and queue 40 (ready), A first.
        state.writeAddr24(GuestLowStorage::queueHeader(39), kTaskA);
        state.writeAddr24(kTaskA + TaskBlock::kOffQueue39Link, kTaskB);
        state.writeAddr24(GuestLowStorage::queueHeader(40), kTaskA);
        state.writeAddr24(kTaskA + TaskBlock::kOffQueue40Link, kTaskB);
        state.writeAddr24(GuestLowStorage::queueHeader(37), kTaskA);

        WorkSpaceTestAccess::ownTranslationFile(csp, kRbA);
        WorkSpaceTestAccess::ownTranslationFile(csp, kRbB);

        state.writeHalf(kQh + TaskWorkAreaQueue::kOffEyecatcher, TaskWorkAreaQueue::kEyecatcher);
        state.writeByte(kQh + TaskWorkAreaQueue::kOffBaseIdentifier, 0);
        state.writeAddr24(kQh + TaskWorkAreaQueue::kOffBaseSector, kBaseSector);
        state.writeAddr24(GuestLowStorage::queueHeader(TaskWorkAreaQueue::kAnchorHeader), kQh);
    }

    void task(int tb, int rb, int pb, uint8_t priority)
    {
        state.writeHalf(tb, TaskBlock::kEyecatcher);
        state.writeAddr24(tb + TaskBlock::kOffRequestBlock, rb);
        state.writeByte(tb + TaskBlock::kOffPriority, priority);
        state.writeHalf(rb, GuestLowStorage::kEyeRequestBlock);
        state.writeByte(rb + RequestBlock::kOffLengthUnits, 0x20);   // 512 bytes: room for a map table
        state.writeAddr24(rb + RequestBlock::kOffProgramBlock, pb);
        state.writeHalf(pb, GuestLowStorage::kEyeProgramBlock);
        state.writeByte(pb + ProgramBlock::kOffLoadPage, kLoadPage);
        state.writeHalf(pb + ProgramBlock::kOffPageCount, 2);
    }

    // SVC 35 unconditional create of a system work space of `pages` pages
    // with a task work area swap area; the storage block comes back in XR1.
    int createWorkSpace(int pages, uint8_t type = 0x02)
    {
        const int bytes = pages * kPage;
        state.writeByte(kList + WrkParameterList::kOffCommand, WrkParameterList::kUnconditionalCreate);
        state.writeByte(kList + WrkParameterList::kOffType, type);
        state.writeAddr24(kList + WrkParameterList::kOffSizeBytes, bytes);
        state.writeByte(kList + WrkParameterList::kOffFlags, 0x00);
        state.msp.pactXr1 = 0x00;
        state.msp.xr1 = static_cast<uint16_t>(kList);
        SvcRequest r;
        r.r = 0x35;
        const bool ok = csp.svc(r);
        INFO(csp.lastRefusal());
        REQUIRE(ok);
        REQUIRE(state.msp.psr() == 0x01);
        return (state.msp.pactXr1 << 16) | state.msp.xr1;
    }

    // SVC 35 delete of the system work space of `type`.
    void deleteWorkSpace(uint8_t type = 0x02)
    {
        state.writeByte(kList + WrkParameterList::kOffCommand, WrkParameterList::kDelete);
        state.writeByte(kList + WrkParameterList::kOffType, type);
        state.writeAddr24(kList + WrkParameterList::kOffSizeBytes, 0);
        state.writeByte(kList + WrkParameterList::kOffFlags, 0x00);
        state.msp.pactXr1 = 0x00;
        state.msp.xr1 = static_cast<uint16_t>(kList);
        SvcRequest r;
        r.r = 0x35;
        REQUIRE(csp.svc(r));
        REQUIRE(state.msp.psr() == 0x01);
    }

    // Put a free run of `sectors` at displacement `at` on the base 0
    // header's free chain, as SSP does when it gives the heap its extent.
    void freeRun(int element, int at, int sectors)
    {
        for (int i = 0; i < TaskWorkAreaElement::kBytes; i++) state.writeByte(element + i, 0);
        state.writeByte(element + TaskWorkAreaElement::kOffBaseIdentifier, 0);
        state.writeHalf(element + TaskWorkAreaElement::kOffDisplacement, static_cast<uint16_t>(at));
        state.writeHalf(element + TaskWorkAreaElement::kOffSectors, static_cast<uint16_t>(sectors));
        state.writeAddr24(element + TaskWorkAreaElement::kOffNext, state.readAddr24(kQh + TaskWorkAreaQueue::kOffFreeChain));
        state.writeAddr24(kQh + TaskWorkAreaQueue::kOffFreeChain, element);
    }

    // The base 0 header's free chain as (displacement, sectors) pairs.
    std::vector<std::pair<int, int>> freeChain()
    {
        std::vector<std::pair<int, int>> runs;
        int e = state.readAddr24(kQh + TaskWorkAreaQueue::kOffFreeChain);
        for (int n = 0; e != 0 && n < 64; n++) {
            runs.emplace_back(state.readHalf(e + TaskWorkAreaElement::kOffDisplacement),
                              state.readHalf(e + TaskWorkAreaElement::kOffSectors));
            e = state.readAddr24(e + TaskWorkAreaElement::kOffNext);
        }
        return runs;
    }

    // SVC 33 for `sectors`: the relative address in XR2, or -1 on High.
    int taskWorkArea(int sectors)
    {
        state.msp.wr[6] = static_cast<uint16_t>(sectors);
        SvcRequest r;
        r.r = 0x33;
        REQUIRE(csp.svc(r));
        if (state.msp.psr() != 0x01) return -1;
        return (state.msp.pactXr2 << 16) | state.msp.xr2;
    }

    // Map logical pages start..start+pages-1 of `rb` onto `block` from page
    // `displacement`, as entry `index` of its map table.
    void map(int rb, int pb, int index, int start, int pages, int displacement, int block)
    {
        MapTable::write(state, MapTable::base(state, rb, pb) + index * MapTable::kEntryBytes, start, pages, displacement,
                        block);
        if (MapTable::count(state, rb) <= index) MapTable::setCount(state, rb, index + 1);
    }

    // SVC 2C on `sb` for `length` bytes with Q byte `q`: the answer in XR1,
    // or -1 when the PSR is not Equal.
    int assign(int sb, int length, uint8_t q = 0x00)
    {
        state.msp.pactXr1 = static_cast<uint8_t>(sb >> 16);
        state.msp.xr1 = static_cast<uint16_t>(sb);
        state.msp.wr[6] = static_cast<uint16_t>(length);
        SvcRequest r;
        r.r = 0x2C;
        r.q = q;
        const bool ok = csp.svc(r);
        INFO(csp.lastRefusal());
        REQUIRE(ok);
        if (state.msp.psr() != 0x01) return -1;
        return (state.msp.pactXr1 << 16) | state.msp.xr1;
    }

    void release(int sb, int area, int length)
    {
        state.msp.pactXr1 = static_cast<uint8_t>(area >> 16);
        state.msp.xr1 = static_cast<uint16_t>(area);
        state.msp.pactXr2 = static_cast<uint8_t>(sb >> 16);
        state.msp.xr2 = static_cast<uint16_t>(sb);
        state.msp.wr[6] = static_cast<uint16_t>(length);
        SvcRequest r;
        r.r = 0x2D;
        REQUIRE(csp.svc(r));
    }

    uint16_t atr(int logicalPage) const { return state.atr[machine::MachineState::kAtrTaskGroup0 + logicalPage]; }
    int realOf(int logical) const
    {
        return (atr(logical >> 11) << 11) | (logical & (kPage - 1));
    }
};

}  // namespace

TEST_CASE("work space heap: a run may be placed past the end and taken once the space has grown")
{
    WorkSpaceHeap heap(kPage);
    REQUIRE(heap.allocate(0x700) == 0);
    // 0x100 is free at 0x700; a 0x200 run fits only past the end.
    CHECK(heap.place(0x200, false, kPage) == -1);
    CHECK(heap.place(0x200, false, 2 * kPage) == 0x700);
    CHECK(heap.place(0x100, false, 2 * kPage) == 0x700);
    CHECK(heap.place(0x200, false, 0x800 + 0xC0) == -1);   // the limit bounds the search
    CHECK_FALSE(heap.take(0x700, 0x200));                   // not until the space is larger
    heap.grow(2 * kPage);
    CHECK(heap.capacity() == 2 * kPage);
    CHECK(heap.available() == 0x900);
    CHECK(heap.take(0x700, 0x200));
    CHECK(heap.available() == 0x700);
    CHECK_FALSE(heap.take(0x700, 0x40));                    // already assigned
    CHECK(heap.free(0x700, 0x200));
    CHECK(heap.free(0, 0x700));
    CHECK(heap.allocate(2 * kPage) == 0);
}

// The assign grows the space: a run
// that ends past sb+16 moves the work space to a larger task work area
// allocation, keeps its bytes, and rebuilds the registers of every task
// whose map names the block.
TEST_CASE("SVC 2C grows a full work space instead of answering Low")
{
    WorkSpaceCsp m;
    const int sb = m.createWorkSpace(1);
    REQUIRE(m.state.readHalf(sb + StorageBlock::kOffSizePages) == 1);
    const int oldSwap = m.state.readAddr24(sb + StorageBlock::kOffDiskAddress);
    REQUIRE(oldSwap != 0);
    m.map(WorkSpaceCsp::kRbA, WorkSpaceCsp::kPbA, 0, 8, 4, 0, sb);
    m.map(WorkSpaceCsp::kRbB, WorkSpaceCsp::kPbB, 0, 8, 4, 0, sb);

    const int first = m.assign(sb, 0x400);
    CHECK(first == 0x800000 + 0);   // sb+12 is 0: displacement is the answer
    REQUIRE(m.atr(8) != machine::MachineState::kAtrProtect);
    m.state.writeByte(m.realOf(0x4000 + 0x3FF), 0x5A);
    CHECK(m.assign(sb, 0x400) == 0x800400);

    // The space is full.  The third assign would have been Low; now the
    // space grows to two pages and the run is the second page.
    m.state.writeByte(WorkSpaceCsp::kRbB + 44, 0);
    const int third = m.assign(sb, 0x400);
    CHECK(third == 0x800800);
    CHECK(m.state.readHalf(sb + StorageBlock::kOffSizePages) == 2);
    CHECK(m.state.readHalf(sb + StorageBlock::kOffPagesMapped) == 2);
    CHECK(m.state.readAddr24(sb + StorageBlock::kOffDiskAddress) != oldSwap);
    // The task's registers reach the new page, and the old one kept its
    // bytes.
    CHECK(m.atr(9) != machine::MachineState::kAtrProtect);
    CHECK(m.state.readByte(m.realOf(0x4000 + 0x3FF)) == 0x5A);
    m.state.writeByte(m.realOf(0x4800 + 0x3FF), 0xA5);
    CHECK(m.state.readByte(m.realOf(0x4800 + 0x3FF)) == 0xA5);

    // Space past the second page is still assignable, and a free makes the
    // first run available again.
    CHECK(m.assign(sb, 0x400) == 0x800C00);
    m.release(sb, first, 0x400);
    CHECK(m.assign(sb, 0x400) == 0x800000);
}

// The assign's answer is (base + displacement) << 6 with the translated bit:
// every bit of it, so a space past 64 KB answers above 80FFFF.
TEST_CASE("SVC 2C answers past 64 KB of work space without truncating")
{
    WorkSpaceCsp m;
    const int sb = m.createWorkSpace(33);
    for (int i = 0; i < 32; i++) REQUIRE(m.assign(sb, 0x800) == 0x800000 + i * 0x800);
    CHECK(m.assign(sb, 0x800) == 0x810000);
}

// The whole space in one assign before any table exists
// marks sb+8 bit 01; init clears it again once sb+18 covers the space.
TEST_CASE("SVC 2C takes a whole work space in one piece and init completes it")
{
    WorkSpaceCsp m;
    const int sb = m.createWorkSpace(2);
    CHECK(m.assign(sb, 2 * kPage) == 0x800000);
    CHECK((m.state.readByte(sb + StorageBlock::kOffFlags) & StorageBlock::kFlagWholeSpaceAssigned) != 0);
    CHECK(m.state.readHalf(sb + StorageBlock::kOffPagesMapped) == 2);
    m.release(sb, 0x800000, 2 * kPage);
    CHECK((m.state.readByte(sb + StorageBlock::kOffFlags) & StorageBlock::kFlagWholeSpaceAssigned) == 0);
}

// The work-space assign's Low arms: no Q bit 7, a mapped address,
// or a program's region; and the assign's 4000 when the growth cannot move a
// space that has no task work area allocation.
TEST_CASE("SVC 2C answers Low when it may not wait")
{
    WorkSpaceCsp m;
    constexpr int sb = 0x33000;   // no swap area: the growth declines
    m.state.writeHalf(sb + StorageBlock::kOffEyecatcher, GuestLowStorage::kEyeSystemBlock);
    m.state.writeByte(sb + StorageBlock::kOffType, 0x02);
    m.state.writeHalf(sb + StorageBlock::kOffSizePages, 1);
    REQUIRE(m.assign(sb, 0x800) == 0x800000);

    CHECK(m.assign(sb, 0x40) == -1);
    CHECK(m.state.msp.psr() == 0x02);   // Low
    CHECK(m.assign(sb, 0x40, 0x04 | 0x01) == -1);   // a mapped address, Q bit 7 too
    CHECK(m.state.msp.psr() == 0x02);
    CHECK((m.state.readByte(sb + StorageBlock::kOffFlags) & StorageBlock::kFlagSpaceWaiter) == 0);
    CHECK(m.state.readByte(WorkSpaceCsp::kTaskA + TaskBlock::kOffState) == 0);
}

// Q bit 7: the work-space assign sets sb+8 bit 20 and the general wait waits
// on 4000; the work-space free posts it, and the dispatcher issues the SVC 2C again.
TEST_CASE("SVC 2C with Q bit 7 waits for space and is issued again when another task frees some")
{
    WorkSpaceCsp m;
    constexpr int sb = 0x33000;
    m.state.writeHalf(sb + StorageBlock::kOffEyecatcher, GuestLowStorage::kEyeSystemBlock);
    m.state.writeByte(sb + StorageBlock::kOffType, 0x02);
    m.state.writeHalf(sb + StorageBlock::kOffSizePages, 1);
    REQUIRE(m.assign(sb, 0x800) == 0x800000);

    // A asks for 0x100 with Q bit 7: it waits, and B is dispatched.
    m.state.msp.pactXr1 = static_cast<uint8_t>(sb >> 16);
    m.state.msp.xr1 = static_cast<uint16_t>(sb);
    m.state.msp.wr[6] = 0x100;
    SvcRequest wait;
    wait.r = 0x2C;
    wait.q = 0x01;
    REQUIRE(m.csp.svc(wait));
    CHECK((m.state.readByte(sb + StorageBlock::kOffFlags) & StorageBlock::kFlagSpaceWaiter) != 0);
    CHECK((m.state.readByte(WorkSpaceCsp::kTaskA + TaskBlock::kOffState) & 0x0C) == 0x0C);
    CHECK(m.state.readHalf(WorkSpaceCsp::kTaskA + TaskBlock::kOffGeneralWaitMask) == 0x4000);
    REQUIRE(m.csp.currentTaskBlock() == WorkSpaceCsp::kTaskB);

    // B frees the space: the post readies A, which outranks B, and A's
    // SVC 2C is issued again and finds the space.
    m.release(sb, 0x800000, 0x800);
    CHECK((m.state.readByte(sb + StorageBlock::kOffFlags) & StorageBlock::kFlagSpaceWaiter) == 0);
    CHECK(m.csp.currentTaskBlock() == WorkSpaceCsp::kTaskA);
    CHECK(m.state.readByte(WorkSpaceCsp::kRbA + RequestBlock::kOffPsr) == 0x01);
    CHECK(RequestBlock::readXr1Field(m.state, WorkSpaceCsp::kRbA) == 0x800000);
    CHECK((m.state.readByte(WorkSpaceCsp::kTaskA + TaskBlock::kOffState) & 0x0C) == 0);
}

// The ATR rebuild maps min(count, sb+18) pages FROM the
// entry's displacement: an entry that starts at page 1 of a block whose
// high-water mark is 2 maps two pages, not one.
TEST_CASE("the ATR rebuild bounds a work space map entry by sb+18 pages from its displacement")
{
    WorkSpaceCsp m;
    const int sb = m.createWorkSpace(3);
    m.state.writeHalf(sb + StorageBlock::kOffPagesMapped, 2);
    m.map(WorkSpaceCsp::kRbA, WorkSpaceCsp::kPbA, 0, 8, 2, 1, sb);
    // An assign that does not raise the mark rebuilds nothing; force the
    // rebuild through the transfer-free path: the high-water growth.
    m.state.writeHalf(sb + StorageBlock::kOffPagesMapped, 0);
    REQUIRE(m.assign(sb, 2 * kPage) == 0x800000);   // mark 0 -> 2, rebuild
    CHECK(m.state.readHalf(sb + StorageBlock::kOffPagesMapped) == 2);
    CHECK(m.atr(8) != machine::MachineState::kAtrProtect);
    CHECK(m.atr(9) != machine::MachineState::kAtrProtect);
    CHECK(m.atr(10) == machine::MachineState::kAtrProtect);
}

// The buffer translation: a translated device buffer is found through the
// issuing request block's map table, last entry first, then its module's
// pages - never through the live registers - and the transfer runs on
// through the block it lands in.
TEST_CASE("SVC 51 resolves a translated buffer through the request block's map table")
{
    WorkSpaceCsp m;
    for (int sector = 0; sector < 4; ++sector) {
        std::vector<uint8_t> data(storage::DiskBackend::kSectorBytes, static_cast<uint8_t>(0xC0 + sector));
        REQUIRE(m.disk.writeSector(200 + sector, data.data()));
    }
    const int sb = m.createWorkSpace(2);
    // An older entry maps page 9 elsewhere; the newer one wins.
    constexpr int other = 0x34000;
    m.state.writeHalf(other, GuestLowStorage::kEyeProgramBlock);
    m.state.writeByte(other + ProgramBlock::kOffLoadPage, 0x1C);
    m.state.writeHalf(other + ProgramBlock::kOffPageCount, 1);
    m.map(WorkSpaceCsp::kRbA, WorkSpaceCsp::kPbA, 0, 9, 1, 0, other);
    m.map(WorkSpaceCsp::kRbA, WorkSpaceCsp::kPbA, 1, 8, 2, 0, sb);
    // sb+18 is zero: the ATR rebuild maps nothing, every live register is protected.
    for (int page = 0; page < 32; page++)
        m.state.atr[machine::MachineState::kAtrTaskGroup0 + page] = machine::MachineState::kAtrProtect;

    constexpr int pointer = 0x1E80;
    auto request = [&](int buffer, int sectors) {
        m.state.writeAddr24(pointer - 2, 201);   // one-based sector 201
        m.state.msp.pactXr1 = 0x00;
        m.state.msp.xr1 = static_cast<uint16_t>(pointer);
        m.state.msp.pactXr2 = static_cast<uint8_t>(buffer >> 16);
        m.state.msp.xr2 = static_cast<uint16_t>(buffer);
        SvcRequest r;
        r.r = 0x51;
        r.inline1 = 0x08;   // get, XR1 indirect
        r.inline3 = static_cast<uint8_t>(sectors);
        return r;
    };

    // 1024 bytes from logical 47C0: the end of page 8 and the start of page
    // 9, both the work space's pages 0 and 1.
    SvcRequest get = request(0x8047C0, 4);
    REQUIRE(m.csp.svc(get));
    CHECK(m.state.readByte(0x1C << 11) == 0x00);   // the older entry is not used

    // Make the pages visible and check where the bytes went.
    m.state.writeHalf(sb + StorageBlock::kOffPagesMapped, 0);
    REQUIRE(m.assign(sb, 2 * kPage) == 0x800000);
    CHECK(m.state.readByte(m.realOf(0x47C0)) == 0xC0);
    CHECK(m.state.readByte(m.realOf(0x47FF)) == 0xC0);
    CHECK(m.state.readByte(m.realOf(0x4800)) == 0xC0);
    CHECK(m.state.readByte(m.realOf(0x48BF)) == 0xC0);
    CHECK(m.state.readByte(m.realOf(0x48C0)) == 0xC1);
    CHECK(m.state.readByte(m.realOf(0x4BBF)) == 0xC3);
    CHECK(m.state.readByte(m.realOf(0x4BC0)) == 0x00);

    // Page 12 is in no entry and outside the module (pages 1E..1F): refused,
    // and the refusal says so.
    SvcRequest refused = request(0x806000, 1);
    CHECK_FALSE(m.csp.svc(refused));
    const std::string why = m.csp.lastRefusal();
    CHECK(why.find("XR2 = 806000 is translated") != std::string::npos);
    CHECK(why.find("logical page 12 is in no map entry") != std::string::npos);
    CHECK(why.find("error stop code 81") != std::string::npos);

    // The module's own pages resolve through the program block.
    SvcRequest module = request(0x80F000, 1);
    REQUIRE(m.csp.svc(module));
    CHECK(m.state.readByte(0xF000) == 0xC0);
}

TEST_CASE("SVC 35 deletes the work space its list names, not the newest of that type")
{
    // An APPC subsystem task can hold two task work spaces of one type while
    // a session ends and the next one starts: the old session's delete names
    // its own block at +9..11, and the SVC 35 routine's chain scan finds
    // exactly that one.  Deleting the newest instead takes the new session's space
    // from under it.
    WorkSpaceCsp w;
    const auto wrk = [&](uint8_t command, uint8_t type, int candidate) {
        w.state.writeByte(WorkSpaceCsp::kList + WrkParameterList::kOffCommand, command);
        w.state.writeByte(WorkSpaceCsp::kList + WrkParameterList::kOffType, type);
        w.state.writeAddr24(WorkSpaceCsp::kList + WrkParameterList::kOffSizeBytes, kPage);
        w.state.writeByte(WorkSpaceCsp::kList + WrkParameterList::kOffFlags, 0x00);
        w.state.writeHalf(WorkSpaceCsp::kList + WrkParameterList::kOffTaskId, 0);
        w.state.writeAddr24(WorkSpaceCsp::kList + WrkParameterList::kOffAnchor, candidate);
        w.state.msp.pactXr1 = 0x00;
        w.state.msp.xr1 = static_cast<uint16_t>(WorkSpaceCsp::kList);
        SvcRequest r;
        r.r = 0x35;
        const bool ok = w.csp.svc(r);
        INFO(w.csp.lastRefusal());
        REQUIRE(ok);
        return std::make_pair(w.state.msp.psr(), (w.state.msp.pactXr1 << 16) | w.state.msp.xr1);
    };
    constexpr uint8_t kType = 0xFF;
    const int older = wrk(WrkParameterList::kUnconditionalCreate, kType, 0).second;
    const int newer = wrk(WrkParameterList::kUnconditionalCreate, kType, 0).second;
    REQUIRE(older != 0);
    REQUIRE(newer != 0);
    REQUIRE(older != newer);
    const auto eyecatcher = [&](int block) { return w.state.readHalf(block + StorageBlock::kOffEyecatcher); };

    // A conditional create naming the older block finds it: High, that block.
    auto found = wrk(WrkParameterList::kConditionalCreate, kType, 0x800000 | older);
    CHECK(found.first == 0x04);
    CHECK(found.second == older);

    // A candidate that is not on the chain is not found: Low.
    CHECK(wrk(WrkParameterList::kDelete, kType, 0x7FFF00).first == 0x02);

    // The delete naming the older block takes exactly that one; the newer
    // one is still on the chain and still a storage block.
    CHECK(wrk(WrkParameterList::kDelete, kType, older).first == 0x01);
    CHECK(wrk(WrkParameterList::kDelete, kType, older).first == 0x02);
    CHECK(eyecatcher(newer) == GuestLowStorage::kEyeSystemBlock);
    found = wrk(WrkParameterList::kConditionalCreate, kType, newer);
    CHECK(found.first == 0x04);
    CHECK(found.second == newer);

    // Without a candidate the type search finds the one that is left.
    CHECK(wrk(WrkParameterList::kDelete, kType, 0).first == 0x01);
    CHECK(wrk(WrkParameterList::kDelete, kType, newer).first == 0x02);
    CHECK(wrk(WrkParameterList::kDelete, kType, 0).first == 0x02);
}

// The swap-area allocation is a tail call into the task-work-area heap's
// assign, the
// allocator behind SVC 33: a swap area comes off the same free chain, so
// SVC 33 can never be handed sectors a swap area holds.  Two allocators
// over one extent let a swap area's clear wipe SSP's own records there (the
// communications line configuration STATUS COMM reads).
TEST_CASE("a swap area comes from the task work area heap SVC 33 allocates from")
{
    WorkSpaceCsp m;
    m.freeRun(0x31100, 10, 100);

    const int sb = m.createWorkSpace(1);   // 1 page: 8 + 2 sectors
    // The assign takes the run's top end, as SVC 33 does.
    CHECK(m.state.readAddr24(sb + StorageBlock::kOffDiskAddress) == 100 + 1);
    CHECK(m.freeChain() == std::vector<std::pair<int, int>>{{10, 90}});

    // SVC 33 gets what is left, and nothing the swap area holds.
    CHECK(m.taskWorkArea(90) == 10);
    CHECK(m.freeChain().empty());
    CHECK(m.taskWorkArea(1) == -1);

    // Deleting the space clears its sectors and puts them back on the chain.
    std::vector<uint8_t> marked(storage::DiskBackend::kSectorBytes, 0xEE), back(storage::DiskBackend::kSectorBytes, 0);
    REQUIRE(m.disk.writeSector(WorkSpaceCsp::kBaseSector + 100 - 1, marked.data()));
    m.deleteWorkSpace();
    CHECK(m.freeChain() == std::vector<std::pair<int, int>>{{100, 10}});
    REQUIRE(m.disk.readSector(WorkSpaceCsp::kBaseSector + 100 - 1, back.data()));
    CHECK(back[0] == 0);
    CHECK(m.taskWorkArea(10) == 100);
}

// The work-space growth's extent assign and release go through the same heap.
TEST_CASE("a growing work space moves within the task work area heap")
{
    WorkSpaceCsp m;
    m.freeRun(0x31100, 10, 100);
    const int sb = m.createWorkSpace(1);
    REQUIRE(m.state.readAddr24(sb + StorageBlock::kOffDiskAddress) == 101);
    m.map(WorkSpaceCsp::kRbA, WorkSpaceCsp::kPbA, 0, 8, 4, 0, sb);
    REQUIRE(m.assign(sb, kPage) == 0x800000);
    REQUIRE(m.assign(sb, 0x400) == 0x800800);   // grows to 2 pages: 18 sectors
    CHECK(m.state.readHalf(sb + StorageBlock::kOffSizePages) == 2);
    CHECK(m.state.readAddr24(sb + StorageBlock::kOffDiskAddress) == 82 + 1);
    // The run at 10 shrank by 18; the old 10 sectors at 100 came back.
    auto chain = m.freeChain();
    std::sort(chain.begin(), chain.end());
    CHECK(chain == std::vector<std::pair<int, int>>{{10, 72}, {100, 10}});
}

// Before SSP has given the heap any free space the swap area comes from the
// emulator's stand-in extent, and goes back there.
TEST_CASE("a swap area falls back to the stand-in extent while the heap has no free space")
{
    WorkSpaceCsp m;
    const int sb = m.createWorkSpace(1);
    CHECK(m.state.readAddr24(sb + StorageBlock::kOffDiskAddress) == 0 + 1);
    m.deleteWorkSpace();

    // Now SSP gives the heap a run.  A stand-in area freed later still
    // goes back to the stand-in extent, not onto the chain.
    const int first = m.createWorkSpace(1);
    CHECK(m.state.readAddr24(first + StorageBlock::kOffDiskAddress) == 0 + 1);
    m.freeRun(0x31100, 50, 40);
    m.deleteWorkSpace();
    CHECK(m.freeChain() == std::vector<std::pair<int, int>>{{50, 40}});
    const int second = m.createWorkSpace(1);
    CHECK(m.state.readAddr24(second + StorageBlock::kOffDiskAddress) == 80 + 1);
}

// ---- a device request's event control mask -------------------------------------

TEST_CASE("SVC 43: a pending request's element is in its mask, and another task can be given it")
{
    WorkSpaceCsp c;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test", &c.trace, [] {});
    terminal.attachConsole();
    devices::VirtualWorkstation station(configuration::StationConfig{}, terminal, c.trace);
    c.devices.addStation(station);
    // The keyboard wait of a display that has its request block in the unit block.
    constexpr int kTub = 0x32000;
    c.state.writeHalf(kTub, devices::WorkStationIob::kUnitBlockEyecatcher);
    c.state.writeByte(kTub + devices::WorkStationIob::kOffClass, 0xC1);
    c.state.writeByte(kTub + devices::WorkStationIob::kOffClass + 1, 0x27);
    c.state.writeByte(kTub + Ecm::kOffCompletion, 0x50);
    c.state.msp.pactXr1 = kTub >> 16;
    c.state.msp.xr1 = static_cast<uint16_t>(kTub);
    SvcRequest r;
    r.r = 0x43;
    const bool served = c.csp.svc(r);
    INFO(c.csp.lastRefusal());
    REQUIRE(served);
    REQUIRE(c.devices.isPending(kTub));
    CHECK(c.state.readByte(kTub + Ecm::kOffCompletion) == 0);
    const int ace = c.state.readAddr24(kTub + Ecm::kOffAceAddress);
    REQUIRE(ace != 0);
    CHECK(c.state.readHalf(ace) == 0xC1C3);
    CHECK(c.state.readAddr24(ace + ActionControlElement::kOffXr1) == kTub);
    CHECK(c.state.readAddr24(ace + ActionControlElement::kOffTaskBlock) == WorkSpaceCsp::kTaskA);

    // The program gives the wait to task B: the key completes it there.
    c.state.writeAddr24(ace + ActionControlElement::kOffTaskBlock, WorkSpaceCsp::kTaskB);
    WorkSpaceTestAccess::complete(c.csp, kTub);
    CHECK(c.state.readAddr24(WorkSpaceCsp::kTaskA + TaskBlock::kOffCompleteQueue) == 0);
    CHECK(c.state.readAddr24(WorkSpaceCsp::kTaskB + TaskBlock::kOffCompleteQueue) == ace);
    CHECK(c.state.readAddr24(kTub + Ecm::kOffAceAddress) == 0);
    CHECK((c.state.readByte(kTub + Ecm::kOffCompletion) & 0x40) != 0);
}

// SSP R1's reload reads the console again with the block its last read left
// complete, and waits with Q bit 7.
TEST_CASE("SVC 43: a read waits although its block still has the last request's completion")
{
    WorkSpaceCsp c;
    host::WorkstationBackend terminal("127.0.0.1", 0, "test", &c.trace, [] {});
    terminal.attachConsole();
    devices::VirtualWorkstation station(configuration::StationConfig{}, terminal, c.trace);
    c.devices.addStation(station);
    constexpr int kTub = 0x32000, kData = 0x32200;
    c.state.writeHalf(kTub, devices::WorkStationIob::kUnitBlockEyecatcher);
    c.state.writeByte(kTub + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
    c.state.writeByte(kTub + devices::WorkStationIob::kOffCommand, 0x42);   // Read Input Fields
    c.state.writeAddr24(kTub + devices::WorkStationIob::kOffDataBuffer, kData);
    c.state.writeHalf(kTub + devices::WorkStationIob::kOffLength, 15);
    c.state.writeByte(kTub + Ecm::kOffCompletion, 0x40);
    c.state.msp.pactXr1 = kTub >> 16;
    c.state.msp.xr1 = static_cast<uint16_t>(kTub);
    SvcRequest r;
    r.r = 0x43;
    r.q = 0x01;
    c.csp.svc(r);
    CHECK(c.devices.isPending(kTub));
    CHECK((c.state.readByte(kTub + Ecm::kOffCompletion) & 0x40) == 0);
    CHECK((c.state.readByte(WorkSpaceCsp::kTaskA + 5) & 0x80) != 0);   // in an event wait
    CHECK(c.state.readAddr24(WorkSpaceCsp::kTaskA + TaskBlock::kOffCompleteQueue) == 0);
}
