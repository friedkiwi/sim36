// The machine's media and host attachments, apart from any control storage
// processor's way of driving them.
//
// What is in a drive, where its head is and whether it is write-protected
// belong to the machine, not to the code that answers the guest's requests
// for it.  Today one control storage processor exists, the native one, and
// it reaches every device through DeviceSet at the IOB / action-control-
// element level.  A processor that runs the real CSP microcode drives
// hardware-level adapters instead (commands, cycle steal, interrupts), and
// those adapters need the same images, cartridges and terminal sessions
// without the SVC-level request layer.  So the machine owns this set, and
// both kinds of device layer borrow from it:
//
//   - the fixed disk volume (owned when the machine opens it from the
//     definition; other machine parts read its VTOCs through disk());
//   - the diskette drive: the medium in it, inserted and ejected at run
//     time, and the notice that it changed;
//   - the tape drive: the cartridge in it, loaded and unloaded;
//   - the display and printer host backends behind each configured station
//     address (TN5250 sessions, the console, printer output to text or PDF),
//     owned when the machine created them, borrowed when the session did.
//
// The name follows DeviceSet: that set is the devices as the native CSP
// presents them to SSP, this one is what sits in and behind them.
//
// Nothing here posts a completion, reads an IOB or traces: what a medium
// change means to the guest (the Advanced/36 label stamp, a stand-alone
// System/36's ready latch) is the device layer's to decide, so the drives
// only tell their one listener that it happened.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Host/StationBackend.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "Storage/TapeBackend.h"

namespace sim36::devices {

class DisketteDrive {
public:
    // Called after the drive's content changed.  `replacedMedium` is false
    // only for an insert into an empty drive: swapping media under a running
    // machine is a change the guest may have to be told about, the power-on
    // load into an empty drive is not, and ejecting is always one.
    using ChangeListener = std::function<void(bool replacedMedium)>;

    DisketteDrive() = default;
    DisketteDrive(const DisketteDrive&) = delete;
    DisketteDrive& operator=(const DisketteDrive&) = delete;

    // What is in the drive, or null.  Insert and eject are runtime
    // operations because that is what a diskette drive is: an empty drive is
    // a completely normal machine state.
    storage::DisketteBackend* medium() { return medium_.get(); }
    const storage::DisketteBackend* medium() const { return medium_.get(); }
    bool hasMedium() const { return medium_ != nullptr; }

    void insert(std::unique_ptr<storage::DisketteBackend> medium);
    // What the microcode CSP's diskette controller asked of the drive: its
    // read and write commands and the records they moved (the native device
    // layer counts its own).  For `trace disk`; not part of a checkpoint.
    struct Traffic {
        long long readsIssued = 0, recordsRead = 0, writesIssued = 0, recordsWritten = 0;
    };
    Traffic& controllerTraffic() { return traffic_; }
    const Traffic& controllerTraffic() const { return traffic_; }
    // How often the guest has asked the drive for something: a seek, a read,
    // a write or a format, by either control storage processor.  Only the
    // guest's thread counts; any thread may read.  Not part of a checkpoint.
    void noteRequest() { requests_.store(requests_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }
    uint32_t requests() const { return requests_.load(std::memory_order_relaxed); }
    // False when the drive was already empty; nothing changes then.
    bool eject();

    // How often the content changed, inserts and ejects each counted: a
    // card that compares it sees every change, however quickly the next one
    // follows.
    uint64_t changes() const { return changes_; }

    // One listener: a machine has one control storage processor, so one
    // device layer drives the drive at a time.  An empty listener removes it.
    void setChangeListener(ChangeListener listener) { listener_ = std::move(listener); }

private:
    void changed(bool replacedMedium);

    std::unique_ptr<storage::DisketteBackend> medium_;
    ChangeListener listener_;
    uint64_t changes_ = 0;
    Traffic traffic_;
    std::atomic<uint32_t> requests_{0};
};

class TapeDrive {
public:
    // Called whenever the cartridge is unloaded or a new one is put in, before
    // the new one is loaded, so the device layer forgets what it knew of the
    // old one's labels and data first.
    using ChangeListener = std::function<void()>;

