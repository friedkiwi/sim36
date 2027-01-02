// The control storage processor's own structures: the system queue space
// allocator, the task work area, the direct areas and the queue engine as
// SVC 0E drives it.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/DeviceSet.h"
#include "Devices/IoBlock.h"
#include "Devices/WorkStationIob.h"
#include "Devices/WorkStationController.h"
#include "Host/StationBackend.h"
#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"
#include "Processors/ControlStorage/CspControlStorage.h"
#include "Processors/ControlStorage/DirectArea.h"
#include "Processors/ControlStorage/GuestHeap.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/MapParameterList.h"
#include "Processors/ControlStorage/AtrFile.h"
#include "Processors/ControlStorage/ProgramBlock.h"
#include "Processors/ControlStorage/SvcTable.h"
#include "Processors/ControlStorage/TaskBlock.h"
#include "Processors/ControlStorage/TaskWorkArea.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"
#include "Storage/SimhTapeBackend.h"
#include "TempPath.h"

using namespace sim36;
using namespace sim36::processors::controlstorage;

namespace {

struct CspEmptyVolume {
    std::filesystem::path path;

    explicit CspEmptyVolume(int sectors = 32)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-csp-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(static_cast<std::size_t>(sectors) * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    CspEmptyVolume(const CspEmptyVolume&) = delete;
    CspEmptyVolume& operator=(const CspEmptyVolume&) = delete;
    ~CspEmptyVolume() { std::filesystem::remove(path); }
};

struct CspIplTape {
    std::filesystem::path path;

    CspIplTape(const std::string& dataSet, const std::vector<uint8_t>& phase1)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-csp-ipl-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".tap");
        std::string reason;
        auto tape = storage::SimhTapeBackend::open(path.string(), false, reason, true);
        REQUIRE_MESSAGE(tape != nullptr, reason);
        tape->load();
        auto label = [](const std::string& id, const std::string& name) {
            std::vector<uint8_t> block(80, 0x40);
            std::vector<uint8_t> text = storage::Ebcdic::fromAscii(id + name, storage::Ebcdic::CodePage::Cp037);
            std::copy(text.begin(), text.end(), block.begin());
            return block;
        };
        auto writeDataSet = [&](const std::string& name, const std::vector<uint8_t>& data) {
            std::vector<uint8_t> hdr1 = label("HDR1", name);
            std::vector<uint8_t> hdr2 = label("HDR2", "");
            REQUIRE(tape->writeBlock(hdr1.data(), 0, static_cast<int>(hdr1.size())) == storage::TapeResult::Ok);
            REQUIRE(tape->writeBlock(hdr2.data(), 0, static_cast<int>(hdr2.size())) == storage::TapeResult::Ok);
            REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
            const int first = std::min(1000, static_cast<int>(data.size()));
            REQUIRE(tape->writeBlock(data.data(), 0, first) == storage::TapeResult::Ok);
            if (first < static_cast<int>(data.size()))
                REQUIRE(tape->writeBlock(data.data(), first, static_cast<int>(data.size()) - first) ==
                        storage::TapeResult::Ok);
            REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
        };
        writeDataSet(dataSet, phase1);
        REQUIRE(tape->writeTapeMark() == storage::TapeResult::Ok);
        tape->unload();
    }

    ~CspIplTape() { std::filesystem::remove(path); }
};

}  // namespace

TEST_CASE("tape load reads first IPLBOOT, spans blocks, and leaves tape at BOT")
{
    CspEmptyVolume volume(9000);
    std::vector<uint8_t> expected(4096);
    for (std::size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<uint8_t>(i * 37 + 11);
    CspIplTape tapeImage("#IPLBOOT", expected);

    configuration::EmulatorConfig config;
    config.iplSourceName = "tape";
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    devices::DeviceSet devices(state, disk, trace);
    std::string reason;
    auto tape = storage::SimhTapeBackend::open(tapeImage.path.string(), true, reason);
    REQUIRE_MESSAGE(tape != nullptr, reason);
    devices.tape.load(std::move(tape));
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    csp.bringUpControlProcessor();
    csp.iplMainProcessor();

    for (std::size_t i = 0; i < expected.size(); ++i) {
        CAPTURE(i);
        CHECK(state.readByte(As36ControlStorageProcessor::kPhase1LoadAddress + static_cast<int>(i)) == expected[i]);
    }
    const storage::TapePosition position = devices.tape.medium()->readPosition();
    CHECK(position.beginningOfTape);
    CHECK(position.fileNumber == 0);
    CHECK(position.blockNumber == 0);
}

TEST_CASE("tape load rejects a first data set other than IPLBOOT and rewinds it")
{
    CspEmptyVolume volume(9000);
    CspIplTape tapeImage("#NOTBOOT", std::vector<uint8_t>(4096, 0xAA));
    configuration::EmulatorConfig config;
    config.iplSourceName = "tape";
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    devices::DeviceSet devices(state, disk, trace);
    std::string reason;
    auto tape = storage::SimhTapeBackend::open(tapeImage.path.string(), true, reason);
    REQUIRE_MESSAGE(tape != nullptr, reason);
    devices.tape.load(std::move(tape));
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    csp.bringUpControlProcessor();
    CHECK_THROWS_WITH_AS(csp.iplMainProcessor(), doctest::Contains("#NOTBOOT, not #IPLBOOT"), std::runtime_error);
    CHECK(devices.tape.medium()->readPosition().beginningOfTape);
}

TEST_CASE("SVC 52 reads and relocates logical ranges through nonadjacent page frames")
{
    CspEmptyVolume volume(4);
    configuration::EmulatorConfig config;
    machine::MachineState state(512 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);
    constexpr int taskBlock = 0x1100;
    constexpr int requestBlock = 0x1000;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()),
                                        taskBlock, requestBlock, failure));

    std::vector<uint8_t> module(storage::DiskBackend::kSectorBytes);
    for (std::size_t i = 0; i < module.size(); ++i) module[i] = static_cast<uint8_t>(i ^ 0xA5);
    module[15] = 0x00;
    module[16] = 0x10;
    REQUIRE(disk.writeSector(0, module.data()));
    uint8_t relocation[storage::DiskBackend::kSectorBytes] = {};
    relocation[0] = 0x10;  // relocate the halfword ending at module byte 16
    relocation[1] = 0xFF;
    REQUIRE(disk.writeSector(1, relocation));

    // Both the 17-byte parameter list and the loaded module cross logical
    // page boundaries whose physical frames are deliberately nonadjacent.
    state.atr[machine::MachineState::kAtrTaskGroup0 + 0] = 0x10;
    state.atr[machine::MachineState::kAtrTaskGroup0 + 1] = 0x30;
    state.atr[machine::MachineState::kAtrTaskGroup0 + 2] = 0x20;
    state.atr[machine::MachineState::kAtrTaskGroup0 + 3] = 0x40;

    constexpr int listAddress = 0x8007F8;
    constexpr int loadAddress = 0x8017F0;
    constexpr int linkAddress = 0x800000;
    uint8_t list[17] = {};
    auto putAddr24 = [&](int at, int value) {
        list[at] = static_cast<uint8_t>(value >> 16);
        list[at + 1] = static_cast<uint8_t>(value >> 8);
        list[at + 2] = static_cast<uint8_t>(value);
    };
    putAddr24(0, 1);             // disk sector, 1-based
    list[4] = 1;                 // one sector
    putAddr24(5, linkAddress);
    putAddr24(8, linkAddress);
    putAddr24(14, loadAddress);
    REQUIRE(state.writeGuest24Range(listAddress, list, sizeof list));

    state.msp.pactXr2 = 0x80;
    state.msp.xr2 = static_cast<uint16_t>(listAddress);
    SvcRequest request;
    request.r = 0x52;
    request.inline1 = 0x02;      // load to the explicit address
    REQUIRE(csp.svc(request));

    module[15] = 0x18;
    module[16] = 0x00;           // 0x0010 + relocation delta 0x17F0
    std::vector<uint8_t> actual(module.size());
    REQUIRE(state.readGuest24Range(loadAddress, actual.data(), static_cast<int>(actual.size())));
    CHECK(actual == module);
    CHECK(state.readByte((0x20 << 11) + 0x7FF) == 0x18);
    CHECK(state.readByte(0x40 << 11) == 0x00);
    CHECK(state.readByte(0x21 << 11) == 0x00);  // adjacent physical frame was not used
}

// SEU's work file reads: SVC 51 with an indirect disk address and a
// translated buffer that crosses into the next logical page.  The disk
// read resolves the buffer the way device buffer translation resolves any
// device buffer: the
// first page through the request block's map table, and the transfer runs
// on through the block that page lands in, whatever the live registers
// say.  When the block ends before the transfer does the call is refused,
// and the refusal says why - "handler failed without a diagnostic"
// is not an answer a stop may give.
TEST_CASE("SVC 51 gets through a translated buffer that crosses a page, and names a buffer it cannot place")
{
    CspEmptyVolume volume(16);
    configuration::EmulatorConfig config;
    machine::MachineState state(512 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);
    constexpr int taskBlock = 0x1100;
    constexpr int requestBlock = 0x1000;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), taskBlock, requestBlock, failure));

    for (int sector = 0; sector < 8; ++sector) {
        std::vector<uint8_t> data(storage::DiskBackend::kSectorBytes, static_cast<uint8_t>(0xC0 + sector));
        REQUIRE(disk.writeSector(2 + sector, data.data()));
    }

    // The request block's program block, and a block of two resident pages
    // at real page 10 that the map table puts at logical pages 9 and 10.
    constexpr int programBlock = 0x1800;
    constexpr int mapped = 0x1A00;
    constexpr int frame = 0x10;
    state.writeHalf(requestBlock, GuestLowStorage::kEyeRequestBlock);
    state.writeByte(requestBlock + RequestBlock::kOffLengthUnits, 0x10);
    state.writeAddr24(requestBlock + RequestBlock::kOffProgramBlock, programBlock);
    state.writeHalf(programBlock, GuestLowStorage::kEyeProgramBlock);
    state.writeByte(programBlock + ProgramBlock::kOffLoadPage, 0x1E);
    state.writeHalf(programBlock + ProgramBlock::kOffPageCount, 1);
    state.writeHalf(mapped, GuestLowStorage::kEyeProgramBlock);
    state.writeByte(mapped + ProgramBlock::kOffLoadPage, frame);
    state.writeHalf(mapped + ProgramBlock::kOffPageCount, 2);
    MapTable::write(state, MapTable::base(state, requestBlock, programBlock), 9, 2, 0, mapped);
    MapTable::setCount(state, requestBlock, 1);
    // The live registers are not what the transfer reads.
    for (int page = 0; page < 32; ++page)
        state.atr[machine::MachineState::kAtrTaskGroup0 + page] = machine::MachineState::kAtrProtect;

    // The indirect disk address: three bytes ENDING at XR1, real storage.
    constexpr int pointer = 0x3000;
    state.writeAddr24(pointer - 2, 3);   // one-based sector 3, zero-based 2
    constexpr int buffer = 0x804FB0;     // logical pages 9 and 10
    auto request = [&]() {
        state.msp.pactXr1 = 0x00;
        state.msp.xr1 = static_cast<uint16_t>(pointer);
        state.msp.pactXr2 = 0x80;
        state.msp.xr2 = static_cast<uint16_t>(buffer);
        SvcRequest r;
        r.r = 0x51;
        r.inline1 = 0x08;   // get, XR1 indirect
        r.inline2 = 0x00;   // key
        r.inline3 = 7;      // 1792 bytes: 4FB0..56AF
        return r;
    };

    SvcRequest get = request();
    REQUIRE(csp.svc(get));
    // The first 80 bytes land at the end of the block's first page, the
    // rest at the start of its second.
    CHECK(state.readByte((frame << 11) + 0x7B0) == 0xC0);
    CHECK(state.readByte((frame << 11) + 0x7FF) == 0xC0);
    CHECK(state.readByte((frame + 1) << 11) == 0xC0);
    CHECK(state.readByte(((frame + 1) << 11) + 0xAF) == 0xC0);
    CHECK(state.readByte(((frame + 1) << 11) + 0xB0) == 0xC1);
    CHECK(state.readByte(((frame + 1) << 11) + 0x6AF) == 0xC6);
    CHECK(state.readByte(((frame + 1) << 11) + 0x6B0) == 0x00);

    // A one-page block: the transfer would run past its end.
    state.writeHalf(mapped + ProgramBlock::kOffPageCount, 1);
    SvcRequest refused = request();
    CHECK_FALSE(csp.svc(refused));
    const std::string why = csp.lastRefusal();
    CHECK(why.find("SVC 51: get 7 sectors at 2 (type 08)") == 0);
    CHECK(why.find("XR2 = 804FB0 is translated") != std::string::npos);
    CHECK(why.find("logical pages 9..10; request block 001000") != std::string::npos);
    CHECK(why.find("program block 001A00 page 1 is past its 1 resident") != std::string::npos);
    CHECK(why.find("without a diagnostic") == std::string::npos);
}

TEST_CASE("Advanced/36 dispatches BASIC XFER and preserves the FORTRAN stub")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int request = 0x1100;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, request, failure));
    state.msp.iar = 0x3FCD;
    state.msp.arr = 0x3FCD;
    state.msp.xr1 = 0x3B00;
    state.msp.pactIar = 0;

    state.writeHalf(0x3B00 + 19, 0x4000);
    state.writeHalf(0x3B00 + 23, 0x4100);
    state.writeHalf(0x3B00 + 25, 0x4100);
    state.writeHalf(0x3B00 + 27, 0x41FF);
    state.writeHalf(0x3B00 + 29, 0x4200);
    state.writeHalf(0x3B00 + 31, 0x4200);
    state.writeHalf(0x3B00 + 33, 0x42FF);
    state.writeHalf(0x3B00 + 35, 0x2468);
    state.writeByte(0x4000, 0x20);

    CHECK(csp.extendedControlStore(0x02, 0x00, 0x3FCA));
    CHECK(csp.lastRefusal().empty());
    CHECK(state.readByte(request + RequestBlock::kOffOpcode) == 0xF5);
    CHECK(state.readByte(request + RequestBlock::kOffQByte) == 0x02);
    CHECK(state.readByte(request + RequestBlock::kOffRByte) == 0x00);
    CHECK(state.readHalf(request + RequestBlock::kOffIar) == 0x3FCD);
    CHECK(state.readHalf(request + RequestBlock::kOffXr1Low) == 0x3B00);
    CHECK(state.msp.xr2 == 0x2468);

    CHECK_FALSE(csp.extendedControlStore(0x01, 0x05, 0x2000));
    CHECK(csp.lastRefusal().find("FORTRAN runtime") != std::string::npos);
    CHECK(state.readByte(request + RequestBlock::kOffQByte) == 0x01);
    CHECK(state.readByte(request + RequestBlock::kOffRByte) == 0x05);
}

TEST_CASE("SSP's final #CCPW power-control wait stops the emulated machine")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int request = 0x1100;
    constexpr int program = 0x1200;
    constexpr int logicalBase = 0x1000;
    constexpr uint16_t iar = 0x13E5;
    constexpr int frame = 0x20;
    constexpr int physical = frame * machine::MachineState::kPageBytes + (iar & 0x7FF);

    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, request, failure));
    state.writeAddr24(task + 65, request);
    state.writeAddr24(request + RequestBlock::kOffProgramBlock, program);
    state.atr[machine::MachineState::kAtrTaskGroup0 + (iar >> machine::MachineState::kPageShift)] = frame;
    state.writeByte(physical, 0xF1);
    state.writeByte(physical + 1, 0x87);
    state.writeByte(physical + 2, 0x03);
    state.msp.iar = iar;
    state.msp.pactIar = machine::MspRegisters::kPactTranslate;

    As36ControlStorageProcessor::CheckpointState checkpoint;
    REQUIRE(csp.captureCheckpoint(checkpoint, failure));
    checkpoint.loadedMemberData = {program, 94214, logicalBase};
    checkpoint.loadedMemberNames = {"#OTHER"};
    REQUIRE(csp.restoreCheckpoint(checkpoint, failure));
    CHECK_FALSE(csp.detectSystemPowerOff());
    CHECK_FALSE(csp.mainStorage().stopped());

    checkpoint.loadedMemberNames = {"#CCPW"};
    REQUIRE(csp.restoreCheckpoint(checkpoint, failure));
    state.writeByte(physical + 2, 0x04);
    CHECK_FALSE(csp.detectSystemPowerOff());
    CHECK_FALSE(csp.mainStorage().stopped());
    state.writeByte(physical + 2, 0x03);

    REQUIRE(csp.detectSystemPowerOff());
    CHECK(csp.systemPowerOffRequested());
    CHECK(csp.mainStorage().stopped());
    CHECK(csp.mainStorage().stopReason().find("#CCPW+03E5") != std::string::npos);

    // The call before that wait switches off by itself, for #CCPW only.
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, request, failure));
    state.writeAddr24(request + RequestBlock::kOffProgramBlock, program);
    const auto powerOff = [&] { return csp.runTransient(0x22, 0, 0, 0, 0, task, request); };
    CHECK_FALSE(powerOff());
    CHECK_FALSE(csp.systemPowerOffRequested());
    int at = program + 58;
    for (uint8_t b : std::array<uint8_t, 5>{0x7B, 0xC3, 0xC3, 0xD7, 0xE6}) state.writeByte(at++, b);
    CHECK(powerOff());
    CHECK(csp.systemPowerOffRequested());
    CHECK(csp.detectSystemPowerOff());
    CHECK(csp.mainStorage().stopped());

    // A new power-on or restored machine is live again; the shutdown latch
    // is host state, not persistent SSP state.
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), 0, 0, failure));
    CHECK_FALSE(csp.systemPowerOffRequested());
    CHECK_FALSE(csp.mainStorage().stopped());
}

TEST_CASE("retained termination context keeps its native slot-4 continuation")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int request = 0x1100;
    std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
    memory[task] = 0xE3;
    memory[task + 1] = 0xC2;
    memory[task + TaskBlock::kOffRequestBlock] = static_cast<uint8_t>(request >> 16);
    memory[task + TaskBlock::kOffRequestBlock + 1] = static_cast<uint8_t>(request >> 8);
    memory[task + TaskBlock::kOffRequestBlock + 2] = static_cast<uint8_t>(request);

    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(memory, task, request, failure));
    As36ControlStorageProcessor::CheckpointState checkpoint;
    REQUIRE(csp.captureCheckpoint(checkpoint, failure));
    checkpoint.nativeTransferContinuations = {
        task, 1, static_cast<int>(As36ControlStorageProcessor::NativeTransferContinuation::TaskTermination)};
    REQUIRE(csp.restoreCheckpoint(checkpoint, failure));

    SvcRequest exit;
    exit.r = 0x11;
    // This minimal fixture has no transfer table, so the root exit itself
    // cannot complete.  The assertion here is that merely encountering the
    // retained root exit does not consume its suspended native frame.
    CHECK_FALSE(csp.svc(exit));

    REQUIRE(csp.captureCheckpoint(checkpoint, failure));
    CHECK(checkpoint.nativeTransferContinuations ==
          std::vector<int>{task, 1, static_cast<int>(As36ControlStorageProcessor::NativeTransferContinuation::TaskTermination)});
}

