#include "Storage/DiskBackend.h"

#include "Storage/FileNotFoundError.h"

#include <cerrno>
#include <cstring>
#include <stdexcept>

#include <fmt/format.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace sim36::storage {

namespace {

#ifdef _WIN32
// The lock byte sits at 2^62, beyond any image a disk or diskette can be.
constexpr DWORD kWindowsLockOffsetHigh = 0x40000000;
#endif

bool fileExists(const std::string& path)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    std::fclose(f);
    return true;
}

long long fileLength(std::FILE* f)
{
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
    long long n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
#else
    if (fseeko(f, 0, SEEK_END) != 0) return -1;
    long long n = static_cast<long long>(ftello(f));
    fseeko(f, 0, SEEK_SET);
#endif
    return n;
}

bool seekTo(std::FILE* f, long long offset)
{
#ifdef _WIN32
    return _fseeki64(f, offset, SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

}  // namespace

ImageFileLock::Result ImageFileLock::lock(std::FILE* f, bool exclusive, std::string& why)
{
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) {
        why = "the file has no operating-system handle";
        return Result::Unsupported;
    }
    // Windows byte-range locks are mandatory: a lock over the data would
    // stop this process's own snapshot copy from reading the image.  One
    // byte far past any image's end is locked instead, which makes the lock
    // advisory - it conflicts only with another attach taking it.
    OVERLAPPED at{};
    at.OffsetHigh = kWindowsLockOffsetHigh;
    const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
    if (LockFileEx(h, flags, 0, 1, 0, &at)) return Result::Locked;
    const DWORD error = GetLastError();
    if (error == ERROR_LOCK_VIOLATION || error == ERROR_SHARING_VIOLATION || error == ERROR_IO_PENDING) {
        why = "another open of the file holds a conflicting lock";
        return Result::Held;
    }
    why = fmt::format("LockFileEx failed with error {}", error);
    return Result::Unsupported;
#else
    const int fd = fileno(f);
#if defined(F_OFD_SETLK)
    // An open-file-description lock: whole file, owned by this open rather
    // than by the process, so a second attach in the same process conflicts
    // as well.  Unlike flock() it also works on NFS.
    struct flock range {};
    range.l_type = static_cast<short>(exclusive ? F_WRLCK : F_RDLCK);
    range.l_whence = SEEK_SET;
    range.l_start = 0;
    range.l_len = 0;
    if (::fcntl(fd, F_OFD_SETLK, &range) == 0) return Result::Locked;
#else
    // flock() rather than fcntl(F_SETLK): POSIX record locks belong to the
    // process (and AIX/PASE has nothing else), so two attaches in one
    // process would not see each other.
    if (::flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0) return Result::Locked;
#endif
    const int error = errno;
    if (error == EAGAIN || error == EACCES || error == EWOULDBLOCK) {
        why = "another open of the file holds a conflicting lock";
        return Result::Held;
    }
    why = std::strerror(error);
    return Result::Unsupported;
#endif
}

void ImageFileLock::unlock(std::FILE* f)
{
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) return;
    OVERLAPPED at{};
    at.OffsetHigh = kWindowsLockOffsetHigh;
    UnlockFileEx(h, 0, 1, 0, &at);
#else
    const int fd = fileno(f);
#if defined(F_OFD_SETLK)
    struct flock range {};
    range.l_type = F_UNLCK;
    range.l_whence = SEEK_SET;
    range.l_start = 0;
    range.l_len = 0;
    ::fcntl(fd, F_OFD_SETLK, &range);
#else
    ::flock(fd, LOCK_UN);
#endif
#endif
}

bool ImageFileLock::sync(std::FILE* f)
{
    if (std::fflush(f) != 0) return false;
#ifdef _WIN32
    return _commit(_fileno(f)) == 0;
#else
#if defined(F_FULLFSYNC)
    // macOS: fsync() stops at the drive's cache; F_FULLFSYNC goes through it.
    if (::fcntl(fileno(f), F_FULLFSYNC) == 0) return true;
#endif
    return ::fsync(fileno(f)) == 0;
#endif
}

