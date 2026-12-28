// The machine's media layer: the drives and host attachments a device layer
// borrows.  These pin down what the split promises: the native CSP's devices
// see the same drives the machine holds, a change made at the drive reaches
// the device's latches exactly as the device's own insert and eject did, and
// the drives outlive the device layer over them.
#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Devices/DeviceSet.h"
#include "Devices/MediaSet.h"
#include "Devices/VirtualDiskette.h"
#include "Devices/VirtualTape.h"
#include "Host/StationBackend.h"
#include "Storage/BlankMedia.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "Storage/SimhTapeBackend.h"
#include "TempPath.h"

using namespace sim36;

namespace {

// A scratch file removed afterwards; the name is unique per object.
struct ScratchFile
{
    std::filesystem::path path;

    explicit ScratchFile(const std::string& suffix)
    {
        path = std::filesystem::temp_directory_path() /
               ("sim36-media-set-" + sim36::test::processTag() + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + suffix);
        std::filesystem::remove(path);
    }
    ScratchFile(const ScratchFile&) = delete;
    ScratchFile& operator=(const ScratchFile&) = delete;
    ~ScratchFile()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

struct EmptyVolume : ScratchFile
{
    EmptyVolume() : ScratchFile(".img")
    {
        std::vector<uint8_t> bytes(32 * storage::DiskBackend::kSectorBytes, 0);
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
};

struct BlankDiskette : ScratchFile
{
    BlankDiskette() : ScratchFile(".dsk")
    {
        storage::BlankMedia::writeDiskette(path.string(), storage::BlankMedia::DisketteFormat{}, false);
    }