TEST_CASE("a printer put completes when the issuing task waits, not inside its SVC")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    const std::filesystem::path output = std::filesystem::temp_directory_path() /
        ("sim36-spwrt-event-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(&state)) + ".bin");
    std::filesystem::remove(output);
    host::PrinterBackend printerBackend("127.0.0.1", 0, "SPWRT test printer", &trace, [] {}, "file", output.string());
    configuration::StationConfig printerConfig;
    printerConfig.address = 1;
    printerConfig.role = "printer";
    printerConfig.deviceCode = "PB";
    printerConfig.printerOutput = "file";
    printerConfig.printerOutputPath = output.string();
    devices::VirtualPrinter printer(printerConfig, printerBackend, trace);
    devices.addPrinter(printer);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    constexpr int logicalIob = 0x1800;
    constexpr int iobFrame = 0x10;
    constexpr int iob = iobFrame * machine::MachineState::kPageBytes;
    constexpr int data = 0x1300;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();

    // This is the shape captured from SSP 7.5 SPWRT: a multiple-wait ECM,
    // printer command 27, and the initial three-byte vertical-position record.
    state.writeByte(iob + Ecm::kOffMultiWait, 0x80);
    state.writeByte(iob + devices::WorkStationIob::kOffClass, 0xC2);
    state.writeByte(iob + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPut);
    state.writeByte(iob + devices::WorkStationIob::kOffUnitAddress, 0x01);
    state.writeAddr24(iob + devices::WorkStationIob::kOffDataBuffer, data);
    state.writeHalf(iob + devices::WorkStationIob::kOffLength, 3);
    state.writeByte(data, 0x34);
    state.writeByte(data + 1, 0xC4);
    state.writeByte(data + 2, 0x01);
    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalIob >> machine::MachineState::kPageShift)] = iobFrame;
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalIob;

    SvcRequest print;
    print.r = 0x42;
    print.q = 0x08;  // multiple-wait action element
    REQUIRE(csp.svc(print));
    // A transfer can replace the issuing program's ATR file before the
    // retained device completion arrives.  Completion still belongs to the
    // physical IOB captured when the request was issued.
    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalIob >> machine::MachineState::kPageShift)] =
        machine::MachineState::kAtrProtect;
    // The record has left the machine but the operation is not over: the
    // mask stays armed and nothing is queued, so SPWRT's no-wait poll of its
    // disk reads (Q=0C, type 0020) cannot consume the printer's event.
    CHECK((state.readByte(iob + Ecm::kOffCompletion) & 0x40) == 0);
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == 0);
    state.msp.wr[6] = 0x0020;
    SvcRequest poll;
    poll.r = 0x02;
    poll.q = 0x0C;  // multiple wait, event type supplied, without blocking
    REQUIRE(csp.svc(poll));
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == 0);

    // SPWRT then waits for the printer.  Giving the processor away is what
    // ends the operation: the element is posted with type 2000 and the
    // wait it enters is satisfied by it.
    state.msp.wr[6] = 0x2020;
    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x4D;  // multiple wait, event type supplied, blocking
    REQUIRE(csp.svc(wait));
    CHECK(state.readByte(iob + Ecm::kOffCompletion) == 0x40);
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == 0);
    CHECK(state.msp.wr[6] == 0x2000);

    REQUIRE(printer.endJob());
    std::filesystem::remove(output);
}

TEST_CASE("general post uses retained translation when ECM address return was not requested")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    constexpr int logicalEcm = 0x1800;
    constexpr int frame = 0x10;
    constexpr int ecm = frame * machine::MachineState::kPageBytes;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();
    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalEcm >> machine::MachineState::kPageShift)] = frame;
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalEcm;
    state.writeHalf(ecm + Ecm::kOffGeneralPostMask, 0x2200);

    SvcRequest build;
    build.r = 0x4C;
    build.q = 0x00; // specifically do not return the ACE through ECM+2
    build.inline1 = 30;
    REQUIRE(csp.svc(build));
    CHECK(state.readAddr24(ecm + Ecm::kOffAceAddress) == 0);
    const int ace = state.readAddr24(GuestLowStorage::queueHeader(30));
    REQUIRE(ace != 0);

    SvcRequest post;
    post.r = 0x01;
    post.inline1 = 0x22;
    post.inline2 = 0x00;
    REQUIRE(csp.svc(post));
    CHECK(state.readByte(ecm + Ecm::kOffCompletion) == Ecm::kComplete);
    CHECK(state.readAddr24(GuestLowStorage::queueHeader(30)) == 0);
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == ace);
}

TEST_CASE("a translated ECM remains eligible for multiple wait after its ATR mapping changes")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    constexpr int logicalEcm = 0x1800;
    constexpr int frame = 0x10;
    constexpr int realEcm = frame * machine::MachineState::kPageBytes;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();

    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalEcm >> machine::MachineState::kPageShift)] = frame;
    state.writeByte(realEcm + Ecm::kOffMultiWait, 0x80);
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalEcm;

    // Build a plain action. Its ECM, rather than Q bit 4, makes it eligible
    // for a later multiple wait.
    SvcRequest build;
    build.r = 0x4C;
    build.q = 0x00;
    build.inline1 = 30;
    REQUIRE(csp.svc(build));
    const int queue30 = GuestLowStorage::queueHeader(30);
    const int ace = state.readAddr24(queue30);
    REQUIRE(ace != 0);
    CHECK((state.readByte(ace + ActionControlElement::kOffFlags) & ActionControlElement::kFlagsMultipleWait) == 0);
    As36ControlStorageProcessor::CheckpointState checkpoint;
    REQUIRE(csp.captureCheckpoint(checkpoint, failure));
    CHECK(checkpoint.aces.realEcmRecords == std::vector<int>{ace, realEcm, 1});

    // Model its completion, then switch to a program in which the old ECM
    // logical page is invalid. The panic regression accumulated hundreds of
    // such completions because the event wait could no longer rediscover ECM+5.
    state.writeAddr24(queue30, 0);
    state.writeAddr24(task + TaskBlock::kOffCompleteQueue, ace);
    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalEcm >> machine::MachineState::kPageShift)] =
        machine::MachineState::kAtrProtect;

    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x08;  // multiple wait, no blocking
    REQUIRE(csp.svc(wait));
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == 0);
    CHECK(state.msp.psr() == 0x01);  // Equal: the queued completion was consumed
}

TEST_CASE("multiple wait honors an ECM attribute introduced by a live workspace remap")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    constexpr int logicalEcm = 0x1800;
    constexpr int issuingFrame = 0x10;
    constexpr int waitingFrame = 0x11;
    constexpr int waitingEcm = waitingFrame * machine::MachineState::kPageBytes;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();
    int atr = machine::MachineState::kAtrTaskGroup0 + (logicalEcm >> machine::MachineState::kPageShift);
    state.atr[atr] = issuingFrame;
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalEcm;

    SvcRequest build;
    build.r = 0x4C;
    build.inline1 = 30;
    REQUIRE(csp.svc(build));
    int ace = state.readAddr24(GuestLowStorage::queueHeader(30));
    REQUIRE(ace != 0);
    state.writeAddr24(GuestLowStorage::queueHeader(30), 0);
    state.writeAddr24(task + TaskBlock::kOffCompleteQueue, ace);

    // SSP recycles the logical IOB address in a newly mapped workspace.
    // That live ECM can add multiple-wait eligibility even though the ECM
    // at submission did not have it.
    state.atr[atr] = waitingFrame;
    state.writeByte(waitingEcm + Ecm::kOffMultiWait, 0x80);
    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x08;
    REQUIRE(csp.svc(wait));
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == 0);
    CHECK(state.msp.psr() == 0x01);
}

TEST_CASE("translated ECM provenance serves address return and both event-post entry points")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    constexpr uint16_t logicalEcm = 0x1800;
    constexpr int frame = 0x10;
    constexpr int realEcm = frame * machine::MachineState::kPageBytes;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();
    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalEcm >> machine::MachineState::kPageShift)] = frame;

    auto build = [&]() {
        state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
        state.msp.xr1 = logicalEcm;
        SvcRequest request;
        request.r = 0x4C;
        request.q = 0x20;
        request.inline1 = 30;
        REQUIRE(csp.svc(request));
        int ace = state.readAddr24(GuestLowStorage::queueHeader(30));
        REQUIRE(ace != 0);
        CHECK(state.readAddr24(realEcm + Ecm::kOffAceAddress) == ace);
        return ace;
    };

    int ace = build();
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalEcm;
    SvcRequest postMask;
    postMask.r = 0x03;
    postMask.inline1 = 30;
    postMask.inline2 = 3;
    REQUIRE(csp.svc(postMask));
    CHECK(state.readByte(realEcm + Ecm::kOffCompletion) == 0x43);
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == ace);

    // Consume the first event before exercising the ACE-address entry.
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalEcm;
    SvcRequest consume;
    consume.r = 0x02;
    REQUIRE(csp.svc(consume));

    ace = build();
    state.msp.pactXr1 = 0;
    REQUIRE(ace <= 0xFFFF);
    state.msp.xr1 = static_cast<uint16_t>(ace);
    SvcRequest postAce;
    postAce.r = 0x19;
    postAce.inline1 = 30;
    postAce.inline2 = 2;
    REQUIRE(csp.svc(postAce));
    CHECK(state.readByte(realEcm + Ecm::kOffCompletion) == 0x42);
    CHECK(state.readAddr24(task + TaskBlock::kOffCompleteQueue) == ace);
}

TEST_CASE("specific wait polls a translated completed ECM")
{
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    constexpr int logicalEcm = 0x1800;
    constexpr int frame = 0x10;
    constexpr int realEcm = frame * machine::MachineState::kPageBytes;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();
    state.atr[machine::MachineState::kAtrTaskGroup0 + (logicalEcm >> machine::MachineState::kPageShift)] = frame;
    state.writeByte(realEcm + Ecm::kOffCompletion, 0x44);
    state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
    state.msp.xr1 = logicalEcm;

    SvcRequest wait;
    wait.r = 0x02;
    REQUIRE(csp.svc(wait));
    CHECK(state.msp.psr() == 0x01);
}

namespace {

// One task issuing a disk request (command A0: complete at once, no
// transfer) through a translated IOB, the shape SSP R2's #MSTWA uses.
struct DiskRequestFixture {
    static constexpr int task = 0x1000;
    static constexpr int requestBlock = 0x1100;
    static constexpr int logicalIob = 0x1800;
    static constexpr int issuingFrame = 0x10;
    static constexpr int waitingFrame = 0x11;
    static constexpr int iob = issuingFrame * machine::MachineState::kPageBytes;
    static constexpr int atrSlot = machine::MachineState::kAtrTaskGroup0 + (logicalIob >> machine::MachineState::kPageShift);

    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state{128 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk{volume.path.string(), storage::VolumeMode::ReadOnly};
    devices::DeviceSet devices{state, disk, trace};
    As36ControlStorageProcessor csp{state, config, devices, disk, trace};

    DiskRequestFixture()
    {
        std::string failure;
        REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
        state.writeHalf(task, TaskBlock::kEyecatcher);
        state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
        csp.bringUpControlProcessor();
        state.atr[atrSlot] = issuingFrame;
        state.writeByte(iob + devices::IoBlock::kOffCommand, 0xA0);
    }

    void issue(uint8_t q)
    {
        state.msp.pactXr1 = machine::MspRegisters::kPactTranslate;
        state.msp.xr1 = logicalIob;
        SvcRequest request;
        request.r = 0x40;
        request.q = q;
        REQUIRE(csp.svc(request));
    }

    int completeQueue() { return state.readAddr24(task + TaskBlock::kOffCompleteQueue); }
};

}  // namespace

TEST_CASE("a device request with Q bit 7 waits on its own event and leaves no element on the task")
{
    // SA21-9436 3-132: Q bit 7 is "wait on this event".  The SVC handler's
    // delayed tail enters the event wait with the request's Q byte and XR1,
    // and the event wait's specific match on ace+29..31 takes the element
    // back off tb+45..47.  SSP R2's #MSTWA issues SVC 40 Q=03 this way.
    DiskRequestFixture f;
    f.issue(0x03);
    CHECK(f.state.readByte(DiskRequestFixture::iob + Ecm::kOffCompletion) == 0x40);
    CHECK(f.completeQueue() == 0);
    // The wait returns XR1 = ace+29..31, which is the caller's own XR1.
    CHECK(f.state.msp.xr1 == DiskRequestFixture::logicalIob);

    // Without Q bit 7 the element stays for the task's own SVC 02.
    f.issue(0x02);
    int ace = f.completeQueue();
    REQUIRE(ace != 0);
    CHECK(f.state.readAddr24(ace + ActionControlElement::kOffXr1Copy) == (0x800000 | DiskRequestFixture::logicalIob));
    CHECK(f.state.readAddr24(ace + ActionControlElement::kOffChainLink) == 0);
}

TEST_CASE("a device request's translated IOB is a multiple-wait candidate only by its issue-time attribute")
{
    // The event wait reads mask+5 as a real address from ace+13; for a
    // translated device IOB, the SVC handler made ace+13 a system copy of the
    // IOB taken at issue.  A later program that
    // maps the same logical page to storage whose byte 5 has bit 0 on must
    // not turn the stale element into a candidate: that is how SSP R2's
    // #MSIPL received #MSTWA's disk element with key 802164.
    DiskRequestFixture f;
    f.issue(0x00);
    int ace = f.completeQueue();
    REQUIRE(ace != 0);

    f.state.atr[DiskRequestFixture::atrSlot] = DiskRequestFixture::waitingFrame;
    f.state.writeByte(DiskRequestFixture::waitingFrame * machine::MachineState::kPageBytes + Ecm::kOffMultiWait, 0x80);
    f.state.msp.pactXr1 = 0;
    f.state.msp.xr1 = 0;
    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x08;  // multiple wait, no blocking
    REQUIRE(f.csp.svc(wait));
    CHECK(f.completeQueue() == ace);
    CHECK(f.state.msp.psr() == 0x04);  // High: nothing answered the wait

    As36ControlStorageProcessor::CheckpointState checkpoint;
    std::string failure;
    REQUIRE(f.csp.captureCheckpoint(checkpoint, failure));
    CHECK(checkpoint.aces.realEcmRecords == std::vector<int>{ace, DiskRequestFixture::iob, 2});
}

TEST_CASE("a device request's translated IOB marked for multiple wait at issue stays a candidate")
{
    DiskRequestFixture f;
    f.state.writeByte(DiskRequestFixture::iob + Ecm::kOffMultiWait, 0x80);
    f.issue(0x00);
    int ace = f.completeQueue();
    REQUIRE(ace != 0);

    // The issuing program's page is gone by the time the task waits.
    f.state.atr[DiskRequestFixture::atrSlot] = machine::MachineState::kAtrProtect;
    f.state.msp.pactXr1 = 0;
    f.state.msp.xr1 = 0;
    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x08;
    REQUIRE(f.csp.svc(wait));
    CHECK(f.completeQueue() == 0);
    CHECK(f.state.msp.psr() == 0x01);
    CHECK(f.state.msp.xr1 == DiskRequestFixture::logicalIob);
}

TEST_CASE("workspace heap checkpoints cannot exceed their live block capacity")
{
    WorkSpaceHeap heap(2 * machine::MachineState::kPageBytes);
    CHECK(heap.capacity() == 4096);
    CHECK(heap.restoreCheckpoint({0, 4096}));
    CHECK_FALSE(heap.restoreCheckpoint({0xB000, 0x2000}));
}

TEST_CASE("translated assign Q bit 2 chooses the placement spanning the fewest pages")
{
    WorkSpaceHeap ordinary(2 * machine::MachineState::kPageBytes);
    WorkSpaceHeap compact(2 * machine::MachineState::kPageBytes);

    // Leave a free run beginning 64 bytes before a page boundary.  First fit
    // crosses that boundary; the architected Q-bit-2 placement advances to
    // the boundary and occupies one page only.
    CHECK(ordinary.allocate(0x7C0) == 0);
    CHECK(compact.allocate(0x7C0) == 0);
    CHECK(ordinary.allocate(0x80) == 0x7C0);
    CHECK(compact.allocate(0x80, true) == 0x800);
    CHECK(compact.available() == ordinary.available());

    // The skipped 64-byte head remains allocatable.
    CHECK(compact.allocate(0x40) == 0x7C0);
    CHECK(compact.allocate(0, true) == -1);
}

TEST_CASE("ATR pool rebases saved real frames when resident storage moves")
{
    AtrFilePool pool;
    AtrFile* first = pool.allocate(0x1000);
    AtrFile* second = pool.allocate(0x2000);
    first->atr[2] = 0x210;
    first->atr[3] = 0x211;
    first->atr[4] = 0xFFFF;
    second->atr[7] = 0x215;
    second->atr[8] = 0x216;

    pool.rebaseFrames(0x210, 0x310, 6);

    CHECK(first->atr[2] == 0x310);
    CHECK(first->atr[3] == 0x311);
    CHECK(first->atr[4] == 0xFFFF);
    CHECK(second->atr[7] == 0x315);
    CHECK(second->atr[8] == 0x216);
}

TEST_CASE("ACE: a device request's mask names its element until it is posted or released")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x10000, trace);
    ActionControlElementQueue aces(m, heap, trace);
    constexpr int kEcm = 0x30000;
    const auto linked = [&](int field) {
        m.writeAddr24(kEcm + Ecm::kOffAceAddress, 0x123456);
        m.writeByte(kEcm + Ecm::kOffCompletion, 0x50);
        const int ace = aces.allocate();
        REQUIRE(ace != 0);
        REQUIRE(aces.rememberEcm(ace, field, true));
        aces.linkEcm(ace);
        return ace;
    };
    int ace = linked(kEcm);
    CHECK(m.readAddr24(kEcm + Ecm::kOffAceAddress) == ace);
    CHECK(m.readByte(kEcm + Ecm::kOffCompletion) == 0);
    REQUIRE(aces.post(ace, 0));
    CHECK(m.readAddr24(kEcm + Ecm::kOffAceAddress) == 0);
    CHECK(m.readByte(kEcm + Ecm::kOffCompletion) == 0x40);
    aces.release(ace);

    ace = linked(kEcm);
    aces.release(ace);
    CHECK(m.readAddr24(kEcm + Ecm::kOffAceAddress) == 0);

    // A request without a mask, and a mask that names another element by now.
    ace = linked(0);
    CHECK(m.readAddr24(kEcm + Ecm::kOffAceAddress) == 0x123456);
    aces.release(ace);
    ace = linked(kEcm);
    m.writeAddr24(kEcm + Ecm::kOffAceAddress, 0x123456);
    aces.release(ace);
    CHECK(m.readAddr24(kEcm + Ecm::kOffAceAddress) == 0x123456);
}