DiskBackend::DiskBackend(const std::string& path, VolumeMode mode)
    : path_(path), mode_(mode)
{
    if (!fileExists(path)) throw FileNotFoundError::forPath(path);
    file_ = std::fopen(path.c_str(), mode == VolumeMode::ReadWrite ? "r+b" : "rb");
    if (file_ == nullptr)
        throw std::runtime_error(fmt::format("Could not open file \"{}\"", path));

    // Exclusive for a writer, shared for ReadOnly and Overlay, which never
    // touch the file: readers may share an image, but nobody reads one that
    // another emulator is writing.  A `<image>.lock` file left by an older
    // build is not consulted.
    std::string why;
    const bool exclusive = mode == VolumeMode::ReadWrite;
    switch (ImageFileLock::lock(file_, exclusive, why)) {
        case ImageFileLock::Result::Locked: locked_ = true; break;
        case ImageFileLock::Result::Unsupported: break;   // nothing to hold on this file system
        case ImageFileLock::Result::Held:
            std::fclose(file_);
            file_ = nullptr;
            if (exclusive)
                throw std::runtime_error(fmt::format(
                    "{} is already attached by another emulator ({}). Two emulators writing one image "
                    "corrupt each other's runs. Use a private copy; if the other emulator only reads it, "
                    "attach this one `overlay` to keep its writes in memory without touching the file.",
                    path, why));
            throw std::runtime_error(fmt::format(
                "{} is attached read-write by another emulator ({}). Detach it there, or use a "
                "private copy.", path, why));
    }

    long long length = fileLength(file_);
    if (length < 0) length = 0;
    if (length % kSectorBytes != 0) {
        ImageFileLock::unlock(file_);
        std::fclose(file_);
        file_ = nullptr;
        throw std::runtime_error(fmt::format(
            "{} is {} bytes, which is not a whole number of {}-byte sectors: the last {} byte(s) are a "
            "partial sector. The image is truncated or is not a raw volume image.",
            path, length, kSectorBytes, length % kSectorBytes));
    }
    sectorCount_ = length / kSectorBytes;
}

DiskBackend::~DiskBackend()
{
    if (file_ == nullptr) return;
    sync();
    if (locked_) ImageFileLock::unlock(file_);
    std::fclose(file_);
}

bool DiskBackend::sync()
{
    if (!dirty_ || file_ == nullptr) return true;
    if (!ImageFileLock::sync(file_)) return false;
    dirty_ = false;
    return true;
}

bool DiskBackend::readSector(long long sector, uint8_t* dst) const
{
    if (sector < 0 || sector >= sectorCount_) return false;
    auto it = overlay_.find(sector);
    if (it != overlay_.end()) {
        std::memcpy(dst, it->second.data(), kSectorBytes);
        return true;
    }
    if (!seekTo(file_, sector * kSectorBytes)) return false;
    return std::fread(dst, 1, kSectorBytes, file_) == static_cast<std::size_t>(kSectorBytes);
}

bool DiskBackend::readSector(long long sector, std::vector<uint8_t>& dst) const
{
    dst.resize(kSectorBytes);
    return readSector(sector, dst.data());
}

bool DiskBackend::writeSector(long long sector, const uint8_t* src)
{
    if (sector < 0 || sector >= sectorCount_) return false;
    if (mode_ == VolumeMode::Overlay) {
        std::vector<uint8_t>& dirty = overlay_[sector];
        dirty.assign(src, src + kSectorBytes);
        return true;
    }
    if (readOnly()) return false;
    if (!seekTo(file_, sector * kSectorBytes)) return false;
    dirty_ = true;
    if (std::fwrite(src, 1, kSectorBytes, file_) != static_cast<std::size_t>(kSectorBytes)) return false;
    // Handed to the host now, so another reader sees it; made durable by
    // sync(), not per sector.
    return std::fflush(file_) == 0;
}

}  // namespace sim36::storage
