// Fixed Disk IOS, SVC 40: the device the machine cannot boot without.
//
// Delayed and privileged, though "read operations will be regarded as an
// immediate SVC if the disk cache is active and the data to be read is found
// in the cache" (SA21-9436 3-132), which is why dispatch class is decided
// per request rather than per R-byte.
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Storage/DiskBackend.h"

namespace sim36::devices {

// What the disk device knows of the guest's requests.  A power-on assigns a
// new one.
class FixedDiskState {
protected:
    long long readsIssued_ = 0, sectorsRead_ = 0, writesIssued_ = 0, sectorsWritten_ = 0;
    std::vector<uint8_t> lastRead_;
    int lastReadSector_ = 0;
};

class VirtualFixedDisk : public FixedDiskState {
public:
    // The disk command set.  00, A0 and A4 are accepted and complete
    // immediately without touching the volume; A1 reads, A2 writes (with
    // the modifier C0 at +0x0B making byte 13 a fill character), A3 scans.
    static constexpr int kCommandComplete = 0xA0;
    static constexpr int kCommandCompleteAlt = 0xA4;
    static constexpr int kCommandCompleteDefault = 0x00;
    static constexpr int kCommandRead = 0xA1;
    static constexpr int kCommandWrite = 0xA2;
    static constexpr int kCommandScan = 0xA3;

    // Completion low nibble for a sector the host could not read or write:
    // 41, permanent I/O error.  Refused requests (bad sector, bad buffer,
    // read-only volume) keep their 44.
    static constexpr int kCompletionPermanentError = 1;

    VirtualFixedDisk(machine::MachineState& m, storage::DiskBackend& volume, monitor::Tracer& trace)
        : m_(m), volume_(volume), trace_(trace) {}

    // Execute the IOB at `iob`.  False when the request was refused; the
    // completion code has been posted to the ECM either way.
    bool execute(int iob, uint8_t qByte);

    // The disk I/O routine on (iob, buffer, 0), the disk leg of
    // SVC 45: the IOB's command, count and sector, with a host buffer of
    // `capacity` bytes in place of the data address at +0D.  Nothing is
    // posted; the status byte the request ends with (0x40 | code) comes back
    // in `status`.  False when the request was refused.
    bool executeForCompression(int iob, uint8_t* data, int capacity, int& status);
    // As a new machine has it; what is outside the device stays.
    void powerOn() { static_cast<FixedDiskState&>(*this) = FixedDiskState(); }

    long long readsIssued() const { return readsIssued_; }
    long long sectorsRead() const { return sectorsRead_; }
    long long writesIssued() const { return writesIssued_; }
    long long sectorsWritten() const { return sectorsWritten_; }

    // The most recent transfer, so the monitor can show what a read produced.
    const std::vector<uint8_t>& lastRead() const { return lastRead_; }
    bool hasLastRead() const { return !lastRead_.empty(); }
    int lastReadSector() const { return lastReadSector_; }

private:
    using Extents = std::vector<std::pair<int, int>>;
    // Complete a request: posted through the IOB's event control mask, or,
    // for the SVC 45 leg, held for the caller.
    void finish(int iob, int code);
    struct HostRequest {
        uint8_t* data = nullptr;
        int capacity = 0;
        int status = 0;
    };
    HostRequest* host_ = nullptr;
    void advanceWorkSector(int iob, int sector, int sectors);
    void dataCheck(int iob, int sector, const char* operation);
    bool scan(int iob, int sector, int sectors, int relation, int bufferField);
    bool write(int iob, int sector, int sectors, int modifier, int bufferField);
    bool resolveBufferExtents(int bufferField, int length, Extents& extents);
    bool extentsInStorage(const Extents& extents, int bufferField);
    void writeExtents(const Extents& extents, const std::vector<uint8_t>& data);
    void readExtents(const Extents& extents, std::vector<uint8_t>& data);
    static Extents resolveArgumentExtents(const Extents& extents, int length);
    static const char* relationName(int relation);
    static int compare(const uint8_t* image, int at, const std::vector<uint8_t>& argument);

    machine::MachineState& m_;
    storage::DiskBackend& volume_;
    monitor::Tracer& trace_;
};

}  // namespace sim36::devices