TEST_CASE("guest heap: 16-byte granularity, power-of-two classes, contains")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x10000, trace);
    heap.reset();
    CHECK(GuestHeap::roundedSize(1) == 16);
    CHECK(GuestHeap::roundedSize(16) == 16);
    CHECK(GuestHeap::roundedSize(17) == 32);
    CHECK(GuestHeap::roundedSize(100) == 128);
    int a = heap.allocate(32);
    REQUIRE(a != 0);
    CHECK(a >= 0x2000);
    CHECK(a < 0x10000);
    CHECK(heap.contains(a));
    CHECK_FALSE(heap.contains(0xF00));
    int b = heap.allocate(32);
    REQUIRE(b != 0);
    CHECK(b != a);
    heap.free(a, 32);
    // A freed block of the same class is handed back first.
    CHECK(heap.allocate(32) == a);
}

TEST_CASE("guest heap: the per-operation invariant check agrees with the full check")
{
    // The check after each assign and free looks only at what the operation
    // touched when the heap was consistent before it.  Over a long random
    // run, including partial frees, the heap stays consistent and nothing
    // is reported; a free of space nobody owns is reported exactly as the
    // full check words it.
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x40000, trace);
    heap.reset();
    std::vector<std::pair<int, int>> live;
    unsigned seed = 12345;
    auto next = [&]() { return seed = seed * 1103515245u + 12345u, static_cast<int>((seed >> 16) & 0x7FFF); };
    for (int i = 0; i < 4000; i++) {
        if (live.empty() || next() % 3 != 0) {
            const int bytes = 16 * (1 + next() % 40);
            const int at = heap.allocate(bytes);
            if (at != 0) live.push_back({at, GuestHeap::roundedSize(bytes)});
        } else {
            const std::size_t k = static_cast<std::size_t>(next()) % live.size();
            const auto [at, size] = live[k];
            live.erase(live.begin() + static_cast<std::ptrdiff_t>(k));
            if (size >= 64 && next() % 2 == 0) {
                // Hand back the upper half first, then the rest.
                heap.free(at + size / 2, size / 2);
                heap.free(at, size / 2);
            } else {
                heap.free(at, size);
            }
        }
        std::vector<std::string> failures;
        REQUIRE(heap.checkInvariants(failures));
    }
    CHECK(heap.invariantFailures().empty());

    // Free space that no allocation holds: the full check's own failures
    // land in the history.
    int b = heap.allocate(32);
    REQUIRE(b != 0);
    heap.free(b, 64);   // twice what was assigned
    std::vector<std::string> failures;
    CHECK_FALSE(heap.checkInvariants(failures));
    CHECK_FALSE(heap.invariantFailures().empty());
    for (const std::string& failure : failures) {
        bool found = false;
        for (const std::string& h : heap.invariantFailures())
            found = found || h.find(failure) != std::string::npos;
        CHECK_MESSAGE(found, failure);
    }
}

TEST_CASE("guest heap: freeing the requested length gives back all that assign took")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x40000, trace);
    heap.reset();
    for (const int bytes : {1, 48, 80, 100, 160, 272, 288, 528, 600, 720, 776, 1504, 4100}) {
        CAPTURE(bytes);
        const int at = heap.allocate(bytes);
        REQUIRE(at != 0);
        heap.free(at, (bytes + 15) & ~15);   // SVC 07 rounds its count to 16
        CHECK(heap.used() == 0);
        CHECK(heap.available() == heap.capacity());
    }

    // Request blocks come and go as a compile makes them.  The pool neither fills up nor grows, and it does not
    // fall into more and more pieces.
    std::size_t pieces = 0;
    for (int i = 0; i < 5000; i++) {
        const int a = heap.allocate(528), b = heap.allocate(80), c = heap.allocate(272);
        REQUIRE(a != 0);
        REQUIRE(b != 0);
        REQUIRE(c != 0);
        heap.free(b, 80);
        heap.free(a, 528);
        heap.free(c, 272);
        if (i == 0) pieces = heap.freeExtents().size();
    }
    CHECK(heap.used() == 0);
    CHECK(heap.high() == 0x10000);
    CHECK(heap.freeExtents().size() == pieces);
    CHECK(heap.invariantFailures().empty());
}

TEST_CASE("guest heap: a partial free keeps the rest, and the rounding goes with the last requested byte")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x40000, trace);
    heap.reset();
    // A task block of 160 bytes, an element of 32 and a request block of 272
    // share one allocation: 464 bytes in a 512-byte class.
    const int task = heap.allocate(464);
    const int next = heap.allocate(512);
    REQUIRE(task != 0);
    REQUIRE(next != 0);
    const int used = heap.used();
    const long long id = heap.liveAllocationAt(task, 464);
    CHECK(id != 0);
    CHECK(heap.liveAllocationAt(task + 160, 32) == id);

    heap.free(task + 160, 32);
    CHECK(heap.used() == used - 32);
    CHECK(heap.liveAllocationAt(task + 160, 32) == 0);
    CHECK(heap.liveAllocationAt(task, 160) == id);
    CHECK(heap.liveAllocationAt(task, 464) == 0);
    heap.free(task + 192, 272);
    CHECK(heap.used() == used - 32 - 320);   // and the 48 bytes of rounding
    heap.free(task, 160);
    CHECK(heap.used() == used - 512);
    CHECK(heap.liveAllocationAt(next, 512) != 0);
    CHECK(heap.invariantFailures().empty());
}

TEST_CASE("guest heap: adjacent free areas are merged before the pool grows")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x40000, trace);
    heap.reset();
    // Areas freed in pieces that do not fall on a power of two.
    std::vector<std::pair<int, int>> live;
    for (int i = 0; i < 55; i++) live.push_back({heap.allocate(1024), 1024});
    REQUIRE(heap.high() == 0x10000);
    for (const auto& [at, bytes] : live) {
        heap.free(at, 176);
        heap.free(at + 176, bytes - 176);
    }
    CHECK(heap.used() == 0);
    CHECK(heap.allocate(32768) != 0);
    CHECK(heap.high() == 0x10000);
    std::vector<std::string> failures;
    CHECK(heap.checkInvariants(failures));
    CHECK(heap.invariantFailures().empty());
}

TEST_CASE("guest heap: a checkpoint keeps what is assigned, and the 0.6 form still loads")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestHeap heap(m, 0x2000, 0x10000 - 0x2000, 0x40000, trace);
    heap.reset();
    const int a = heap.allocate(80);
    const int b = heap.allocate(528);
    REQUIRE(heap.allocate(32768) != 0);
    REQUIRE(heap.allocate(32768) != 0);   // the pool grows
    const std::vector<int> saved = heap.captureCheckpoint();
    CHECK(saved.size() % 2 == 1);   // earlier versions refuse an odd length

    GuestHeap other(m, 0x2000, 0x10000 - 0x2000, 0x40000, trace);
    REQUIRE(other.restoreCheckpoint(saved));
    CHECK(other.high() == heap.high());
    CHECK(other.used() == heap.used());
    CHECK(other.captureCheckpoint() == saved);
    CHECK(other.liveAllocationAt(a, 128) != other.liveAllocationAt(b, 768));
    other.free(a, 80);
    other.free(b, 528);
    CHECK(other.used() == heap.used() - 128 - 768);
    CHECK(other.invariantFailures().empty());

    // 0.6: used, peak, span, "SQS2", then the free elements only.
    std::vector<int> old = {heap.used(), heap.peak(), saved[2], 0x53515332};
    for (const auto& e : heap.freeExtents()) {
        old.push_back(e.address - 0x2000);
        old.push_back(e.length);
    }
    REQUIRE(other.restoreCheckpoint(old));
    CHECK(other.high() == heap.high());
    CHECK(other.used() == heap.used());
    CHECK(other.invariantFailures().empty());
    other.free(a, 80);   // the rounding is not known: only the 80 bytes
    CHECK(other.used() == heap.used() - 80);
    CHECK(other.invariantFailures().empty());

    std::vector<int> cut = saved;
    cut.pop_back();
    CHECK_FALSE(other.restoreCheckpoint(cut));
    cut = saved;
    cut[4] = 1 << 20;
    CHECK_FALSE(other.restoreCheckpoint(cut));
    cut = old;
    cut.pop_back();
    CHECK_FALSE(other.restoreCheckpoint(cut));
}

TEST_CASE("task work area: first fit, exact fit removal and coalescing")
{
    TaskWorkArea twa;
    int a = twa.allocate(10);
    int b = twa.allocate(20);
    CHECK(a == 0);
    CHECK(b == 10);
    twa.free(a, 10);
    // The hole at 0 is too small for 20 sectors and is skipped.
    CHECK(twa.allocate(20) == 30);
    CHECK(twa.allocate(10) == 0);
    twa.free(0, 10);
    twa.free(10, 20);
    // The two runs coalesce, so 30 sectors fit at 0 again.
    CHECK(twa.allocate(30) == 0);
    CHECK(twa.allocate(0) == -1);
}

TEST_CASE("task work area: allocated answers for a range the extent handed out and still holds")
{
    TaskWorkArea twa;
    CHECK_FALSE(twa.allocated(0, 10));
    REQUIRE(twa.allocate(10) == 0);
    CHECK(twa.allocated(0, 10));
    CHECK(twa.allocated(2, 3));
    CHECK_FALSE(twa.allocated(5, 10));   // runs into free space
    CHECK_FALSE(twa.allocated(0, 0));
    CHECK_FALSE(twa.allocated(-1, 2));
    CHECK_FALSE(twa.allocated(TaskWorkArea::kSectors - 1, 2));
    twa.free(0, 10);
    CHECK_FALSE(twa.allocated(0, 10));
}

TEST_CASE("direct area: word addressing and the range the access call honours")
{
    CHECK(DirectArea::word(0x40, 0x32) == 1074);
    CHECK(DirectArea::inRange(1074));
    CHECK(DirectArea::inRange(1124));
    CHECK_FALSE(DirectArea::inRange(0));
    DirectArea d;
    CHECK_FALSE(d.wasWritten(1074));
    d.write(1074, 0x1234);
    CHECK(d.wasWritten(1074));
    CHECK(d.read(1074) == 0x1234);
}

TEST_CASE("guest low storage: queue headers are 3-byte values at 0B03 + 4n")
{
    CHECK(GuestLowStorage::queueHeader(0) == 0xB01);
    CHECK(GuestLowStorage::queueHeader(37) == 0xB01 + 4 * 37);
    CHECK(GuestLowStorage::kTaskBlock == 0xF00);
    CHECK(GuestLowStorage::kEyeTaskBlock == 0xE3C2);
}

TEST_CASE("guest low storage seeds the blank-disk system customize selector")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::HostInfo host;
    std::string error;

    REQUIRE(GuestLowStorage::build(m, trace, 819200, host, 0x8D, 1024, error));
    CHECK(error.empty());
    CHECK(m.readByte(0x0850) == 0x8D);
    CHECK(m.readByte(0x08BD) == 0x8D);
    CHECK(m.readByte(0x08C3) == devices::WorkStationController::kMaxDevices);
    CHECK(m.readByte(0x084E) == devices::WorkStationController::kPortCount);
    CHECK(m.readByte(0x084F) == devices::WorkStationController::kAddressableDevices);

    // The seed is only a pre-UDT default.  A system entry's first customize
    // byte replaces both copies when an installed volume supplies one.
    std::vector<uint8_t> udt(4096);
    udt[0] = 0x01;   // system entry
    udt[1] = 0xFF;
    udt[2] = 0xFF;
    udt[8] = 1;      // customize area length
    udt[11] = 0x89;
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()));
    CHECK(m.readByte(0x0850) == 0x89);
    CHECK(m.readByte(0x08BD) == 0x89);
    CHECK(m.readByte(0x084E) == devices::WorkStationController::kPortCount);
    CHECK(m.readByte(0x084F) == devices::WorkStationController::kAddressableDevices);
    // A UDT without an id-61/class-C0 entry must not turn the live
    // controller's capacity into the number of currently defined stations,
    // or into zero.
    CHECK(m.readByte(0x08C3) == devices::WorkStationController::kMaxDevices);
}

TEST_CASE("power-on UDT describes the hardware implemented by the emulator")
{
    std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8D);
    REQUIRE(udt.size() == 4096);
    CHECK(udt[0] == 0x01);
    CHECK(udt[11] == 0x8D);

    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()));
    CHECK(m.readByte(0x0849) == 0x45);
    CHECK(m.readByte(0x0851) == 0x01);
    CHECK(m.readByte(0x08B2) == 0xC0);
    CHECK(m.readByte(0x08C3) == devices::WorkStationController::kMaxDevices);
}

TEST_CASE("blank volumes receive the power-on UDT at its primary and mirror sectors")
{
    CspEmptyVolume volume(9000);
    configuration::EmulatorConfig config;
    machine::MachineState state(1024 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    csp.bringUpControlProcessor();
    csp.iplMainProcessor();

    // The default machine has communications line 1.
    const std::vector<uint8_t> expected =
        GuestLowStorage::synthesizeUnitDefinitionTable(config.systemCustomize1(), {1});
    for (int i = 0; i < As36ControlStorageProcessor::kUdtPersistedSectors; i++) {
        std::vector<uint8_t> primary;
        std::vector<uint8_t> mirror;
        REQUIRE(disk.readSector(As36ControlStorageProcessor::kUdtSector + i, primary));
        REQUIRE(disk.readSector(As36ControlStorageProcessor::kUdtMirrorSector + i, mirror));
        const auto first = expected.begin() + i * storage::DiskBackend::kSectorBytes;
        const auto last = first + storage::DiskBackend::kSectorBytes;
        CHECK(std::equal(first, last, primary.begin()));
        CHECK(primary == mirror);
    }
}

namespace {

// IPL a volume whose UDT area already holds a SIM/36-generated table with
// identity `previous`, as machine model `model`, and return the identity
// the power-on leaves on disk and in low storage.
struct IdentityAfterIpl { uint8_t primary, mirror, lowStorage, copy, personality, hostModel; };

IdentityAfterIpl iplWithModel(const char* model, int previous)
{
    CspEmptyVolume volume(9000);
    configuration::EmulatorConfig config;
    config.model = model;
    config.applyModelHostDefaults();
    machine::MachineState state(1024 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadWrite);
    if (previous >= 0) {
        const std::vector<uint8_t> old =
            GuestLowStorage::synthesizeUnitDefinitionTable(static_cast<uint8_t>(previous));
        for (int base : {As36ControlStorageProcessor::kUdtSector,
                         As36ControlStorageProcessor::kUdtMirrorSector}) {
            for (int i = 0; i < As36ControlStorageProcessor::kUdtPersistedSectors; i++)
                REQUIRE(disk.writeSector(base + i, old.data() + i * storage::DiskBackend::kSectorBytes));
        }
    }
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);
    csp.bringUpControlProcessor();
    csp.iplMainProcessor();

    std::vector<uint8_t> primary;
    std::vector<uint8_t> mirror;
    REQUIRE(disk.readSector(As36ControlStorageProcessor::kUdtSector, primary));
    REQUIRE(disk.readSector(As36ControlStorageProcessor::kUdtMirrorSector, mirror));
    return {primary[11], mirror[11], state.readByte(0x0850), state.readByte(0x08BD),
            state.readByte(0x08E0), state.readByte(0x08E2)};
}

}  // namespace

TEST_CASE("power-on presents the selected machine model's identity")
{
    // The default is the Advanced/36 itself: 89, hosted, host model "150".
    IdentityAfterIpl a36 = iplWithModel("advanced36", -1);
    CHECK(a36.primary == 0x89);
    CHECK(a36.mirror == 0x89);
    CHECK(a36.lowStorage == 0x89);
    CHECK(a36.copy == 0x89);
    CHECK((a36.personality & 0x80) == 0x80);
    CHECK(a36.hostModel == 0xF1);   // EBCDIC '1' of "150"

    // A System/36 system unit has no host: 08E0 bit 80 and 08E2 stay clear.
    struct { const char* model; uint8_t identity; } units[] = {
        {"5360", 0x8E}, {"5360-s3", 0x8C}, {"5362", 0x8F}, {"5363", 0x8B}, {"5364", 0x8D}};
    for (const auto& u : units) {
        CAPTURE(u.model);
        IdentityAfterIpl r = iplWithModel(u.model, -1);
        CHECK(r.primary == u.identity);
        CHECK(r.mirror == u.identity);
        CHECK(r.lowStorage == u.identity);
        CHECK(r.copy == u.identity);
        CHECK((r.personality & 0x80) == 0);
        CHECK(r.hostModel == 0);
    }
}

TEST_CASE("power-on refreshes a SIM/36-generated table with the selected model")
{
    // A volume generated as a 5364 and then started as a 5362 now presents
    // 8F; started as the default it presents the Advanced/36's 89.
    IdentityAfterIpl to5362 = iplWithModel("5362", 0x8D);
    CHECK(to5362.primary == 0x8F);
    CHECK(to5362.mirror == 0x8F);
    CHECK(to5362.lowStorage == 0x8F);

    IdentityAfterIpl toA36 = iplWithModel("advanced36", 0x8D);
    CHECK(toA36.primary == 0x89);
    CHECK(toA36.lowStorage == 0x89);

    IdentityAfterIpl to5364 = iplWithModel("5364", 0x89);
    CHECK(to5364.primary == 0x8D);
    CHECK(to5364.lowStorage == 0x8D);
}

TEST_CASE("guest low storage describes the installed main storage in 2K pages")
{
    struct Expect { int kb; uint16_t pages; };
    for (const Expect e : {Expect{8192, 0x1000}, Expect{1024, 0x0200}, Expect{256, 0x0080}, Expect{7168, 0x0E00}}) {
        CAPTURE(e.kb);
        machine::MachineState m(1024 * 1024, 16 * 1024 * 1024);
        monitor::Tracer trace;
        GuestLowStorage::HostInfo host;
        std::string error;
        REQUIRE(GuestLowStorage::build(m, trace, 819200, host, 0x8D, e.kb, error));
        // SSP 5.1 CNFIGSSP reads 0841..0842 and proposes 2K per page.
        CHECK(m.readHalf(0x0841) == e.pages);
        CHECK(m.readHalf(0x0843) == e.pages);
        CHECK(m.readHalf(0x0852) == e.pages);
        CHECK(m.readHalf(0x0845) == e.pages - 32);
        CHECK(m.readByte(0x0840) == 0x10);
        CHECK(m.readByte(0x084B) == 0x07);
        CHECK(m.readByte(0x084C) == 0x05);
    }
}

TEST_CASE("guest low storage accepts the 5363 system customize selector")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::HostInfo host;
    std::string error;

    REQUIRE(GuestLowStorage::build(m, trace, 819200, host, 0x8B, 8192, error));
    CHECK(m.readByte(0x0850) == 0x8B);
    CHECK(m.readByte(0x08BD) == 0x8B);
}

