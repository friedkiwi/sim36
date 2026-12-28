// Getting the intact ROS file out of what bitsavers serves: a ZIP member
// holding a PC-DOS diskette (an ImageDisk capture or a flat image), and on
// it a file in the FAT12 root directory.
//
// The diskette is downloaded data: every offset, cluster number and size
// read from it is checked against the image before it is used, a cluster
// chain that loops or leaves the volume is refused, and only an 8.3 name in
// the root directory can be asked for, so nothing on the diskette ever
// names a host path.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "Firmware/FirmwareTable.h"

namespace sim36::firmware {

class FirmwareError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A FAT12 volume held in memory: the boot sector's BIOS parameter block,
// the first FAT and the root directory.
class Fat12Volume {
public:
    struct Entry {
        std::string name;        // "S36ROS.CSP"
        uint8_t attributes = 0;
        uint16_t firstCluster = 0;
        uint32_t bytes = 0;
    };

    // Throws FirmwareError when the image is no FAT12 volume this reader
    // understands (sector size, cluster size, FAT and root bounds).
    explicit Fat12Volume(std::vector<uint8_t> image);

    // The root directory's files (no volume label, subdirectory or deleted
    // entry).
    std::vector<Entry> files() const;
    // One root-directory file's bytes, by its 8.3 name in any case.  Throws
    // FirmwareError when it is missing or its chain is damaged.
    std::vector<uint8_t> read(const std::string& name) const;

private:
    uint16_t next(uint16_t cluster) const;

    std::vector<uint8_t> image_;
    unsigned bytesPerSector_ = 0;
    unsigned sectorsPerCluster_ = 0;
    std::size_t fatOffset_ = 0;
    std::size_t fatBytes_ = 0;
    std::size_t rootOffset_ = 0;
    unsigned rootEntries_ = 0;
    std::size_t dataOffset_ = 0;
    unsigned clusters_ = 0;   // data clusters: numbers 2 .. clusters_+1
};

// The intact ROS file from `download`, a verified copy of image.download:
// the file itself, or the ZIP -> diskette -> FAT12 file it names.  Throws
// FirmwareError naming the step that failed.
std::vector<uint8_t> extractIntact(const RosImage& image, const std::string& download);

// The same from a file the user holds: the ROS file itself (by its size),
// the download (a ZIP), the diskette as an .IMD capture, or a flat diskette
// image.  The kind is told from the content, not the name.
std::vector<uint8_t> extractFromLocal(const RosImage& image, const std::string& path);

}  // namespace sim36::firmware
