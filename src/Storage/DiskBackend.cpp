#include "Storage/DiskBackend.h"

#include "Storage/FileNotFoundError.h"

#include <cerrno>
#include <cstring>
#include <stdexcept>

#include <fmt/format.h>

#include "Host/HostFile.h"

namespace sim36::storage {

using host::HostFile;

namespace {

bool fileExists(const std::string& path)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    std::fclose(f);
    return true;
}

}  // namespace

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
    switch (HostFile::lock(file_, exclusive, why)) {
        case HostFile::LockResult::Locked: locked_ = true; break;
        case HostFile::LockResult::Unsupported: break;   // nothing to hold on this file system
        case HostFile::LockResult::Held:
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

    long long length = HostFile::length(file_);
    if (length < 0) length = 0;
    if (length % kSectorBytes != 0) {
        HostFile::unlock(file_);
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
    if (locked_) HostFile::unlock(file_);
    std::fclose(file_);
}

bool DiskBackend::sync()
{
    if (!dirty_ || file_ == nullptr) return true;
    if (!HostFile::sync(file_)) return false;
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
    if (!HostFile::seek(file_, sector * kSectorBytes)) return false;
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
    if (!HostFile::seek(file_, sector * kSectorBytes)) return false;
    dirty_ = true;
    if (std::fwrite(src, 1, kSectorBytes, file_) != static_cast<std::size_t>(kSectorBytes)) return false;
    // Handed to the host now, so another reader sees it; made durable by
    // sync(), not per sector.
    return std::fflush(file_) == 0;
}

}  // namespace sim36::storage