TEST_CASE("guest low storage writes host processor info only for a hosted machine")
{
    machine::MachineState m(1024 * 1024);
    monitor::Tracer trace;
    GuestLowStorage::HostInfo host;
    host.present = false;
    std::string error;
    REQUIRE(GuestLowStorage::build(m, trace, 819200, host, 0x8F, 2048, error));
    for (int a : {0x08E2, 0x08E3, 0x08E4, 0x08E6, 0x08E7, 0x0A88, 0x0A89, 0x0A8A}) CHECK(m.readByte(a) == 0);

    std::vector<uint8_t> udt = GuestLowStorage::synthesizeUnitDefinitionTable(0x8F);
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()), false);
    CHECK((m.readByte(0x08E0) & 0x80) == 0);
    GuestLowStorage::walkUnitDefinitionTable(m, trace, udt.data(), static_cast<int>(udt.size()), true);
    CHECK((m.readByte(0x08E0) & 0x80) == 0x80);
}

namespace {

// A bare Advanced/36 control processor over 128K of zeroed storage, with
// one task block (TB eyecatcher) at 1000 whose request block is 1100.
struct BareCsp {
    static constexpr int kTask = 0x1000;
    static constexpr int kRequest = 0x1100;
    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state{128 * 1024};
    monitor::Tracer trace;
    storage::DiskBackend disk;
    devices::DeviceSet devices{state, disk, trace};
    As36ControlStorageProcessor csp{state, config, devices, disk, trace};

    explicit BareCsp(const std::vector<std::pair<int, uint8_t>>& bytes = {},
                     storage::VolumeMode mode = storage::VolumeMode::ReadOnly)
        : disk(volume.path.string(), mode)
    {
        std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
        auto taskBlock = [&](int tb) {
            memory[static_cast<std::size_t>(tb)] = 0xE3;
            memory[static_cast<std::size_t>(tb) + 1] = 0xC2;
        };
        taskBlock(kTask);
        memory[kTask + TaskBlock::kOffRequestBlock + 1] = static_cast<uint8_t>(kRequest >> 8);
        for (const auto& b : bytes) memory[static_cast<std::size_t>(b.first)] = b.second;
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
};

}  // namespace

TEST_CASE("SVC 50 refuses a transient that has no body, is the error stub, or is out of range")
{
    BareCsp m;
    CHECK_FALSE(m.transient(0x04));
    CHECK(m.csp.lastRefusal().find("SVC 50: transient 04 (diskette error recovery): not supported") == 0);
    CHECK_FALSE(m.transient(0x1D));
    CHECK(m.csp.lastRefusal().find("SVC 50: transient 1D: table entry is the error stub") == 0);
    CHECK_FALSE(m.transient(0x41));
    CHECK(m.csp.lastRefusal().find("SVC 50: transient 41: above 40; error 55 not supported") == 0);
    // A refused transient frees the area.
    CHECK_FALSE(m.csp.transients().busy());
}

TEST_CASE("the control processor's task table: header, ten empty entries, FFFF, then link-edit fill")
{
    CHECK_FALSE(CspTaskTable::word(0x429F));
    CHECK(CspTaskTable::word(0x42A0) == 0xFFFF);
    CHECK(CspTaskTable::word(0x42A1) == 0x0000);   // byte 2 cleared by $IPL
    CHECK(CspTaskTable::word(0x42A3) == 0x0000);   // byte 7: R4's bits 3F off
    for (int entry = 0x42A6; entry < 0x42C4; entry++) CHECK(CspTaskTable::word(entry) == 0x0000);
    CHECK(CspTaskTable::word(0x42C4) == 0xFFFF);
    CHECK(CspTaskTable::word(0x42C7) == 0xBFA9);
    CHECK_FALSE(CspTaskTable::word(0x42C8));
}

TEST_CASE("transient 03 with +0 bits 08 and 80 reads control storage words into the buffer and leaves +1")
{
    // R5 #MSIPL's block, with a chain bit the machine would follow and SIM/36
    // does not, and +1 nonzero: the control storage loader never writes it.
    std::vector<std::pair<int, uint8_t>> bytes;
    const std::vector<uint8_t> block = {0x98, 0x5A, 0x00, 0x28, 0x42, 0xA0, 0x00, 0x22, 0x00};
    for (std::size_t i = 0; i < block.size(); i++) bytes.push_back({0x2000 + static_cast<int>(i), block[i]});
    for (int i = 0; i < 82; i++) bytes.push_back({0x2000 + 0x200 + i, 0xE2});
    BareCsp m(bytes);
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    REQUIRE(m.transient(0x03));
    CHECK(m.state.readByte(0x2001) == 0x5A);
    CHECK(m.state.readHalf(0x2200) == 0xFFFF);
    CHECK(m.state.readByte(0x2207) == 0x00);
    CHECK(m.state.readHalf(0x2200 + 72) == 0xFFFF);
    CHECK(m.state.readHalf(0x2200 + 78) == 0xBFA9);
    CHECK(m.state.readByte(0x2200 + 80) == 0xE2);
}

TEST_CASE("the release-only transients complete and leave guest storage and registers unchanged")
{
    // #MSTWA's call after a work-station configuration change: XR2 = 800000,
    // inline 00 00.  The table entry only releases the ACE.
    for (uint8_t id : std::vector<uint8_t>{0x0F, 0x10, 0x18, 0x1F, 0x23, 0x29, 0x2B, 0x35}) {
        CAPTURE(id);
        BareCsp m({{0x2000, 0x5A}});
        m.state.msp.pactXr1 = 0x00;
        m.state.msp.xr1 = 0x000000;
        m.state.msp.pactXr2 = 0x80;
        m.state.msp.xr2 = 0x0000;
        m.state.msp.wr[4] = 0x1234;
        CHECK(TransientArea::hasEmulatedBody(id));
        CHECK(TransientArea::name(id) == "release only");
        CHECK(m.transient(id));
        CHECK(m.state.readByte(0x2000) == 0x5A);
        CHECK(m.state.msp.xr1 == 0x000000);
        CHECK(m.state.msp.xr2 == 0x0000);
        CHECK(m.state.msp.wr[4] == 0x1234);
        CHECK_FALSE(m.csp.transients().busy());
    }
    // Neighbouring IDs are not release-only.
    CHECK_FALSE(TransientArea::isReleaseOnly(0x17));
    CHECK_FALSE(TransientArea::isReleaseOnly(0x19));
}

TEST_CASE("SVC 50 refuses when a transient body refuses, and names the inner reason")
{
    BareCsp m;
    // Transient 37, operation 03: a valid time-of-day operation whose body is not
    // modelled.  XR1 is the untranslated block at 2000.
    m.state.writeByte(0x2000, 0x03);
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = 0x2000;
    CHECK_FALSE(m.transient(0x37));
    CHECK(m.csp.lastRefusal().find("SVC 50: transient 37 (time of day): body failed") == 0);
    CHECK(m.csp.lastRefusal().find("caused by: transient 37 (time of day): XR1 block 002000, operation 03 not implemented") !=
          std::string::npos);

    // Operation 05 is modelled: status 00 at +1 and the call completes.
    m.state.writeByte(0x2000, 0x05);
    m.state.writeByte(0x2001, 0xEE);
    m.state.msp.xr1 = 0x2000;
    CHECK(m.transient(0x37));
    CHECK(m.state.readByte(0x2001) == 0x00);

    // A translated XR1 whose page is invalid cannot be resolved.
    m.state.atr[machine::MachineState::kAtrTaskGroup0 + 4] = machine::MachineState::kAtrInvalidMask;
    m.state.msp.pactXr1 = 0x80;
    m.state.msp.xr1 = 0x2000;
    CHECK_FALSE(m.transient(0x37));
    CHECK(m.csp.lastRefusal().find("transient parameter address 802000 is translated and does not resolve") !=
          std::string::npos);
}

TEST_CASE("a corrupt ready list is a machine check, not a silent post")
{
    constexpr int target = 0x1200;
    const int header = GuestLowStorage::queueHeader(40);
    // The ready list's head points past the end of storage; the target task
    // waits on condition 01 only, so posting 01 readies it.
    BareCsp m({{target, 0xE3},
               {target + 1, 0xC2},
               {target + TaskBlock::kOffStat2, 0x01},
               {header, 0x7F},
               {header + 1, 0xFF},
               {header + 2, 0xF0}});
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = target;
    SvcRequest post;
    post.r = 0x1D;
    post.inline1 = 0x01;
    CHECK_FALSE(m.csp.svc(post));
    CHECK(m.csp.lastRefusal().find("machine check: SVC 1D: readying task block 1200 on the ready list (queue 40): "
                                   "chain from") == 0);
    CHECK(m.csp.lastRefusal().find("7FFFF0 is outside storage") != std::string::npos);
}

TEST_CASE("a post to a task already on an intact ready list is not a machine check")
{
    const int header = GuestLowStorage::queueHeader(40);
    BareCsp m({{header + 1, 0x10}, {header + 2, 0x00}});   // the list holds task 1000 alone
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = BareCsp::kTask;
    SvcRequest post;
    post.r = 0x1D;
    post.inline1 = 0x01;
    CHECK(m.csp.svc(post));
}

namespace {

// The #SYSTRAC trace control area as a fresh 7.5 volume carries it: the
// eye-catcher, then the request block image from +08 (table 000600..0007DF
// of 2 sectors, function trace IDs 02 and 10, SVC trace flags for 04, 10,
// 11 and 14) and the disk trace file name at +46.
std::vector<uint8_t> sysTracArea()
{
    std::vector<uint8_t> a(storage::DiskBackend::kSectorBytes, 0);
    const uint8_t head[] = {0x7B, 0xE2, 0xE8, 0xE2, 0xE3, 0xD9, 0xC1, 0xC3, 0x00, 0x00, 0x08};
    std::copy(std::begin(head), std::end(head), a.begin());
    a[0x18] = 0x06;   // +0F..+11 = 000600
    a[0x1A] = 0x02;   // +12 = 2 sectors
    a[0x1C] = 0x07;   // +13..+15 = 0007DF
    a[0x1D] = 0xDF;
    a[0x1E] = 0x20;   // +16: function trace ID 02
    a[0x20] = 0x80;   // +18: function trace ID 10
    a[0x2E] = 0x08;   // +26: SVC 04
    a[0x30] = 0xC8;   // +28: SVC 10, 11, 14
    const uint8_t name[] = {0x7B, 0xE3, 0xD9, 0xC1, 0xC3, 0xC5, 0xF0, 0xF0};   // #TRACE00
    std::copy(std::begin(name), std::end(name), a.begin() + 0x46);
    return a;
}

struct TraceCsp : BareCsp {
    static constexpr int kBlock = 0x2000;
    static constexpr int kAreaSector = 9;   // 0A0F holds the 1-based address 10
    TraceCsp() : BareCsp({}, storage::VolumeMode::Overlay)
    {
        state.writeAddr24(0x0A0F, kAreaSector + 1);
        state.msp.pactXr2 = 0x00;
        state.msp.xr2 = kBlock;
    }
    void writeArea(const std::vector<uint8_t>& a) { REQUIRE(disk.writeSector(kAreaSector, a.data())); }
    std::vector<uint8_t> area()
    {
        std::vector<uint8_t> a;
        REQUIRE(disk.readSector(kAreaSector, a));
        return a;
    }
    void request(uint8_t flags)
    {
        state.writeByte(kBlock, flags);
        state.writeByte(kBlock + 1, 0x00);
    }
};

}  // namespace

TEST_CASE("transient 0E without a #SYSTRAC area answers 01 and leaves the sector alone")
{
    TraceCsp m;
    for (uint8_t flags : {uint8_t{0xA6}, uint8_t{0x66}, uint8_t{0x46}}) {
        m.request(flags);
        m.state.writeByte(TraceCsp::kBlock + 0x06, 0x5A);
        m.state.writeByte(TraceCsp::kBlock + 0x0E, 0x22);
        m.state.writeByte(TraceCsp::kBlock + 0x20, 0x02);
        CHECK(m.transient(0x0E));
        CHECK(m.state.readByte(TraceCsp::kBlock + 0x06) == 0x01);
        CHECK(m.state.readByte(TraceCsp::kBlock + 0x0E) == 0x00);
        CHECK(m.state.readByte(TraceCsp::kBlock + 0x20) == 0x02);
    }
    CHECK(m.area() == std::vector<uint8_t>(storage::DiskBackend::kSectorBytes, 0));

    // The eye-catcher alone is not enough: +1A must be nonzero too.
    std::vector<uint8_t> a = sysTracArea();
    a[0x1A] = 0;
    m.writeArea(a);
    m.request(0xA6);
    CHECK(m.transient(0x0E));
    CHECK(m.state.readByte(TraceCsp::kBlock + 0x06) == 0x01);
}

TEST_CASE("transient 0E A6 then 66 reads the #SYSTRAC area and sets the trace from it")
{
    TraceCsp m;
    m.writeArea(sysTracArea());

    // A6: the block becomes the area's image from +08; +06 = 00.
    m.request(0xA6);
    m.state.writeByte(TraceCsp::kBlock + 0x3C, 0x55);
    CHECK(m.transient(0x0E));
    std::vector<uint8_t> a = sysTracArea();
    for (int i = 0; i < 0x46; i++) {
        const uint8_t expected = i == 0x3C ? 0 : i == 0x0E ? 0 : a[static_cast<std::size_t>(8 + i)];
        CHECK_MESSAGE(m.state.readByte(TraceCsp::kBlock + i) == expected, "block +", i);
    }
    CHECK(m.state.readByte(0x0250) == 0x00);
    CHECK(m.area() == a);

    // 66, as #MSTR sends it: the image with the request flags in +00 and
    // +0E bit 02 on (write the table to disk).
    m.request(0x66);
    m.state.writeByte(TraceCsp::kBlock + 0x0E, 0x02);
    CHECK(m.transient(0x0E));
    CHECK(m.state.readByte(TraceCsp::kBlock + 0x06) == 0x00);
    CHECK(m.state.readByte(TraceCsp::kBlock + 0x0E) == 0x02);
    CHECK(m.state.readByte(0x0250) == 0x20);
    CHECK(m.state.readByte(0x0252) == 0x80);
    const auto& t = m.csp.nativeTrace();
    CHECK(t.start == 0x000600);
    CHECK(t.next == 0x000600);
    CHECK(t.end == 0x0007DF);
    CHECK(t.tableSectors == 2);
    CHECK(t.svcFlags[0x04] == 1);
    CHECK(t.svcFlags[0x10] == 1);
    CHECK(t.svcFlags[0x12] == 0);
    CHECK(t.svcFlags[0x14] == 1);
    CHECK(t.flags == 0x01);
    std::vector<uint8_t> after = m.area();
    CHECK(after[0x16] == 0x02);   // the status byte goes back to the area
    after[0x16] = 0;
    CHECK(after == a);

    // A later A6 sees the status the 66 left.
    m.request(0xA6);
    CHECK(m.transient(0x0E));
    CHECK(m.state.readByte(TraceCsp::kBlock + 0x0E) == 0x02);

    // The native state rides in the checkpoint.
    std::vector<int> saved = m.csp.captureNativeTrace();
    TraceCsp other;
    std::string failure;
    REQUIRE(other.csp.restoreNativeTrace(saved, failure));
    CHECK(other.csp.captureNativeTrace() == saved);
    CHECK_FALSE(other.csp.restoreNativeTrace({1, 2}, failure));
}

TEST_CASE("transient 0E refuses the arms it does not model, before changing anything")
{
    TraceCsp m;
    m.writeArea(sysTracArea());
    for (uint8_t flags : {uint8_t{0x50}, uint8_t{0x48}, uint8_t{0x81}}) {
        m.request(flags);
        m.state.writeByte(TraceCsp::kBlock + 0x06, 0x5A);
        CHECK_FALSE(m.transient(0x0E));
        CHECK(m.state.readByte(TraceCsp::kBlock + 0x06) == 0x5A);
    }
    CHECK(m.csp.lastRefusal().find("bit 01 (code in ACE) not supported") != std::string::npos);
    m.request(0x66);
    m.state.writeByte(TraceCsp::kBlock + 1, 0x02);
    CHECK_FALSE(m.transient(0x0E));
    CHECK(m.csp.lastRefusal().find("modifier bit 02 not supported") != std::string::npos);
    m.state.writeAddr24(0x0A0F, 0);
    m.request(0xA6);
    CHECK_FALSE(m.transient(0x0E));
    CHECK(m.csp.lastRefusal().find("outside the volume") != std::string::npos);
}

TEST_CASE("SVC 1A logs an enabled function into the main storage trace table and wraps")
{
    TraceCsp m;
    m.writeArea(sysTracArea());
    SvcRequest log;
    log.r = 0x1A;
    log.inline1 = 0x10;
    log.inline2 = 0x01;
    log.inline3 = 0x03;

    // Enabled in 0250 but no table set up yet: refused.
    m.state.writeByte(0x0252, 0x80);
    CHECK_FALSE(m.csp.svc(log));
    CHECK(m.csp.lastRefusal().find("no main storage trace table is set up") != std::string::npos);

    m.request(0xA6);
    REQUIRE(m.transient(0x0E));
    m.request(0x66);
    REQUIRE(m.transient(0x0E));

    const uint8_t data[] = {0xC1, 0xC2, 0xC3};
    m.state.write(0x3000, data, 3);
    m.state.msp.xr2 = 0x3000;
    CHECK(m.csp.svc(log));
    CHECK(m.state.readByte(0x0600) == 0x10);
    CHECK(m.state.readByte(0x0601) == 0x01);
    CHECK(m.state.readByte(0x0602) == 0xC1);
    CHECK(m.state.readByte(0x0604) == 0xC3);
    CHECK(m.state.readByte(0x0605) == 0x00);
    CHECK(m.csp.nativeTrace().next == 0x0620);

    // Disabled functions log nothing.
    log.inline1 = 0x11;
    CHECK(m.csp.svc(log));
    CHECK(m.csp.nativeTrace().next == 0x0620);

    // 0600..07DF holds 15 entries; the 16th wraps to the start.
    log.inline1 = 0x10;
    for (int i = 1; i < 15; i++) CHECK(m.csp.svc(log));
    CHECK(m.csp.nativeTrace().next == 0x0600);
    CHECK((m.csp.nativeTrace().status & 0x01) == 0x01);
}

TEST_CASE("transient 3F takes the no-native-device exit: WR4 = 0000, blocks unchanged")
{
    BareCsp m;
    m.state.msp.wr[4] = 0x1234;
    m.state.writeByte(0x2051, 0x00);
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = 0x2000;
    CHECK(m.transient(0x3F));
    CHECK(m.state.msp.wr[4] == 0x0000);
    CHECK(m.state.readByte(0x2051) == 0x00);

    m.state.msp.wr[4] = 0x1234;
    CHECK_FALSE(m.transient(0x3F, 0x01, 0x00));
    CHECK(m.csp.lastRefusal().find("transient 3F (device inquiry): inline 01 00 not supported; WR4 unchanged") !=
          std::string::npos);
    CHECK(m.state.msp.wr[4] == 0x1234);
}

TEST_CASE("transient 0A operation 00 writes the pre-dispatch date for a privileged caller only")
{
    BareCsp m;
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    const uint8_t buffer[] = {0x08, 0x01, 0x01, 0x02, 0x05, 0x09, 0x04, 0x04, 0x02, 0x06, 0x01, 0x02, 0x01, 0x05};
    for (int i = 0; i < 14; i++) m.state.writeByte(0x2000 + i, buffer[i]);
    CHECK(m.transient(0x0A, 0x00));
    for (int i = 0; i < 8; i++) CHECK(m.state.readByte(0x2000 + i) == buffer[i]);
    const auto now = m.state.clock.timeOfDay();
    CHECK(m.state.readByte(0x2008) == 0xF0 + now.month / 10);
    CHECK(m.state.readByte(0x2009) == 0xF0 + now.month % 10);
    for (int i = 8; i < 14; i++) CHECK((m.state.readByte(0x2000 + i) & 0xF0) == 0xF0);

    // An unprivileged caller (PMR bit 7, saved at rb+19 bit 0) is error
    // stop 23, which the interval timer reaches only after the
    // pre-dispatch date.
    for (int i = 0; i < 14; i++) m.state.writeByte(0x2000 + i, buffer[i]);
    m.state.msp.setPmr(static_cast<uint8_t>(m.state.msp.pmr() | machine::MspRegisters::kPmrNotPrivileged));
    CHECK_FALSE(m.transient(0x0A, 0x00));
    CHECK(m.csp.lastRefusal().find("unprivileged") != std::string::npos);
    for (int i = 0; i < 8; i++) CHECK(m.state.readByte(0x2000 + i) == buffer[i]);
    for (int i = 8; i < 14; i++) CHECK((m.state.readByte(0x2000 + i) & 0xF0) == 0xF0);
}

TEST_CASE("the supervisor call error exit stops the machine in a system task and ends any other task")
{
    // SVC 06 with length 0 is the storage assign's SVC error return, code 52.
    auto assignZero = [](BareCsp& m) {
        m.state.msp.pactXr1 = 0x00;
        m.state.msp.xr1 = 0x0000;
        SvcRequest assign;
        assign.r = 0x06;
        return m.csp.svc(assign);
    };
    const int tb = BareCsp::kTask;

    // Task ids 0009 (the IPL task) and 0019 are system tasks: the abnormal
    // end's task-id test reaches the invalid-request abend, so the machine stops and the task block
    // is untouched.
    for (uint8_t id : {uint8_t{0x09}, uint8_t{0x19}}) {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, id}});
        CHECK_FALSE(assignZero(m));
        CHECK(m.csp.lastRefusal().find(fmt::format("SVC 06: the SVC error exit code 52 in system task 00{:02X}", id)) !=
              std::string::npos);
        CHECK(m.csp.lastRefusal().find("invalid-request abend, MIC 0052: system termination, machine stops") !=
              std::string::npos);
        CHECK(m.state.readByte(tb + TaskBlock::kOffStatus) == 0x00);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0000);
    }

    // A task already ending abnormally is a recursive abend: the invalid-request abend again.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}, {tb + TaskBlock::kOffStatus, TaskBlock::kStatusAbnormalTermination}});
        CHECK_FALSE(assignZero(m));
        CHECK(m.csp.lastRefusal().find("already ending abnormally") != std::string::npos);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0000);
    }

    // Any other task ends abnormally with MIC 0052 (the code in decimal) and
    // heads for transfer slot 1D; with no transfer control table here the
    // continuation itself cannot be entered, which is not an invalid-request abend.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        CHECK_FALSE(assignZero(m));
        CHECK(m.csp.lastRefusal().find("invalid-request abend") == std::string::npos);
        CHECK((m.state.readByte(tb + TaskBlock::kOffStatus) & TaskBlock::kStatusAbnormalTermination) != 0);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0052);
        CHECK(m.state.readHalf(GuestLowStorage::kLowStorage) == 0x0052);
    }

    // A valid length is not an error at all.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x09}});
        m.state.msp.pactXr1 = 0x00;
        m.state.msp.xr1 = 0x0010;
        SvcRequest assign;
        assign.r = 0x06;
        m.csp.svc(assign);
        CHECK(m.csp.lastRefusal().find("SVC error exit") == std::string::npos);
    }
}