    std::unique_ptr<storage::DisketteBackend> open() const
    {
        std::string why;
        auto medium = storage::DisketteBackend::open(path.string(), false, why);
        REQUIRE_MESSAGE(medium != nullptr, why);
        return medium;
    }
};

}  // namespace

TEST_CASE("media set: the device set borrows the machine's drives")
{
    EmptyVolume volume;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::MediaSet media(disk);
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    devices::DeviceSet devices(state, media, trace);

    CHECK(&devices.media() == &media);
    CHECK(&media.disk() == &disk);
    CHECK(&devices.diskette.drive() == &media.diskette);
    CHECK(&devices.tape.drive() == &media.tape);

    // A diskette put in through the machine's drive is the device's medium.
    BlankDiskette first;
    media.diskette.insert(first.open());
    CHECK(devices.diskette.hasMedium());
    CHECK(devices.diskette.medium() == media.diskette.medium());
}

TEST_CASE("media set: a change at the drive reaches the diskette's ready latch")
{
    EmptyVolume volume;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::MediaSet media(disk);
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    devices::DeviceSet devices(state, media, trace);
    devices.diskette.setChangeDetection(devices::VirtualDiskette::ChangeDetection::ReadyLatch);

    BlankDiskette first, second;
    // The power-on load into an empty drive is not a change.
    media.diskette.insert(first.open());
    CHECK_FALSE(devices.diskette.notReadyLatched());
    // Swapping media under the running machine is.
    media.diskette.insert(second.open());
    CHECK(devices.diskette.notReadyLatched());

    // The device's own insert and eject are the drive's.
    devices::DeviceSet fresh(state, disk, trace);
    fresh.diskette.setChangeDetection(devices::VirtualDiskette::ChangeDetection::ReadyLatch);
    fresh.diskette.insert(first.open());
    CHECK_FALSE(fresh.diskette.notReadyLatched());
    CHECK(fresh.diskette.eject());
    CHECK_FALSE(fresh.diskette.drive().hasMedium());
    CHECK(fresh.diskette.notReadyLatched());
    CHECK_FALSE(fresh.diskette.eject());
}

TEST_CASE("media set: the drives outlive the device layer over them")
{
    EmptyVolume volume;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::MediaSet media(disk);
    machine::MachineState state(64 * 1024);
    monitor::Tracer trace;
    BlankDiskette diskette;
    {
        devices::VirtualDiskette device(state, media.diskette, trace);
        devices::VirtualTape tape(state, media.tape, trace);
        device.insert(diskette.open());
    }
    // No device is listening any more; the medium stays in the drive and
    // the drive still works.
    CHECK(media.diskette.hasMedium());
    CHECK(media.diskette.eject());
    CHECK_FALSE(media.tape.unload());
}

TEST_CASE("media set: the tape drive loads, unloads and tells its listener")
{
    EmptyVolume volume;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::MediaSet media(disk);
    int changes = 0;
    media.tape.setChangeListener([&changes] { changes++; });

    ScratchFile file(".tap");
    std::string reason;
    auto cartridge = storage::SimhTapeBackend::open(file.path.string(), false, reason, true);
    REQUIRE_MESSAGE(cartridge != nullptr, reason);
    storage::ITapeBackend* raw = cartridge.get();

    CHECK_FALSE(media.tape.hasCartridge());
    media.tape.load(std::move(cartridge));
    CHECK(changes == 1);
    CHECK(media.tape.medium() == raw);
    CHECK(media.tape.hasCartridge());

    // A cartridge a command spun down is still in the drive, not ready.
    raw->unload();
    CHECK(media.tape.medium() == raw);
    CHECK_FALSE(media.tape.hasCartridge());
    raw->load();

    CHECK(media.tape.unload());
    CHECK(changes == 2);
    CHECK(media.tape.medium() == nullptr);
    CHECK_FALSE(media.tape.unload());
    CHECK(changes == 2);
}

TEST_CASE("media set: station host backends are found by station address")
{
    EmptyVolume volume;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::MediaSet media(disk);
    monitor::Tracer trace;

    host::WorkstationBackend display("127.0.0.1", 0, "test station", &trace, [] {});
    host::PrinterBackend printer("127.0.0.1", 0, "test printer", &trace, [] {});
    configuration::StationConfig displayConfig;
    displayConfig.port = 0;
    displayConfig.address = 1;
    configuration::StationConfig printerConfig;
    printerConfig.port = 1;
    printerConfig.address = 2;
    media.attachDisplay(displayConfig, display);
    media.attachPrinter(printerConfig, printer);

    REQUIRE(media.stations().size() == 2);
    const auto* d = media.findStation(0, 1);
    REQUIRE(d != nullptr);
    CHECK(d->display == &display);
    CHECK(d->printer == nullptr);
    const auto* p = media.findStation(1, 2);
    REQUIRE(p != nullptr);
    CHECK(p->printer == &printer);
    CHECK(p->display == nullptr);
    CHECK(media.findStation(0, 2) == nullptr);
}

TEST_CASE("media set: an owned volume is the one the set's disk names")
{
    EmptyVolume volume;
    auto owned = std::make_unique<storage::DiskBackend>(volume.path.string(), storage::VolumeMode::ReadOnly);
    storage::DiskBackend* raw = owned.get();
    devices::MediaSet media(std::move(owned));
    CHECK(&media.disk() == raw);
    CHECK(media.disk().sectorCount() == 32);
}

TEST_CASE("media set: releasing the station backends leaves no attachment behind")
{
    EmptyVolume volume;
    storage::DiskBackend disk(volume.path.string(), storage::VolumeMode::ReadOnly);
    devices::MediaSet media(disk);
    monitor::Tracer trace;

    // One borrowed backend and two owned ones.
    host::WorkstationBackend borrowed("127.0.0.1", 0, "borrowed station", &trace, [] {});
    configuration::StationConfig borrowedConfig;
    borrowedConfig.address = 1;
    configuration::StationConfig displayConfig;
    displayConfig.address = 2;
    configuration::StationConfig printerConfig;
    printerConfig.port = 1;
    printerConfig.address = 3;
    media.attachDisplay(borrowedConfig, borrowed);
    auto display = std::make_unique<host::WorkstationBackend>("127.0.0.1", 0, "owned station", &trace, [] {});
    host::WorkstationBackend* displayRaw = display.get();
    media.attachDisplay(displayConfig, std::move(display));
    media.attachPrinter(printerConfig,
                        std::make_unique<host::PrinterBackend>("127.0.0.1", 0, "owned printer", &trace, [] {}));

    REQUIRE(media.stations().size() == 3);
    const auto* d = media.findStation(0, 2);
    REQUIRE(d != nullptr);
    CHECK(d->display == displayRaw);
    REQUIRE(media.findStation(1, 3) != nullptr);
    CHECK(media.findStation(1, 3)->printer != nullptr);

    media.releaseStationBackends();
    CHECK(media.stations().empty());
    CHECK(media.findStation(0, 1) == nullptr);
    CHECK(media.findStation(0, 2) == nullptr);
    // The borrowed backend is untouched.
    CHECK(borrowed.port() == 0);
    // A second release is harmless, as the destructor's is.
    media.releaseStationBackends();
}
