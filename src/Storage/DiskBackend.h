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

// An operating-system lock on an open image file, held for as long as the
// file stays open.  Two emulators writing one image silently corrupt each
// other, so a writable attach takes the lock EXCLUSIVE and every read-only
// or overlay attach takes it SHARED: any number of readers, or one writer.
//
// The lock lives on the image file itself, not on a sidecar file, so it
// follows the file however its path is spelled and the operating system
// drops it on every exit - a crash or Ctrl-C included.  POSIX hosts use an
// open-file-description lock where the host has one (Linux) and flock()
// elsewhere; both conflict between two opens in one process as well.
// Windows uses LockFileEx on one byte far past the end of the file, so the
// lock is advisory there too and never blocks a plain read of the image.
class ImageFileLock {
public:
    enum class Result {
        Locked,        // held until unlock() or the file is closed
        Held,          // another open of the file holds a conflicting lock
        Unsupported,   // the file system offers no locks; nothing is held
    };
    static Result lock(std::FILE* f, bool exclusive, std::string& why);
    static void unlock(std::FILE* f);
    // Flush the C buffer and ask the host to put the file's data on stable
    // storage.  False when either step failed.
    static bool sync(std::FILE* f);
};

class DiskBackend {
public:
    static constexpr int kSectorBytes = 256;
    static constexpr int kSectorsPerBlock = 10;

    // Opens the image and locks it (see ImageFileLock).  Throws
    // std::runtime_error when the file cannot be opened, is not a whole
    // number of sectors, or another attach holds a conflicting lock.
    DiskBackend(const std::string& path, VolumeMode mode);
    DiskBackend(const std::string& path, bool readOnly)
        : DiskBackend(path, readOnly ? VolumeMode::ReadOnly : VolumeMode::ReadWrite) {}
    ~DiskBackend();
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
    bool readSector(long long sector, uint8_t* dst) const;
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