TEST_CASE("SVC 22 stops the machine below MIC 0100 and in a system task, and otherwise ends the task")
{
    // Q bit 7: the task block is in XR1.
    auto dump = [](BareCsp& m, int mic) {
        m.state.msp.pactXr1 = 0x00;
        m.state.msp.xr1 = BareCsp::kTask;
        SvcRequest request;
        request.r = 0x22;
        request.q = 0x01;
        request.inline1 = static_cast<uint8_t>(mic >> 8);
        request.inline2 = static_cast<uint8_t>(mic);
        return m.csp.svc(request);
    };
    const int tb = BareCsp::kTask;

    // MIC 00EF (SYS-0239) is below 0100: the invalid-request abend, whatever the task.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        CHECK_FALSE(dump(m, 0x00EF));
        CHECK(m.csp.lastRefusal().find("MIC 00EF") != std::string::npos);
        CHECK(m.csp.lastRefusal().find("invalid-request abend, MIC 0239: system termination, machine stops") !=
              std::string::npos);
        CHECK(m.state.readByte(tb + TaskBlock::kOffStatus) == 0x00);
    }

    // MIC 01F4 in the IPL task (0009): the general arm's task-id test.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x09}});
        CHECK_FALSE(dump(m, 0x01F4));
        CHECK(m.csp.lastRefusal().find("in system task 0009") != std::string::npos);
        CHECK(m.csp.lastRefusal().find("invalid-request abend, MIC 0500") != std::string::npos);
        CHECK(m.state.readByte(tb + TaskBlock::kOffStatus) == 0x00);
    }

    // MIC 01F4 in task 0002: it ends abnormally with MIC 0500.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        CHECK_FALSE(dump(m, 0x01F4));   // no transfer control table to continue through here
        CHECK(m.csp.lastRefusal().find("invalid-request abend") == std::string::npos);
        CHECK((m.state.readByte(tb + TaskBlock::kOffStatus) & TaskBlock::kStatusAbnormalTermination) != 0);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0500);
    }

    // A dump of a task already ending abnormally is the error dump's invalid-request abend 2D.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}, {tb + TaskBlock::kOffStatus, TaskBlock::kStatusAbnormalTermination}});
        CHECK_FALSE(dump(m, 0x01F4));
        CHECK(m.csp.lastRefusal().find("recursive abnormal termination") != std::string::npos);
    }
}

TEST_CASE("transient 0A operation 40 formats the time of day by the TRB representation")
{
    // 2026-12-16 12:34:56.789: 45 296 789 ms is 5 529 393 (00545F31) timer
    // units of 8.192 ms, which the timer-units-to-seconds conversion turns back into 45 296 (0000B0F0)
    // whole seconds.
    machine::GuestClock::Civil when;
    when.year = 2026;
    when.month = 12;
    when.day = 16;
    when.hour = 12;
    when.minute = 34;
    when.second = 56;
    when.millisecond = 789;
    const long long local = machine::GuestClock::fromCivil(when);
    BareCsp m;
    m.state.clock = machine::GuestClock([] { return 0LL; }, [local] { return local; });
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;

    auto run = [&m](uint8_t control) {
        m.state.writeByte(0x2000, control);
        m.state.writeByte(0x2001, 0xA5);
        for (int i = 2; i < 14; i++) m.state.writeByte(0x2000 + i, 0xE2);
        m.state.writeByte(0x200E, 0x5A);
        return m.transient(0x0A, 0x40);
    };
    auto bytes = [&m](int from, int count) {
        std::vector<uint8_t> out;
        for (int i = 0; i < count; i++) out.push_back(m.state.readByte(0x2000 + from + i));
        return out;
    };
    const std::vector<uint8_t> date = {0xF1, 0xF2, 0xF1, 0xF6, 0xF2, 0xF6};

    // Representation 2 (#MSRR on R5, CNFIGICF on 7.5): 0000 and the timer
    // units as a binary fullword.
    CHECK(run(0x02));
    CHECK(bytes(0, 2) == std::vector<uint8_t>{0x02, 0xA5});
    CHECK(bytes(2, 6) == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x54, 0x5F, 0x31});
    CHECK(bytes(8, 6) == date);
    CHECK(m.state.readByte(0x200E) == 0x5A);

    // Representation 4: 0000 and whole seconds as a binary fullword.
    CHECK(run(0x04));
    CHECK(bytes(2, 6) == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x00, 0xB0, 0xF0});
    CHECK(bytes(8, 6) == date);

    // Representations 8 and 1 (the control bits above the nibble do not
    // matter): zoned HHMMSS.
    for (uint8_t control : {uint8_t{0x08}, uint8_t{0x01}, uint8_t{0x48}}) {
        CHECK(run(control));
        CHECK(bytes(2, 6) == std::vector<uint8_t>{0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6});
        CHECK(bytes(8, 6) == date);
    }

    // Any other representation is the timer formatter's error stop 18: refused, with only
    // the pre-dispatch date written.
    CHECK_FALSE(run(0x03));
    CHECK(m.csp.lastRefusal().find("representation 3 is error stop 18") != std::string::npos);
    CHECK(bytes(2, 6) == std::vector<uint8_t>(6, 0xE2));
    CHECK(bytes(8, 6) == date);
    CHECK(m.state.readByte(0x200E) == 0x5A);
}

TEST_CASE("transient 0A registers a type-4 timeout in seconds and the 38 cancel returns its remaining time")
{
    BareCsp m;
    m.state.clock = machine::GuestClock([] { return 0LL; }, [] { return 0LL; });
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    // #CPSC's 84 02 with five seconds.
    m.state.writeByte(0x2000, 0x84);
    m.state.writeByte(0x2001, 0x02);
    m.state.writeByte(0x2007, 0x05);
    CHECK(m.transient(0x0A, 0x20));
    auto timers = m.csp.nativeTimerState();
    REQUIRE(timers.size() == 1);
    CHECK(timers[0].type == 0);
    CHECK(timers[0].key == 0x02);
    CHECK(timers[0].remainingUnits == 5u * 15625u / 128u);

    // Representation 3 is none of the remaining-time conversion's (error stop 24), so it is refused.
    m.state.msp.xr2 = 0x2100;
    m.state.writeByte(0x2100, 0x83);
    m.state.writeByte(0x2101, 0x03);
    m.state.writeByte(0x2107, 0x05);
    CHECK_FALSE(m.transient(0x0A, 0x20));
    CHECK(m.csp.lastRefusal().find("shape 83 03: representation 3 is error stop 24") != std::string::npos);
    CHECK(m.csp.nativeTimerState().size() == 1);

    // #CPSC's cancel: control 08, the same key, inline 38.
    m.state.msp.xr2 = 0x2200;
    m.state.writeByte(0x2200, 0x08);
    m.state.writeByte(0x2201, 0x02);
    CHECK(m.transient(0x0A, 0x38));
    CHECK(m.csp.nativeTimerState().empty());
    CHECK(m.state.readByte(0x2202) == 0xF0);
    CHECK(m.state.readByte(0x2205) == 0xF0);
    // 610 units are 4.99712 seconds, truncated.
    CHECK(m.state.readByte(0x2207) == 0xF4);
}

TEST_CASE("a type-4 timer with control 40 waits the caller until its expiry posts 04")
{
    long long now = 1000000000LL;
    BareCsp m;
    m.state.clock = machine::GuestClock([&now] { return now; }, [] { return 0LL; });
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    // $FRE0's 44 01 with five seconds.
    m.state.writeByte(0x2000, 0x44);
    m.state.writeByte(0x2001, 0x01);
    m.state.writeByte(0x2007, 0x05);
    CHECK(m.transient(0x0A, 0x20));
    CHECK((m.state.readByte(BareCsp::kTask + TaskBlock::kOffState) & 0x80) != 0);
    CHECK((m.state.readByte(BareCsp::kTask + TaskBlock::kOffStat2) & 0x04) != 0);

    int expired = 0;
    now += 4000000000LL;
    CHECK_FALSE(m.csp.serviceDueNativeTimers(expired));
    CHECK(expired == 0);
    now += 2000000000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 1);
    CHECK((m.state.readByte(BareCsp::kTask + TaskBlock::kOffStat2) & 0x04) == 0);
    CHECK(m.csp.nativeTimerState().empty());
}

TEST_CASE("transient 0A operation 20 takes a zoned HHMMSS interval: 8 relative, 1 the next time of day")
{
    long long now = 1000000000LL;
    machine::GuestClock::Civil when;
    when.year = 2026;
    when.month = 12;
    when.day = 16;
    when.hour = 12;
    when.minute = 0;
    when.second = 0;
    const long long local = machine::GuestClock::fromCivil(when);
    BareCsp m;
    m.state.clock = machine::GuestClock([&now] { return now; }, [local] { return local; });
    m.state.msp.pactXr2 = 0x00;
    auto trb = [&m](int at, uint8_t control, uint8_t key, const char* hhmmss) {
        m.state.writeByte(at, control);
        m.state.writeByte(at + 1, key);
        for (int i = 0; i < 6; i++) m.state.writeByte(at + 2 + i, static_cast<uint8_t>(0xF0 | (hhmmss[i] - '0')));
        m.state.msp.xr2 = static_cast<uint16_t>(at);
    };
    // The clock is held until the expiry checks, so what remains is the
    // whole interval.
    auto interval = [&m](uint8_t key) {
        for (const auto& t : m.csp.nativeTimerState())
            if (t.key == key) return t.remainingUnits;
        return 0xFFFFFFFFu;
    };

    // ENABLE's 88 96: sixty seconds, relative, posting.
    trb(0x2000, 0x88, 0x96, "000060");
    CHECK(m.transient(0x0A, 0x20));
    CHECK(interval(0x96) == 60u * 15625u / 128u);
    // Only each digit's low nibble counts: 01:02:03.
    trb(0x2100, 0x18, 0x02, "010203");
    m.state.writeByte(0x2102, 0x30);
    CHECK(m.transient(0x0A, 0x20));
    CHECK(interval(0x02) == 3723u * 15625u / 128u);

    // Representation 1 is a time of day.  At 12:00:00, 12:00:30 is thirty
    // seconds away; 11:59:30 has passed, so it is the next day's, a day
    // less thirty seconds away, counted in whole units as the machine does.
    const uint32_t noon = 12u * 3600u * 15625u / 128u;
    trb(0x2200, 0x11, 0x03, "120030");
    CHECK(m.transient(0x0A, 0x20));
    CHECK(interval(0x03) == 43230u * 15625u / 128u - noon);
    trb(0x2300, 0x11, 0x04, "115930");
    CHECK(m.transient(0x0A, 0x20));
    CHECK(interval(0x04) == 43170u * 15625u / 128u + 0x00A0EEBBu - noon);

    // Each expires on time: the thirty-second time of day first, then the
    // sixty-second relative timer, which completes its element.
    int expired = 0;
    now += 3661LL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 0);
    now += 2LL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 1);
    CHECK(interval(0x03) == 0xFFFFFFFFu);
    now += 3662LL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 1);
    CHECK(interval(0x96) == 0xFFFFFFFFu);
    CHECK(m.state.readAddr24(BareCsp::kTask + TaskBlock::kOffCompleteQueue) != 0);
}

TEST_CASE("a control-40 timer in timer units waits the caller until its one-shot expiry posts 04")
{
    long long now = 1000000000LL;
    BareCsp m;
    m.state.clock = machine::GuestClock([&now] { return now; }, [] { return 0LL; });
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    // Representation 2: +4..+7 counts 8.192 ms timer units; 3D is about half
    // a second.
    m.state.writeByte(0x2000, 0x42);
    m.state.writeByte(0x2001, 0x01);
    m.state.writeByte(0x2007, 0x3D);
    CHECK(m.transient(0x0A, 0x20));
    auto timers = m.csp.nativeTimerState();
    REQUIRE(timers.size() == 1);
    CHECK(timers[0].remainingUnits == 0x3Du);
    CHECK((m.state.readByte(BareCsp::kTask + TaskBlock::kOffStat2) & 0x04) != 0);

    int expired = 0;
    now += 0x3CLL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 0);
    now += 2LL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 1);
    CHECK((m.state.readByte(BareCsp::kTask + TaskBlock::kOffStat2) & 0x04) == 0);
    // One shot: nothing is re-armed.
    CHECK(m.csp.nativeTimerState().empty());
}

TEST_CASE("a control-80 timer keeps its element on queue 29 and its one-shot expiry completes it to the owner")
{
    long long now = 1000000000LL;
    BareCsp m;
    m.state.clock = machine::GuestClock([&now] { return now; }, [] { return 0LL; });
    const int queue29 = GuestLowStorage::queueHeader(29);
    const int complete = BareCsp::kTask + TaskBlock::kOffCompleteQueue;
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    // #CPTC's 82 01 with 488 units.
    m.state.writeByte(0x2000, 0x82);
    m.state.writeByte(0x2001, 0x01);
    m.state.writeByte(0x2006, 0x01);
    m.state.writeByte(0x2007, 0xE8);
    CHECK(m.transient(0x0A, 0x20));
    const int ace = m.state.readAddr24(queue29);
    REQUIRE(ace != 0);
    CHECK(m.state.readHalf(ace) == ActionControlElement::kEyecatcher);
    CHECK(m.state.readByte(ace + ActionControlElement::kOffFlags) == 0xC8);
    CHECK(m.state.readAddr24(ace + ActionControlElement::kOffTaskBlock) == BareCsp::kTask);
    CHECK(m.state.readHalf(ace + ActionControlElement::kOffEventType) == 0x0100);
    CHECK(m.state.readAddr24(ace + ActionControlElement::kOffXr1Copy) == 0x000101);
    CHECK(m.state.readAddr24(complete) == 0);

    // Not yet due: nothing moves.
    int expired = 0;
    now += 487LL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 0);
    CHECK(m.state.readAddr24(queue29) == ace);

    // Due: the element leaves queue 29 for the owner's complete queue and
    // the registration is gone, not re-armed for a day.
    now += 2LL * 8192000LL;
    m.csp.serviceDueNativeTimers(expired);
    CHECK(expired == 1);
    CHECK(m.state.readAddr24(queue29) == 0);
    CHECK(m.state.readAddr24(complete) == ace);
    CHECK(m.csp.nativeTimerState().empty());

    // A multiple wait with event types takes it: WR6 = 0100, XR1 = 000101,
    // the values #CPTC compares against its timer key.
    SvcRequest wait;
    wait.r = 0x02;
    wait.q = 0x0C;
    m.state.msp.wr[6] = 0x0000;
    CHECK(m.csp.svc(wait));
    CHECK(m.state.msp.wr[6] == 0x0100);
    CHECK(m.state.msp.xr1 == 0x0101);
    CHECK(m.state.readAddr24(complete) == 0);
}