    TapeDrive() = default;
    TapeDrive(const TapeDrive&) = delete;
    TapeDrive& operator=(const TapeDrive&) = delete;

    storage::ITapeBackend* medium() { return medium_.get(); }
    const storage::ITapeBackend* medium() const { return medium_.get(); }
    // A cartridge is in the drive and loaded (spun up): one that a command
    // has unloaded stays in the drive but is not ready.
    bool hasCartridge() const { return medium_ != nullptr && medium_->loaded(); }

    // Mount a tape backend and spin it up (SCSI LOAD).  Any cartridge
    // already in the drive is unloaded first.
    void load(std::unique_ptr<storage::ITapeBackend> medium);
    // Dismount the cartridge, flushing any pending writes; false when the
    // drive was empty.  Throws storage::TapeIoError, leaving the cartridge
    // mounted and the listener untold, when the flush fails.
    bool unload();
    // Persist every write made so far (before a snapshot archives the
    // medium).  Throws storage::TapeIoError when the host refuses.
    void sync();

    void setChangeListener(ChangeListener listener) { listener_ = std::move(listener); }

    // The wrap connector: the drive's signal cable unplugged at the adapter
    // and the test plug put in its place (`set tape0 wrap on`), as a 5362
    // checkout asks before it tests the 6157 adapter's lines.  While it is
    // in, the adapter sees the plug and not the drive; the cartridge stays
    // where it is.  Only the microcode CSP's 6157 adapter looks at it.
    bool wrapPlugged() const { return wrapPlug_; }
    void setWrapPlugged(bool on) { wrapPlug_ = on; }

private:
    void changed();

    std::unique_ptr<storage::ITapeBackend> medium_;
    ChangeListener listener_;
    bool wrapPlug_ = false;
};

class MediaSet {
public:
    // One configured station address and the host end behind it.  Exactly one
    // of `display` and `printer` is set.  The session owns the backend when
    // it supplies persistent listeners; otherwise this set does.
    struct StationAttachment {
        configuration::StationConfig config;
        host::WorkstationBackend* display = nullptr;
        host::PrinterBackend* printer = nullptr;
    };

    // The volume is borrowed: for code that builds a device set without a
    // machine.
    explicit MediaSet(storage::DiskBackend& disk) : disk_(disk) {}
    // The volume is this set's, as the machine opened it.
    explicit MediaSet(std::unique_ptr<storage::DiskBackend> disk);
    ~MediaSet();
    MediaSet(const MediaSet&) = delete;
    MediaSet& operator=(const MediaSet&) = delete;

    storage::DiskBackend& disk() { return disk_; }
    const storage::DiskBackend& disk() const { return disk_; }

    DisketteDrive diskette;
    TapeDrive tape;

    // A backend someone else owns, which must outlive its attachment here.
    void attachDisplay(const configuration::StationConfig& cfg, host::WorkstationBackend& backend);
    void attachPrinter(const configuration::StationConfig& cfg, host::PrinterBackend& backend);
    // A backend this set takes over, kept until releaseStationBackends().
    void attachDisplay(const configuration::StationConfig& cfg, std::unique_ptr<host::WorkstationBackend> backend);
    void attachPrinter(const configuration::StationConfig& cfg, std::unique_ptr<host::PrinterBackend> backend);
    // Drop every attachment, then destroy the backends this set owns: the
    // displays, then the printers, each in configuration order.  The machine
    // calls this while the doorbell their host threads ring still exists.
    void releaseStationBackends();
    // In configuration order.
    const std::vector<StationAttachment>& stations() const { return stations_; }
    // The attachment at a station address, or null.
    const StationAttachment* findStation(int port, int address) const;

private:
    // Set only when the volume is this set's; declared first so it outlives
    // everything below.
    std::unique_ptr<storage::DiskBackend> ownDisk_;
    storage::DiskBackend& disk_;
    std::vector<StationAttachment> stations_;
    std::vector<std::unique_ptr<host::WorkstationBackend>> ownedDisplays_;
    std::vector<std::unique_ptr<host::PrinterBackend>> ownedPrinters_;
};

}  // namespace sim36::devices
