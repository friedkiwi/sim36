// A raw System/36 volume image: 256-byte sectors, 10-sector blocks.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace sim36::storage {

// How writes to a volume are treated.
enum class VolumeMode {
    ReadWrite,   // writes reach the file
    ReadOnly,    // writes are REFUSED; an IPL legitimately writes, so it fails
    Overlay,     // writes are accepted and held in memory, never committed
};

// Sectors to read, wherever they are: an attached image, or a disk still
// inside a save file.
class SectorReader {
public:
    virtual ~SectorReader() = default;
    // False when the sector is outside the volume or cannot be read.
    virtual bool readSector(long long sector, uint8_t* dst) const = 0;
};

// Every attached image holds an operating-system lock (host::HostFile::lock)
// for as long as the file stays open.  Two emulators writing one image
// silently corrupt each other, so a writable attach takes the lock EXCLUSIVE
// and every read-only or overlay attach takes it SHARED: any number of
// readers, or one writer.

class DiskBackend : public SectorReader {
public:
    static constexpr int kSectorBytes = 256;
    static constexpr int kSectorsPerBlock = 10;

    // Opens the image and locks it (see host::HostFile::lock).  Throws
    // std::runtime_error when the file cannot be opened, is not a whole
    // number of sectors, or another attach holds a conflicting lock.
    DiskBackend(const std::string& path, VolumeMode mode);
    DiskBackend(const std::string& path, bool readOnly)
        : DiskBackend(path, readOnly ? VolumeMode::ReadOnly : VolumeMode::ReadWrite) {}
    ~DiskBackend() override;
    DiskBackend(const DiskBackend&) = delete;
    DiskBackend& operator=(const DiskBackend&) = delete;

    const std::string& path() const { return path_; }
    VolumeMode mode() const { return mode_; }
    bool readOnly() const { return mode_ != VolumeMode::ReadWrite; }
    bool isOverlay() const { return mode_ == VolumeMode::Overlay; }
    int overlaySectors() const { return static_cast<int>(overlay_.size()); }
    long long sectorCount() const { return sectorCount_; }
    long long blockCount() const { return sectorCount_ / kSectorsPerBlock; }

    // Sector I/O.  False when the sector is outside the volume, the volume is
    // read-only (writes), or the host I/O failed; the guest core sees status,
    // never an exception.
    bool readSector(long long sector, uint8_t* dst) const override;
    bool readSector(long long sector, std::vector<uint8_t>& dst) const;
    bool writeSector(long long sector, const uint8_t* src);

    // Put every sector written so far on stable storage.  Writes are flushed
    // to the host as they happen; this is the durable step, taken on detach
    // and whenever a caller asks.  True when there was nothing to do.
    bool sync();

    // The sectors written since attach and held only in memory (overlay mode).
    const std::map<long long, std::vector<uint8_t>>& overlay() const { return overlay_; }

private:
    std::string path_;
    VolumeMode mode_;
    std::FILE* file_ = nullptr;
    long long sectorCount_ = 0;
    std::map<long long, std::vector<uint8_t>> overlay_;
    bool locked_ = false;
    bool dirty_ = false;
};

}  // namespace sim36::storage