TEST_CASE("cancelling or replacing a control-80 timer frees its kept element without a post")
{
    BareCsp m;
    const int queue29 = GuestLowStorage::queueHeader(29);
    const int complete = BareCsp::kTask + TaskBlock::kOffCompleteQueue;
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    m.state.writeByte(0x2000, 0x82);
    m.state.writeByte(0x2001, 0x01);
    m.state.writeByte(0x2007, 0xF4);
    CHECK(m.transient(0x0A, 0x20));
    const int first = m.state.readAddr24(queue29);
    REQUIRE(first != 0);

    // The same task and key again: one registration, one element.
    m.state.msp.xr2 = 0x2000;
    CHECK(m.transient(0x0A, 0x20));
    CHECK(m.csp.nativeTimerState().size() == 1);
    const int second = m.state.readAddr24(queue29);
    REQUIRE(second != 0);
    CHECK(m.state.readAddr24(second + ActionControlElement::kOffChainLink) == 0);

    // The 38 cancel with control 08 and the same key drops it.
    m.state.msp.xr2 = 0x2100;
    m.state.writeByte(0x2100, 0x08);
    m.state.writeByte(0x2101, 0x01);
    CHECK(m.transient(0x0A, 0x38));
    CHECK(m.csp.nativeTimerState().empty());
    CHECK(m.state.readAddr24(queue29) == 0);
    CHECK(m.state.readAddr24(complete) == 0);
}

TEST_CASE("a control-80 timer whose Q has bit 3 on belongs to the task named in XR1")
{
    constexpr int other = 0x1200;
    BareCsp m({{other, 0xE3}, {other + 1, 0xC2}});
    m.state.msp.pactXr2 = 0x00;
    m.state.msp.xr2 = 0x2000;
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = other;
    // #CCJS's 84 03 (ten seconds) for the IPL task.
    m.state.writeByte(0x2000, 0x84);
    m.state.writeByte(0x2001, 0x03);
    m.state.writeByte(0x2007, 0x0A);
    SvcRequest r;
    r.r = 0x50;
    r.q = 0x10;
    r.inline1 = 0x0A;
    r.inline2 = 0x20;
    CHECK(m.csp.svc(r));
    auto timers = m.csp.nativeTimerState();
    REQUIRE(timers.size() == 1);
    CHECK(timers[0].taskBlock == other);
    const int ace = m.state.readAddr24(GuestLowStorage::queueHeader(29));
    REQUIRE(ace != 0);
    CHECK(m.state.readAddr24(ace + ActionControlElement::kOffTaskBlock) == other);
    CHECK(m.state.readAddr24(ace + ActionControlElement::kOffXr1Copy) == 0x000103);

    // XR1 naming no task block: the timer inquiry answers zero, nothing is registered.
    m.state.msp.xr1 = 0x2400;
    m.state.writeByte(0x2001, 0x04);
    CHECK(m.csp.svc(r));
    CHECK(m.csp.nativeTimerState().size() == 1);
}

namespace {

// Two synthetic load members on a scratch volume, each one sector, both
// loaded at page 2 (real 1000) and both needing the system transient area.
// Neither is SSP code: the header names them TRNA/TRNB and the body is a
// fill pattern.
struct TransientPairVolume {
    std::filesystem::path path;

    static std::vector<uint8_t> member(const char* name, uint8_t fill)
    {
        std::vector<uint8_t> sector(storage::DiskBackend::kSectorBytes, fill);
        std::vector<uint8_t> text = storage::Ebcdic::fromAscii(name, storage::Ebcdic::CodePage::Cp037);
        std::copy(text.begin(), text.end(), sector.begin() + LoadMemberHeader::kOffName);
        sector[LoadMemberHeader::kOffMode] = 0x00;          // runs untranslated, in place
        sector[LoadMemberHeader::kOffFlags] = 0x00;
        sector[LoadMemberHeader::kOffRequestBlockUnits] = 0x00;
        sector[LoadMemberHeader::kOffLoadPage] = 0x02;      // real 1000
        sector[LoadMemberHeader::kOffSectors] = 0x01;
        return sector;
    }

    TransientPairVolume()
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-transient-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + ".img");
        std::vector<uint8_t> bytes(8 * storage::DiskBackend::kSectorBytes, 0);
        std::vector<uint8_t> a = member("TRNA ", 0xAA);
        std::vector<uint8_t> b = member("TRNB ", 0xBB);
        std::copy(a.begin(), a.end(), bytes.begin() + 2 * storage::DiskBackend::kSectorBytes);   // sector 3, 1-based
        std::copy(b.begin(), b.end(), bytes.begin() + 4 * storage::DiskBackend::kSectorBytes);   // sector 5, 1-based
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    TransientPairVolume(const TransientPairVolume&) = delete;
    TransientPairVolume& operator=(const TransientPairVolume&) = delete;
    ~TransientPairVolume() { std::filesystem::remove(path); }
};

}  // namespace

// A task suspended inside a system transient (real 1000) whose module was
// overwritten by another task's transient load must resume in its OWN
// module, with the working storage it had stored inside that module's
// image.  Without the reload it executes the other module's bytes at its
// own instruction address: on SSP 7.5 that sent a priority-C4 job task
// through DD1OP's SVC 10 into #WDOP with nonsense registers, where it walked
// a chain that never ends and starved every lower-priority task.
TEST_CASE("a task dispatched back into a displaced system transient resumes in its own image")
{
    constexpr int taskA = 0x3000, rbA = 0x3100, pbA = 0x3200;   // suspended in TRNA, priority C4
    constexpr int taskB = 0x3400, rbB = 0x3500, pbB = 0x3600;   // suspended in TRNB, priority 85
    const int readyHeader = GuestLowStorage::queueHeader(40);

    TransientPairVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(memory, taskB, rbB, failure));

    auto taskBlock = [&](int tb, int rb, uint8_t priority) {
        state.writeHalf(tb, GuestLowStorage::kEyeTaskBlock);
        state.writeByte(tb + TaskBlock::kOffPriority, priority);
        state.writeAddr24(tb + TaskBlock::kOffRequestBlock, rb);
        state.writeHalf(rb, GuestLowStorage::kEyeRequestBlock);
        state.writeByte(rb + RequestBlock::kOffLengthUnits, 8);
    };
    taskBlock(taskA, rbA, 0xC4);
    taskBlock(taskB, rbB, 0x85);
    ProgramBlock::build(state, pbA, 3, 1, 0x02);
    ProgramBlock::build(state, pbB, 5, 1, 0x02);
    state.writeAddr24(rbA + RequestBlock::kOffProgramBlock, pbA);
    state.writeAddr24(rbB + RequestBlock::kOffProgramBlock, pbB);
    // A was suspended at 1040 inside TRNA, waiting on condition 01.  B runs
    // and is alone on the ready list.
    state.writeHalf(rbA + RequestBlock::kOffIar, 0x1040);
    state.writeByte(taskA + TaskBlock::kOffState, 0x80);
    state.writeByte(taskA + TaskBlock::kOffStat2, 0x01);
    state.writeAddr24(readyHeader, taskB);

    auto postA = [&] {
        state.msp.pactXr1 = 0x00;
        state.msp.xr1 = static_cast<uint16_t>(taskA);
        SvcRequest post;
        post.r = 0x1D;
        post.inline1 = 0x01;
        REQUIRE(csp.svc(post));
    };
    const std::vector<uint8_t> a = TransientPairVolume::member("TRNA ", 0xAA);
    const std::vector<uint8_t> b = TransientPairVolume::member("TRNB ", 0xBB);

    // B posts A; A outranks B and takes the processor in TRNA.
    postA();
    REQUIRE(csp.currentTaskBlock() == taskA);
    CHECK(state.msp.iar == 0x1040);
    CHECK(state.readByte(0x1040) == 0xAA);

    // A keeps working storage inside its own image, then waits.  B is
    // dispatched and its TRNB displaces TRNA from the area.
    state.writeByte(0x1080, 0x5A);
    state.msp.iar = 0x1050;
    SvcRequest wait;
    wait.r = 0x1E;
    wait.inline1 = 0x01;
    REQUIRE(csp.svc(wait));
    REQUIRE(csp.currentTaskBlock() == taskB);
    std::vector<uint8_t> resident(b.size());
    state.read(0x1000, resident.data(), static_cast<int>(resident.size()));
    CHECK(resident == b);
    CHECK(ProgramBlock::pagesReady(state, pbA) == 0);

    // The displaced image is machine state: it survives a checkpoint.
    As36ControlStorageProcessor::CheckpointState saved;
    REQUIRE(csp.captureCheckpoint(saved, failure));
    CHECK_FALSE(saved.displacedTransientImages.empty());
    REQUIRE(csp.restoreCheckpoint(saved, failure));

    // B posts A again: A resumes after its wait, in TRNA, with its own
    // stored byte - not in TRNB, and not in a fresh disk copy of TRNA.
    postA();
    REQUIRE(csp.currentTaskBlock() == taskA);
    CHECK(state.msp.iar == 0x1050);
    CHECK(state.readByte(0x1050) == 0xAA);
    CHECK(state.readByte(0x1080) == 0x5A);
    std::vector<uint8_t> expected = a;
    expected[0x80] = 0x5A;
    state.read(0x1000, resident.data(), static_cast<int>(resident.size()));
    CHECK(resident == expected);
    CHECK(ProgramBlock::pagesReady(state, pbA) == ProgramBlock::pageCount(state, pbA));
}

TEST_CASE("a Test and Set waiter that is posted re-issues its call once and resumes past it holding the bit")
{
    // The dispatcher backs rb+24 up over the call and the SVC handler adds the length back
    // on entry, so the re-driven call leaves the task after its SVC.  A task
    // that resumed AT the SVC issued it a second time and, having just taken
    // the bit, waited on itself for ever (SSP's #WDDG lock at 08B2).
    constexpr int taskA = 0x3000, rbA = 0x3100;   // waits for the bit, priority C4
    constexpr int taskB = 0x3400, rbB = 0x3500;   // holds it, priority 85
    constexpr int lock = 0x2000;
    const int readyHeader = GuestLowStorage::queueHeader(40);
    const int priorityHeader = GuestLowStorage::queueHeader(39);

    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    std::vector<uint8_t> memory(static_cast<std::size_t>(state.backingBytes()), 0);
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(memory, taskA, rbA, failure));
    auto taskBlock = [&](int tb, int rb, uint8_t priority) {
        state.writeHalf(tb, GuestLowStorage::kEyeTaskBlock);
        state.writeByte(tb + TaskBlock::kOffPriority, priority);
        state.writeAddr24(tb + TaskBlock::kOffRequestBlock, rb);
        state.writeHalf(rb, GuestLowStorage::kEyeRequestBlock);
        state.writeByte(rb + RequestBlock::kOffLengthUnits, 8);
    };
    taskBlock(taskA, rbA, 0xC4);
    taskBlock(taskB, rbB, 0x85);
    state.writeHalf(rbB + RequestBlock::kOffIar, 0x1200);
    // Both tasks are on the priority queue; A runs, B is ready behind it.
    state.writeAddr24(priorityHeader, taskA);
    state.writeAddr24(taskA + TaskBlock::kOffQueue39Link, taskB);
    state.writeAddr24(readyHeader, taskA);
    state.writeAddr24(taskA + TaskBlock::kOffQueue40Link, taskB);
    state.writeByte(lock, 0x02);   // B holds the bit

    // A's four-byte SVC 23 at 1050 asks to wait while the bit is on.
    state.msp.iar = 0x1054;
    state.msp.pactXr1 = 0x00;
    state.msp.xr1 = lock;
    SvcRequest testAndSet;
    testAndSet.r = 0x23;
    testAndSet.q = 0x01;
    testAndSet.inline1 = 0x02;
    REQUIRE(csp.svc(testAndSet));
    REQUIRE(csp.currentTaskBlock() == taskB);
    CHECK((state.readByte(taskA + TaskBlock::kOffState) & 0x80) != 0);

    // B releases the bit and posts the test-and-set failure condition.
    state.writeByte(lock, 0x00);
    SvcRequest post;
    post.r = 0x01;
    post.inline1 = 0x20;
    post.inline2 = 0x00;
    REQUIRE(csp.svc(post));

    REQUIRE(csp.currentTaskBlock() == taskA);
    CHECK(state.readByte(lock) == 0x02);
    CHECK(state.msp.iar == 0x1054);
    CHECK(state.readHalf(rbA + RequestBlock::kOffIar) == 0x1054);
    CHECK((state.readByte(taskA + TaskBlock::kOffState) & 0x80) == 0);
}

TEST_CASE("SVC 3F, SSP R2's spool-writer call, returns to the caller with nothing changed")
{
    // The R-byte table: 3F alone in the 37-3F gap is accepted; it has no
    // inline parameters, so `F4 40 3F` is followed directly by the next
    // instruction (SPWRT+09C8 on SSP R2).
    CHECK(SvcTable::isImplemented(0x3F));
    CHECK_FALSE(SvcTable::isRejected(0x3F));
    CHECK(SvcTable::inlineParameters(0x3F) == 0);
    CHECK(SvcTable::instructionLength(0x3F) == 3);
    for (int r = 0x37; r <= 0x3E; ++r) {
        CAPTURE(r);
        CHECK_FALSE(SvcTable::isImplemented(static_cast<uint8_t>(r)));
    }

    CspEmptyVolume volume;
    configuration::EmulatorConfig config;
    machine::MachineState state(128 * 1024);
    monitor::Tracer trace;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::DeviceSet devices(state, disk, trace);
    As36ControlStorageProcessor csp(state, config, devices, disk, trace);

    constexpr int task = 0x1000;
    constexpr int requestBlock = 0x1100;
    std::string failure;
    REQUIRE(csp.restoreCheckpointMemory(std::vector<uint8_t>(state.backingBytes()), task, requestBlock, failure));
    state.writeHalf(task, TaskBlock::kEyecatcher);
    state.writeAddr24(task + TaskBlock::kOffRequestBlock, requestBlock);
    csp.bringUpControlProcessor();

    // The registers SPWRT holds at the call: XR2 at its block (the SBF 80
    // just cleared +07), a pattern everywhere else.
    state.msp.iar = 0x19C8;
    state.msp.arr = 0x19C5;
    state.msp.xr1 = 0x2920;
    state.msp.xr2 = 0x29DF;
    for (int i = 4; i < 8; ++i) state.msp.wr[i] = static_cast<uint16_t>(0x1111 * i);
    state.msp.loadPsr(0x02);
    const machine::MspRegisters before = state.msp;
    // Everything outside the request block, which the call path uses as its
    // register save area and stamps with the request.
    auto outsideRequestBlock = [&] {
        std::vector<uint8_t> bytes;
        for (int a = 0; a < 0x4000; ++a)
            if (a < requestBlock || a >= requestBlock + 0x40) bytes.push_back(state.readByte(a));
        return bytes;
    };
    const std::vector<uint8_t> storageBefore = outsideRequestBlock();

    SvcRequest spoolWriter;
    spoolWriter.r = 0x3F;
    spoolWriter.q = 0x40;
    spoolWriter.dispatch = SvcTable::classify(0x3F);
    REQUIRE_MESSAGE(csp.svc(spoolWriter), csp.lastRefusal());
    CHECK(csp.lastRefusal().empty());
    CHECK(state.msp.iar == before.iar);
    CHECK(state.msp.arr == before.arr);
    CHECK(state.msp.xr1 == before.xr1);
    CHECK(state.msp.xr2 == before.xr2);
    CHECK(state.msp.psr() == before.psr());
    for (int i = 4; i < 8; ++i) CHECK(state.msp.wr[i] == before.wr[i]);
    CHECK(outsideRequestBlock() == storageBefore);

    // The rest of the gap is still refused before any handler runs.
    SvcRequest hole;
    hole.r = 0x3E;
    CHECK_FALSE(csp.svc(hole));
    CHECK(csp.lastRefusal().find("SVC 3E is not an implemented R-byte") != std::string::npos);
}

TEST_CASE("the System/36 unit's SVC table: privilege, validity, class and device event types")
{
    // The R bytes whose table flag word has 8000 (privileged).  1A and 22
    // sit inside the runs but are immediate calls open to any task.
    const std::vector<std::pair<int, int>> privilegedRanges = {
        {0x00, 0x03}, {0x05, 0x08}, {0x0B, 0x0B}, {0x0D, 0x11}, {0x13, 0x14}, {0x17, 0x19}, {0x1B, 0x1E},
        {0x20, 0x21}, {0x23, 0x26}, {0x2B, 0x36}, {0x40, 0x4C}, {0x51, 0x51}};
    auto inRanges = [&](int r) {
        for (const auto& range : privilegedRanges)
            if (r >= range.first && r <= range.second) return true;
        return false;
    };
    for (int r = 0; r <= 0xFF; ++r) {
        CAPTURE(r);
        const auto rb = static_cast<uint8_t>(r);
        // Only the slots that reach the test matter: the error-06 slots
        // refuse first.
        if (!SvcTable::isImplementedOnSystemUnit(rb)) continue;
        CHECK(SvcTable::isPrivilegedOnSystemUnit(rb) == inRanges(r));
    }
    // 09, 0A, 0C, 12, 1A, 22, 3F and the queued 50 and 52 are open to any task.
    for (const int r : {0x04, 0x09, 0x0A, 0x0C, 0x12, 0x1A, 0x22, 0x3F, 0x50, 0x52})
        CHECK_FALSE(SvcTable::isPrivilegedOnSystemUnit(static_cast<uint8_t>(r)));

    // 53 is invalid on the microcode; the Advanced/36 table is unchanged.
    CHECK_FALSE(SvcTable::isImplementedOnSystemUnit(0x53));
    CHECK(SvcTable::isImplemented(0x53));
    for (int r = 0; r <= 0xFF; ++r) {
        if (r == 0x53) continue;
        CAPTURE(r);
        CHECK(SvcTable::isImplementedOnSystemUnit(static_cast<uint8_t>(r)) == SvcTable::isImplemented(static_cast<uint8_t>(r)));
    }

    // Flag 2000: 09 is overlapped, 0F and 3F immediate.  The A/36 keeps its own.
    CHECK(SvcTable::classifyOnSystemUnit(0x09) == DispatchClass::Overlapped);
    CHECK(SvcTable::classifyOnSystemUnit(0x0F) == DispatchClass::Immediate);
    CHECK(SvcTable::classifyOnSystemUnit(0x3F) == DispatchClass::Immediate);
    for (const int r : {0x0A, 0x0C, 0x0D, 0x0E, 0x1A, 0x1B, 0x22})
        CHECK(SvcTable::classifyOnSystemUnit(static_cast<uint8_t>(r)) == DispatchClass::Immediate);
    for (int r = 0x40; r <= 0x52; ++r) CHECK(SvcTable::classifyOnSystemUnit(static_cast<uint8_t>(r)) == DispatchClass::Delayed);
    CHECK(SvcTable::classify(0x09) == DispatchClass::Immediate);
    CHECK(SvcTable::classify(0x0F) == DispatchClass::Overlapped);
    CHECK(SvcTable::classify(0x3F) == DispatchClass::Overlapped);

    // Device event types: the table byte as the type's high byte, or WR6
    // whenever Q bit 5 (04) is on.
    const std::vector<std::pair<uint8_t, uint16_t>> types = {{0x40, 0x8000}, {0x41, 0x4000}, {0x42, 0x2000},
                                                             {0x43, 0x1000}, {0x44, 0x0800}, {0x45, 0x0000},
                                                             {0x46, 0x0200}, {0x48, 0x0000}};
    for (const auto& entry : types) {
        const uint8_t r = entry.first;
        const uint16_t type = entry.second;
        CAPTURE(r);
        CHECK(SvcTable::deviceEventType(true, r, 0x00, 0xBEEF) == type);
        CHECK(SvcTable::deviceEventType(true, r, 0x04, 0xBEEF) == 0xBEEF);
    }
    // The Advanced/36's rule is as it was: 42/43/44 only, WR6 for 44 only.
    for (const auto& entry : types) {
        const uint8_t r = entry.first;
        CAPTURE(r);
        const uint16_t a36 = r == 0x42 ? 0x2000 : r == 0x43 ? 0x1000 : r == 0x44 ? 0x0800 : 0x0000;
        CHECK(SvcTable::deviceEventType(false, r, 0x00, 0xBEEF) == a36);
        CHECK(SvcTable::deviceEventType(false, r, 0x04, 0xBEEF) == (r == 0x44 ? 0xBEEF : a36));
    }
}

TEST_CASE("a System/36 unit refuses a privileged SVC from an unprivileged task with error 06; an Advanced/36 does not")
{
    const int tb = BareCsp::kTask;
    auto unprivileged = [](BareCsp& m) {
        m.state.msp.setPmr(static_cast<uint8_t>(m.state.msp.pmr() | machine::MspRegisters::kPmrNotPrivileged));
    };
    // SVC 2E, Time of Day: privileged on the microcode, harmless here.
    auto timeOfDay = [](BareCsp& m) {
        SvcRequest request;
        request.r = 0x2E;
        return m.csp.svc(request);
    };

    // System/36 unit (08BD is not 89), user task 0002: the task ends with
    // MIC 0006 before the handler runs.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        CHECK(m.csp.classify(0x09) == DispatchClass::Overlapped);
        CHECK_FALSE(m.csp.isImplemented(0x53));
        unprivileged(m);
        timeOfDay(m);
        CHECK((m.state.readByte(tb + TaskBlock::kOffStatus) & TaskBlock::kStatusAbnormalTermination) != 0);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0006);
    }
    // The same call from a privileged task is serviced.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        CHECK_MESSAGE(timeOfDay(m), m.csp.lastRefusal());
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0000);
    }
    // An unprivileged call that is not privileged in the table is serviced.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        unprivileged(m);
        SvcRequest sense;
        sense.r = 0x09;
        CHECK_MESSAGE(m.csp.svc(sense), m.csp.lastRefusal());
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0000);
    }
    // SVC 50 is open, but the transient executor answers an unprivileged
    // request for anything but transient 0A with error 37 (MIC 0055).
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        unprivileged(m);
        m.transient(0x37);
        CHECK((m.state.readByte(tb + TaskBlock::kOffStatus) & TaskBlock::kStatusAbnormalTermination) != 0);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0055);
    }
    // SVC 53 is refused before any handler.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}});
        SvcRequest r53;
        r53.r = 0x53;
        CHECK_FALSE(m.csp.svc(r53));
        CHECK(m.csp.lastRefusal().find("SVC 53 is not an implemented R-byte") != std::string::npos);
    }

    // Advanced/36 (08BD = 89): no privilege test, 53 and the classes as before.
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}, {0x08BD, 0x89}});
        CHECK(m.csp.classify(0x09) == DispatchClass::Immediate);
        CHECK(m.csp.classify(0x0F) == DispatchClass::Overlapped);
        CHECK(m.csp.isImplemented(0x53));
        unprivileged(m);
        CHECK_MESSAGE(timeOfDay(m), m.csp.lastRefusal());
        CHECK((m.state.readByte(tb + TaskBlock::kOffStatus) & TaskBlock::kStatusAbnormalTermination) == 0);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0000);
        // 53 reaches the dispatcher, which has no handler for it.
        SvcRequest r53;
        r53.r = 0x53;
        CHECK_FALSE(m.csp.svc(r53));
        CHECK_MESSAGE(m.csp.lastRefusal().find("SVC 53 (Overlapped) is not implemented") != std::string::npos, m.csp.lastRefusal());
    }
    {
        BareCsp m({{tb + TaskBlock::kOffTaskId + 1, 0x02}, {0x08BD, 0x89}});
        unprivileged(m);
        m.transient(0x37);
        CHECK((m.state.readByte(tb + TaskBlock::kOffStatus) & TaskBlock::kStatusAbnormalTermination) == 0);
        CHECK(m.state.readHalf(tb + TaskBlock::kOffMic) == 0x0000);
    }
}

TEST_CASE("task end purges the task's queued elements whose +28 bit 80 is set and keeps the others")
{
    // The timer end-of-task cleanup keeps only bit 80 of ace+28 and skips
    // the element when the bit is clear.  An element with the bit set is
    // dequeued and freed.
    BareCsp m;
    const int header = GuestLowStorage::queueHeader(30);
    const int other = 0x1400;
    m.state.writeHalf(other, 0xE3C2);
    auto element = [&m](int tb, uint8_t flags) {
        int ace = m.csp.heap().allocate(ActionControlElement::kSize);
        REQUIRE(ace != 0);
        m.state.writeHalf(ace, ActionControlElement::kEyecatcher);
        m.state.writeAddr24(ace + ActionControlElement::kOffTaskBlock, tb);
        m.state.writeByte(ace + ActionControlElement::kOffFlags, flags);
        return ace;
    };
    const int purged = element(BareCsp::kTask, 0x80);
    const int kept = element(BareCsp::kTask, 0x00);
    const int foreign = element(other, 0x80);
    m.state.writeAddr24(header, purged);
    m.state.writeAddr24(purged + ActionControlElement::kOffChainLink, kept);
    m.state.writeAddr24(kept + ActionControlElement::kOffChainLink, foreign);

    SvcRequest exit;
    exit.r = 0x11;
    m.csp.svc(exit);

    CHECK(m.state.readAddr24(header) == kept);
    CHECK(m.state.readAddr24(kept + ActionControlElement::kOffChainLink) == foreign);
    CHECK(m.state.readAddr24(foreign + ActionControlElement::kOffChainLink) == 0);
}

namespace {

// A task whose tb+40 bit 01 names a termination exit block at tb+61..63, the
// way #WPTS arms #WPAS: the block's +2 entry is a resident transfer to a
// one-instruction module at 0x2000, and +14 bit 80 arms it.
struct ExitCsp : BareCsp {
    static constexpr int kProgram = 0x1C00;   // a resident program block
    static constexpr int kModule = 0x2000;
    int block = 0;

    explicit ExitCsp(uint8_t exitFlags = TaskBlock::kExitBlockPresent, uint8_t status = 0x60)
    {
        block = csp.heap().allocate(TerminationExitBlock::kBytes);
        REQUIRE(block != 0);
        for (int i = 0; i < TerminationExitBlock::kBytes; i++) state.writeByte(block + i, 0);
        state.writeByte(kTask + TaskBlock::kOffExitFlags, exitFlags);
        state.writeByte(kTask + TaskBlock::kOffStatus, status);
        state.writeAddr24(kTask + TaskBlock::kOffExitBlock, block);

        state.writeHalf(kProgram, 0xD7C2);
        state.writeHalf(kProgram + ProgramBlock::kOffPageCount, 1);
        state.writeHalf(kProgram + ProgramBlock::kOffPagesReady, 1);
        state.writeAddr24(kProgram + ProgramBlock::kOffSector, kModule);   // resident: the module's address
        state.writeByte(kProgram + ProgramBlock::kOffAttribute, 0x10);
        state.writeByte(kProgram + ProgramBlock::kOffRequestBlockUnits, 1);

        // The block's transfer entry: resident program block, attribute 10.
        state.writeAddr24(block + TerminationExitBlock::kOffEntry, kProgram);
        state.writeByte(block + TerminationExitBlock::kOffEntry + 3, 1);
        state.writeByte(block + TerminationExitBlock::kOffEntry + 4, 0x10);
        state.writeHalf(block + TerminationExitBlock::kOffMic, 0x0123);

        // The terminating program's saved registers.
        state.writeHalf(kRequest, 0xD9C2);
        state.msp.iar = 0x1F45;
        state.msp.arr = 0x1234;
        state.msp.xr1 = 0x2AF0;
        state.msp.xr2 = 0x23B4;
    }

    void arm() { state.writeByte(block + TerminationExitBlock::kOffFlags, TerminationExitBlock::kArmed); }

    bool terminate()
    {
        SvcRequest end;
        end.r = 0x04;
        end.q = 0x01;
        end.inline1 = 0x04;   // identifier 4: terminate this task
        return csp.svc(end);
    }
};

}  // namespace

TEST_CASE("a terminated task's storage goes back to the system queue space")
{
    BareCsp m;
    GuestHeap& heap = m.csp.heap();
    const int before = heap.used();

    // The dying task: its block, a 32-byte return element it never posted
    // and a request block share one allocation; a second request block; an
    // element SSP built itself on the complete queue; an area assigned with
    // SVC 06 queued to the task block.
    constexpr int kUnits = 17;
    const int tb = heap.allocate(160 + 32 + kUnits * 16);
    const int root = tb + 192;
    const int top = heap.allocate(5 * 16);
    const int element = heap.allocate(32);
    const int area = heap.allocate(512);
    for (const int at : {tb, top, element, area}) REQUIRE(at != 0);
    m.state.writeHalf(tb, 0xE3C2);
    m.state.writeByte(tb + TaskBlock::kOffStatus, 0x60);
    m.state.writeAddr24(tb + TaskBlock::kOffRequestBlock, top);
    m.state.writeAddr24(tb + TaskBlock::kOffReturnAce, tb + 160);
    m.csp.aces().adopt(tb + 160);
    m.state.writeAddr24(tb + TaskBlock::kOffCompleteQueue, element);
    m.state.writeAddr24(tb + TaskBlock::kOffMeasurementBlock, area + 512 - 3);
    m.state.writeHalf(area + 512 - 2, 512);
    m.state.writeHalf(top, 0xD9C2);
    m.state.writeByte(top + RequestBlock::kOffLengthUnits, 5);
    m.state.writeAddr24(top + RequestBlock::kOffPrevious, root);
    m.state.writeHalf(root, 0xD9C2);
    m.state.writeByte(root + RequestBlock::kOffLengthUnits, kUnits);

    // Another task is ready to run.
    m.state.writeHalf(BareCsp::kRequest, 0xD9C2);
    m.state.writeAddr24(GuestLowStorage::queueHeader(40), BareCsp::kTask);
    m.state.writeAddr24(GuestLowStorage::queueHeader(39), BareCsp::kTask);
    std::vector<uint8_t> memory(m.state.raw(), m.state.raw() + m.state.backingBytes());
    std::string failure;
    REQUIRE(m.csp.restoreCheckpointMemory(memory, tb, top, failure));

    REQUIRE(m.csp.raiseStorageProtection(0x1234, false, processors::StorageExceptionCause::ProtectedPage));
    REQUIRE(m.csp.currentTaskBlock() == BareCsp::kTask);
    SvcRequest assign;
    assign.r = 0x06;
    m.state.msp.xr1 = 16;
    REQUIRE(m.csp.svc(assign));
    CHECK(heap.used() == before + 16);   // only the new area
    CHECK_FALSE(TaskBlock::isTaskBlock(m.state, tb));
    CHECK(heap.invariantFailures().empty());
}

TEST_CASE("SVC 33 frees the element of a run it takes whole")
{
    BareCsp m({}, storage::VolumeMode::ReadWrite);
    constexpr int kHeader = 0x1800;
    m.state.writeHalf(kHeader, TaskWorkAreaQueue::kEyecatcher);
    m.state.writeAddr24(kHeader + TaskWorkAreaQueue::kOffBaseSector, 1);
    m.state.writeHalf(kHeader + TaskWorkAreaQueue::kOffSectors, 64);
    m.state.writeAddr24(GuestLowStorage::queueHeader(TaskWorkAreaQueue::kAnchorHeader), kHeader);
    GuestHeap& heap = m.csp.heap();
    const int element = heap.allocate(TaskWorkAreaElement::kBytes);
    REQUIRE(element != 0);
    for (int i = 0; i < TaskWorkAreaElement::kBytes; i++) m.state.writeByte(element + i, 0);
    m.state.writeHalf(element + TaskWorkAreaElement::kOffDisplacement, 8);
    m.state.writeHalf(element + TaskWorkAreaElement::kOffSectors, 18);
    m.state.writeAddr24(kHeader + TaskWorkAreaQueue::kOffFreeChain, element);
    const int used = heap.used();

    SvcRequest twal;
    twal.r = 0x33;
    m.state.msp.wr[6] = 10;
    REQUIRE(m.csp.svc(twal));   // the last 10 of 18: the element stays
    CHECK(m.state.msp.xr2 == 16);
    CHECK(heap.used() == used);
    m.state.msp.wr[6] = 8;
    REQUIRE(m.csp.svc(twal));
    CHECK(m.state.msp.xr2 == 8);
    CHECK(m.state.readAddr24(kHeader + TaskWorkAreaQueue::kOffFreeChain) == 0);
    CHECK(heap.used() == used - 16);
}

TEST_CASE("an element taken off a complete queue is freed whoever built it")
{
    BareCsp m;
    GuestHeap& heap = m.csp.heap();
    const int before = heap.used();
    const int guest = heap.allocate(32);   // SVC 06, then SVC 0E onto the queue
    const int own = m.csp.aces().allocate();
    REQUIRE(guest != 0);
    REQUIRE(own != 0);
    for (const int element : {own, guest}) {
        m.state.writeAddr24(BareCsp::kTask + TaskBlock::kOffCompleteQueue, element);
        m.state.writeAddr24(element + ActionControlElement::kOffXr1Copy, 0x4321);
        m.state.msp.xr1 = 0x4321;
        SvcRequest wait;
        wait.r = 0x02;
        wait.q = 0x01;
        REQUIRE(m.csp.svc(wait));
        CHECK(m.state.readAddr24(BareCsp::kTask + TaskBlock::kOffCompleteQueue) == 0);
    }
    CHECK(heap.used() == before);
    m.csp.aces().discard(guest);   // free already: nothing happens
    CHECK(heap.used() == before);
    CHECK(heap.invariantFailures().empty());
}

TEST_CASE("task termination transfers to an armed termination exit instead of ending the task")
{
    ExitCsp m;
    m.arm();
    REQUIRE(m.terminate());

    // The exit program runs in the same task, in a frame above the
    // terminating one, entered at its load address.
    const int rb = m.state.readAddr24(BareCsp::kTask + TaskBlock::kOffRequestBlock);
    REQUIRE(rb != BareCsp::kRequest);
    CHECK(m.state.readAddr24(rb + RequestBlock::kOffPrevious) == BareCsp::kRequest);
    CHECK(m.state.readHalf(rb + RequestBlock::kOffIar) == ExitCsp::kModule);
    CHECK(m.state.readAddr24(rb + RequestBlock::kOffProgramBlock) == ExitCsp::kProgram);

    // XR1 addresses the exit block and XR2 the task block.
    CHECK(m.state.readHalf(rb + RequestBlock::kOffXr1Low) == m.block);
    CHECK(m.state.readHalf(rb + RequestBlock::kOffXr2Low) == BareCsp::kTask);

    // The block records the interrupted registers and that its exit runs;
    // termination is no longer active, and nothing has been released.
    const int b = m.block;
    CHECK(m.state.readByte(b + TerminationExitBlock::kOffFlags) == (TerminationExitBlock::kArmed | TerminationExitBlock::kActive));
    CHECK(m.state.readHalf(b + TerminationExitBlock::kOffIar + 1) == 0x1F45);
    CHECK(m.state.readHalf(b + TerminationExitBlock::kOffArr) == 0x1234);
    CHECK(m.state.readHalf(b + TerminationExitBlock::kOffXr1 + 1) == 0x2AF0);
    CHECK(m.state.readHalf(b + TerminationExitBlock::kOffXr2 + 1) == 0x23B4);
    CHECK(m.state.readByte(b + TerminationExitBlock::kOffPsr) == 0x04);
    CHECK(m.state.readByte(b + TerminationExitBlock::kOffExitFlags) == TaskBlock::kExitBlockPresent);
    CHECK((m.state.readByte(BareCsp::kTask + TaskBlock::kOffTerminationState) & TaskBlock::kTerminationActive) == 0);
    CHECK(m.state.readByte(BareCsp::kTask + TaskBlock::kOffExitFlags) == TaskBlock::kExitBlockPresent);
    CHECK(m.state.readAddr24(BareCsp::kTask + TaskBlock::kOffExitBlock) == b);
}

TEST_CASE("a disarmed termination exit block is given back and its MIC moves to the task block")
{
    // The exit program has cleared +14 bit 80, as #WPAS does on entry, and
    // ends the task again: the block is freed and the task ends normally.
    ExitCsp m;
    m.state.writeByte(m.block + TerminationExitBlock::kOffFlags, TerminationExitBlock::kActive);
    const int used = m.csp.heap().used();
    m.terminate();   // the minimal fixture has no transfer table for slot 4

    CHECK(m.state.readByte(BareCsp::kTask + TaskBlock::kOffExitFlags) == 0x00);
    CHECK(m.state.readHalf(BareCsp::kTask + TaskBlock::kOffMic) == 0x0123);
    CHECK(m.state.readAddr24(BareCsp::kTask + TaskBlock::kOffRequestBlock) == BareCsp::kRequest);
    // The free gives the block's storage back.
    CHECK(m.csp.heap().used() == used - GuestHeap::roundedSize(TerminationExitBlock::kBytes));
}

TEST_CASE("a termination exit limited to abnormal termination is not taken when the task ends normally")
{
    ExitCsp normal(TaskBlock::kExitBlockPresent | TaskBlock::kExitOnlyOnAbnormal);
    normal.arm();
    normal.terminate();
    CHECK(normal.state.readAddr24(BareCsp::kTask + TaskBlock::kOffRequestBlock) == BareCsp::kRequest);
    CHECK(normal.state.readByte(BareCsp::kTask + TaskBlock::kOffExitFlags) == TaskBlock::kExitOnlyOnAbnormal);

    ExitCsp abnormal(TaskBlock::kExitBlockPresent | TaskBlock::kExitOnlyOnAbnormal,
                     0x60 | TaskBlock::kStatusAbnormalTermination);
    abnormal.arm();
    REQUIRE(abnormal.terminate());
    CHECK(abnormal.state.readAddr24(BareCsp::kTask + TaskBlock::kOffRequestBlock) != BareCsp::kRequest);
    // The block's copy of tb+40 records the abnormal end.
    CHECK(abnormal.state.readByte(abnormal.block + TerminationExitBlock::kOffExitFlags) ==
          (TaskBlock::kExitBlockPresent | TaskBlock::kExitOnlyOnAbnormal | 0x10));
}

TEST_CASE("a task that ends again inside its running termination exit is refused, not looped")
{
    ExitCsp m;
    m.state.writeByte(m.block + TerminationExitBlock::kOffFlags, TerminationExitBlock::kArmed | TerminationExitBlock::kActive);
    CHECK_FALSE(m.terminate());
    CHECK(m.csp.lastRefusal().find("code 235") != std::string::npos);
    CHECK(m.state.readByte(m.block + TerminationExitBlock::kOffFlags) == 0x00);
}

namespace {

// A BareCsp with its machine clock held at `now` nanoseconds and the timer
// request block at 0x2000 + `slot` x 0x20.
struct TimerCsp : BareCsp {
    long long now = 1000000000LL;   // machine time starts at zero here
    explicit TimerCsp(const std::vector<std::pair<int, uint8_t>>& bytes = {}) : BareCsp(bytes)
    {
        state.clock = machine::GuestClock([this] { return now; }, [] { return 0LL; });
        state.msp.pactXr2 = 0x00;
    }
    static int trb(int slot) { return 0x2000 + slot * 0x20; }
    // A TRB with a binary fullword at +4..+7.
    int request(int slot, uint8_t control, uint8_t key, uint32_t value = 0)
    {
        const int at = trb(slot);
        for (int i = 0; i < 14; i++) state.writeByte(at + i, 0);
        state.writeByte(at, control);
        state.writeByte(at + 1, key);
        state.writeHalf(at + 4, static_cast<uint16_t>(value >> 16));
        state.writeHalf(at + 6, static_cast<uint16_t>(value));
        state.msp.xr2 = static_cast<uint16_t>(at);
        return at;
    }
    bool timer(int slot, uint8_t control, uint8_t key, uint32_t value, uint8_t operation)
    {
        request(slot, control, key, value);
        return transient(0x0A, operation);
    }
    void advance(long long units) { now += units * 8192000LL; }
    int expire()
    {
        int expired = 0;
        csp.serviceDueNativeTimers(expired);
        return expired;
    }
    std::vector<uint8_t> bytes(int at, int count)
    {
        std::vector<uint8_t> out;
        for (int i = 0; i < count; i++) out.push_back(state.readByte(at + i));
        return out;
    }
    uint32_t fullword(int at) { return (static_cast<uint32_t>(state.readHalf(at)) << 16) | state.readHalf(at + 2); }
    std::vector<int> queue54()
    {
        std::vector<int> out;
        for (int e = state.readAddr24(GuestLowStorage::queueHeader(54)); e != 0 && out.size() < 16; e = state.readAddr24(e + 9))
            out.push_back(e);
        return out;
    }
};

}  // namespace

TEST_CASE("a guest timer is a 'TQ' entry on system queue 54 in due order, and a posting one's element names it")
{
    TimerCsp m;
    const int queue29 = GuestLowStorage::queueHeader(29);
    REQUIRE(m.timer(0, 0x12, 0x01, 0x100, 0x20));   // control 10, 256 units
    REQUIRE(m.timer(1, 0x82, 0x02, 0x10, 0x20));    // control 80, 16 units
    REQUIRE(m.timer(2, 0x12, 0x03, 0x100, 0x20));   // due with key 01: after it

    const std::vector<int> chain = m.queue54();
    REQUIRE(chain.size() == 3);
    const int posting = chain[0], first = chain[1], third = chain[2];
    CHECK(m.state.readByte(first + 4) == 0x01);
    CHECK(m.state.readByte(third + 4) == 0x03);

    // +0 'TQ', +2 the control byte, +3 bit 80 (queued) with subtype 0, +4
    // the key, +5..7 the task block, +12..15 the due time in timer units.
    CHECK(m.bytes(first, 8) == std::vector<uint8_t>{0xE3, 0xD8, 0x12, 0x80, 0x01, 0x00, 0x10, 0x00});
    CHECK(m.fullword(first + 12) == 0x100u);
    CHECK(m.fullword(third + 12) == 0x100u);
    CHECK(m.fullword(posting + 12) == 0x10u);

    // The posting entry names its element, which names the entry back as
    // its event control mask and waits on queue 29.
    const int ace = m.state.readAddr24(posting + 5);
    CHECK(m.state.readAddr24(queue29) == ace);
    CHECK(m.state.readAddr24(ace + ActionControlElement::kOffXr1) == posting);
    CHECK(m.state.readByte(ace + ActionControlElement::kOffFlags) == 0xC8);
    CHECK(m.state.readAddr24(ace + ActionControlElement::kOffTaskBlock) == BareCsp::kTask);

    // The timer interrupt takes the head only once it is due: the entry is unlinked
    // and the element completes to the task.
    m.advance(15);
    CHECK(m.expire() == 0);
    m.advance(1);
    CHECK(m.expire() == 1);
    CHECK(m.queue54() == std::vector<int>{first, third});
    CHECK(m.state.readAddr24(queue29) == 0);
    CHECK(m.state.readAddr24(BareCsp::kTask + TaskBlock::kOffCompleteQueue) == ace);

    // A posting timer from an unprivileged request is error stop 25.
    m.state.msp.setPmr(static_cast<uint8_t>(m.state.msp.pmr() | machine::MspRegisters::kPmrNotPrivileged));
    CHECK_FALSE(m.timer(3, 0x82, 0x04, 0x10, 0x20));
    CHECK(m.csp.lastRefusal().find("error stop 25") != std::string::npos);
}

TEST_CASE("transient 0A writes the pre-dispatch date at TRB+8..+13 for every operation")
{
    TimerCsp m;
    const auto today = m.state.clock.timeOfDay();
    const std::vector<uint8_t> date = {
        static_cast<uint8_t>(0xF0 + today.month / 10), static_cast<uint8_t>(0xF0 + today.month % 10),
        static_cast<uint8_t>(0xF0 + today.day / 10),   static_cast<uint8_t>(0xF0 + today.day % 10),
        static_cast<uint8_t>(0xF0 + (today.year % 100) / 10), static_cast<uint8_t>(0xF0 + today.year % 10)};
    struct Case {
        uint8_t operation, control;
        bool accepted;
    };
    int slot = 0;
    for (const Case& c : {Case{0x20, 0x12, true}, Case{0x30, 0x02, true}, Case{0x38, 0x02, true}, Case{0x50, 0x02, true},
                          Case{0x60, 0x02, false}}) {
        CAPTURE(c.operation);
        const int at = m.request(slot++, c.control, 0x21, 5);
        CHECK(m.transient(0x0A, c.operation) == c.accepted);
        CHECK(m.bytes(at + 8, 6) == date);
    }
    CHECK(m.csp.lastRefusal().find("operation 60 (inline 60) is error stop 24") != std::string::npos);
}

TEST_CASE("transient 0A operation 30 reports the remaining interval in each representation and leaves the timer armed")
{
    TimerCsp m;
    REQUIRE(m.timer(0, 0x12, 0x05, 1000, 0x20));
    m.advance(200);

    // 800 units remain: 6 whole seconds (6.5536).
    int at = m.request(1, 0x02, 0x05);
    REQUIRE(m.transient(0x0A, 0x30));
    CHECK(m.bytes(at + 2, 6) == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x00, 0x03, 0x20});
    at = m.request(2, 0x04, 0x05);
    REQUIRE(m.transient(0x0A, 0x30));
    CHECK(m.bytes(at + 2, 6) == std::vector<uint8_t>{0x00, 0x00, 0x00, 0x00, 0x00, 0x06});
    for (uint8_t representation : {uint8_t{0x08}, uint8_t{0x01}}) {
        at = m.request(3, representation, 0x05);
        REQUIRE(m.transient(0x0A, 0x30));
        CHECK(m.bytes(at + 2, 6) == std::vector<uint8_t>{0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF6});
    }
    CHECK(m.queue54().size() == 1);

    // No entry for the key: zero, in the TRB's representation.
    at = m.request(4, 0x02, 0x06, 0xFFFFFFFFu);
    REQUIRE(m.transient(0x0A, 0x30));
    CHECK(m.bytes(at + 2, 6) == std::vector<uint8_t>(6, 0x00));

    // 38 cancels: the remaining interval, then the entry is gone.
    at = m.request(5, 0x02, 0x05);
    REQUIRE(m.transient(0x0A, 0x38));
    CHECK(m.fullword(at + 4) == 800u);
    CHECK(m.queue54().empty());

    // Operation 50 formats the units at +4..+7: 15625 units are 128 s.
    at = m.request(6, 0x08, 0x00, 15625);
    REQUIRE(m.transient(0x0A, 0x50));
    CHECK(m.bytes(at + 2, 6) == std::vector<uint8_t>{0xF0, 0xF0, 0xF0, 0xF2, 0xF0, 0xF8});
}

TEST_CASE("transient 0A operation 34 marks the entry for a 04 post and waits the caller until the expiry")
{
    TimerCsp m;
    const int stat2 = BareCsp::kTask + TaskBlock::kOffStat2;
    REQUIRE(m.timer(0, 0x12, 0x07, 100, 0x20));
    const int entry = m.queue54().at(0);
    CHECK((m.state.readByte(stat2) & 0x04) == 0);

    const int at = m.request(1, 0x08, 0x07, 0x01020304);
    REQUIRE(m.transient(0x0A, 0x34));
    CHECK(m.state.readByte(entry + 2) == 0x52);
    CHECK((m.state.readByte(stat2) & 0x04) != 0);
    // 34 writes no result.
    CHECK(m.fullword(at + 4) == 0x01020304u);

    m.advance(99);
    CHECK(m.expire() == 0);
    m.advance(1);
    CHECK(m.expire() == 1);
    CHECK((m.state.readByte(stat2) & 0x04) == 0);
    CHECK(m.queue54().empty());
}

TEST_CASE("the timer search discards a timer completion already on the task's complete queue")
{
    TimerCsp m;
    const int complete = BareCsp::kTask + TaskBlock::kOffCompleteQueue;
    REQUIRE(m.timer(0, 0x82, 0x09, 1, 0x20));
    m.advance(1);
    REQUIRE(m.expire() == 1);
    const int ace = m.state.readAddr24(complete);
    REQUIRE(ace != 0);
    CHECK(m.state.readHalf(ace + ActionControlElement::kOffEventType) == 0x0100);

    // Another key leaves it alone.
    int at = m.request(1, 0x02, 0x0A, 0xFFFFFFFFu);
    REQUIRE(m.transient(0x0A, 0x30));
    CHECK(m.state.readAddr24(complete) == ace);

    // The same key finds no entry, so the timer search discards the completion and
    // the inquiry answers zero.
    at = m.request(2, 0x02, 0x09, 0xFFFFFFFFu);
    REQUIRE(m.transient(0x0A, 0x30));
    CHECK(m.state.readAddr24(complete) == 0);
    CHECK(m.fullword(at + 4) == 0u);
}

TEST_CASE("task end takes the task's timer entries off queue 54, its own and those behind its posting elements")
{
    constexpr int other = 0x1400;
    TimerCsp m({{other, 0xE3}, {other + 1, 0xC2}});
    const int queue29 = GuestLowStorage::queueHeader(29);
    REQUIRE(m.timer(0, 0x12, 0x01, 500, 0x20));   // timer dequeue: entry+5..7 is the task
    REQUIRE(m.timer(1, 0x82, 0x02, 400, 0x20));   // end-of-task cleanup: through the element's ECM
    // A posting timer that belongs to another task (Q bit 10, XR1) stays.
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = other;
    m.request(2, 0x82, 0x03, 300);
    SvcRequest r;
    r.r = 0x50;
    r.q = 0x10;
    r.inline1 = 0x0A;
    r.inline2 = 0x20;
    REQUIRE(m.csp.svc(r));
    REQUIRE(m.queue54().size() == 3);
    const int survivor = m.queue54().at(0);
    const int survivorAce = m.state.readAddr24(survivor + 5);

    SvcRequest exit;
    exit.r = 0x11;
    m.csp.svc(exit);

    CHECK(m.queue54() == std::vector<int>{survivor});
    CHECK(m.state.readAddr24(queue29) == survivorAce);
    CHECK(m.state.readAddr24(survivorAce + ActionControlElement::kOffChainLink) == 0);
    auto timers = m.csp.nativeTimerState();
    REQUIRE(timers.size() == 1);
    CHECK(timers[0].taskBlock == other);
}

// The element release frees only elements that are all
// assigned; otherwise it restores what it turned off and raises an error,
// so nothing changes.
TEST_CASE("work space: a free must name assigned elements inside the space")
{
    WorkSpaceHeap heap(machine::MachineState::kPageBytes);
    REQUIRE(heap.allocate(0x100) == 0);
    REQUIRE(heap.allocate(0x100) == 0x100);
    CHECK(heap.available() == 0x600);
    CHECK_FALSE(heap.free(0x200, 0x40));         // already free
    CHECK_FALSE(heap.free(0x180, 0x100));        // runs into free space
    CHECK_FALSE(heap.free(0x7C0, 0x80));         // runs past the end
    CHECK_FALSE(heap.free(-0x40, 0x40));
    CHECK(heap.available() == 0x600);
    CHECK(heap.free(0x40, 0x40));                // part of an assigned area
    CHECK_FALSE(heap.free(0x40, 0x40));          // twice
    CHECK(heap.free(0x0, 0x40));
    CHECK(heap.free(0x80, 0x180));
    CHECK(heap.available() == machine::MachineState::kPageBytes);
    CHECK(heap.allocate(machine::MachineState::kPageBytes) == 0);
}

// The display manager assigns an output area with SVC 2C, records it in
// the unit block (+0x43, length +0x46) and never frees it; the controller's
// output start gives it back through the system-queue-space free when the output starts.  Before
// that path existed every display output leaked its area until SVC 2C
// answered Low.
TEST_CASE("SVC 2C areas named by a display unit block are freed when the output starts")
{
    BareCsp m;
    host::WorkstationBackend terminal{"127.0.0.1", 0, "test station", &m.trace, [] {}};
    configuration::StationConfig stationConfig;
    stationConfig.address = 1;
    devices::VirtualWorkstation station{stationConfig, terminal, m.trace};
    terminal.attachConsole();
    m.devices.addStation(station);

    constexpr int storageBlock = 0x6800;
    constexpr int tub = 0x7000;
    constexpr int data = 0x7400;
    constexpr int outputBlock = 0x7C00;
    m.state.writeHalf(storageBlock + StorageBlock::kOffEyecatcher, GuestLowStorage::kEyeSystemBlock);
    m.state.writeHalf(storageBlock + StorageBlock::kOffSizePages, 1);
    m.state.writeAddr24(GuestLowStorage::kWorkStationWorkSpacePointer, storageBlock);

    auto assign = [&](int length) {
        m.state.msp.pactXr1 = 0x00;
        m.state.msp.xr1 = static_cast<uint16_t>(storageBlock);
        m.state.msp.wr[6] = static_cast<uint16_t>(length);
        SvcRequest r;
        r.r = 0x2C;
        REQUIRE(m.csp.svc(r));
        REQUIRE(m.state.msp.psr() == 0x01);
        return (m.state.msp.pactXr1 << 16) | m.state.msp.xr1;
    };
    auto output = [&](int area, int length) {
        m.state.writeHalf(tub, devices::WorkStationIob::kUnitBlockEyecatcher);
        m.state.writeByte(tub + 6, 0x04);
        m.state.writeByte(tub + devices::WorkStationIob::kOffClass, devices::WorkStationIob::kClassWorkStation);
        m.state.writeByte(tub + devices::WorkStationIob::kOffCommand, devices::WorkStationIob::kCmdPut);
        m.state.writeByte(tub + devices::WorkStationIob::kOffUnitAddress, 0x01);
        m.state.writeAddr24(tub + devices::WorkStationIob::kOffDataBuffer, data);
        m.state.writeHalf(tub + devices::WorkStationIob::kOffLength, 4);
        m.state.writeAddr24(tub + 0x43, area);
        m.state.writeHalf(tub + 0x46, static_cast<uint16_t>(length));
        m.state.writeByte(data + 0, 0x04);
        m.state.writeByte(data + 1, 0x11);
        m.state.writeByte(data + 2, 0x00);
        m.state.writeByte(data + 3, 0x00);
        RequestBlock::writeXr1(m.state, outputBlock, tub);
        SvcRequest r;
        r.r = 0x43;
        r.requestBlock = outputBlock;
        REQUIRE(m.devices.deviceSvc(r));
        CHECK(m.state.readHalf(tub + 0x46) == 0);
    };

    // Far more outputs than the space holds areas: each one is returned, so
    // the next assign finds the same first-fit place.
    for (int i = 0; i < 40; ++i) {
        CAPTURE(i);
        int area = assign(512);
        CHECK(area == 0x800000);
        output(area, 512);
    }
    // An area the unit block names twice is not freed twice: the space
    // offers it once, then continues past the area still assigned.
    int area = assign(512);
    CHECK(assign(512) == 0x800200);
    output(area, 512);
    output(area, 512);
    CHECK(assign(512) == 0x800000);
    CHECK(assign(512) == 0x800400);
}

// The translation heap's assign does not bound an assign by sb+16: it grows
// the space by moving it, which needs the block's swap area.  A block
// without one cannot grow, so the assign is Low, and sb+8 is left alone:
// bit 0 means "whole space assigned", not
// failure.
TEST_CASE("SVC 2C longer than a storage block without a swap area is Low and leaves sb+8 alone")
{
    BareCsp m;
    constexpr int storageBlock = 0x6800;
    m.state.writeHalf(storageBlock + StorageBlock::kOffEyecatcher, GuestLowStorage::kEyeSystemBlock);
    m.state.writeByte(storageBlock + StorageBlock::kOffType, 0xFF);
    m.state.writeHalf(storageBlock + StorageBlock::kOffSizePages, 1);
    m.state.msp.pactXr1 = 0x00;
    m.state.msp.xr1 = static_cast<uint16_t>(storageBlock);
    m.state.msp.wr[6] = 4096;
    SvcRequest r;
    r.r = 0x2C;
    REQUIRE(m.csp.svc(r));
    CHECK(m.state.msp.psr() == 0x02);
    CHECK(m.state.readByte(storageBlock + StorageBlock::kOffFlags) == 0x00);
    CHECK(m.state.msp.xr1 == storageBlock);
    CHECK(m.state.readHalf(storageBlock + StorageBlock::kOffSizePages) == 1);
}
