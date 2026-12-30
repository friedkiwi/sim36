// Blank media for the monitor's `create` command: a fixed-disk image of a
// size SSP accepts, and a diskette image whose label track declares a format
// the diskette drive can mount.
//
// Fixed disk.  The image is a flat array of 256-byte sectors with no
// cylinder/head geometry: the drive addresses it by sector number only and
// the guest learns its size from the fixed-disk end that low storage
// publishes (the image's sector count + 1).  SSP subtracts the 8191-sector
// IPL region from that end and refuses, with SYS-2848, a remainder that is not
// a whole number of 10-sector blocks, so a usable image is a multiple of
// 2560 bytes.  Low storage holds the end in 24 bits, which caps the image.
//
// Diskette.  An image is only mountable when cylinder 0 carries an EBCDIC VOL1
// label (see DisketteGeometry::tryProbe), and the drive cannot format a
// track (it has no write-identification command), so a blank diskette is
// written already initialized: the label track of a freshly formatted volume
// with every data-set label slot deleted, and zero-filled data tracks.  The
// layout is the public IBM diskette label format: records 1-4 and 6 reserved,
// 5 the error map (ERMAP), 7 the volume label (VOL1), 8 onwards the data-set
// labels, each 128 bytes; a deleted data-set label is a 'D' in its first byte.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sim36::storage {

class BlankMedia {
public:
    // ---- fixed disk
    static constexpr long long kMegabyte = 1024LL * 1024LL;   // M is binary: 200M = 209715200 bytes
    static constexpr long long kSectorBytes = 256;
    static constexpr long long kBlockSectors = 10;
    static constexpr long long kBlockBytes = kSectorBytes * kBlockSectors;   // 2560
    // Sectors 0..8191 are the IPL region; an image no larger has no room for
    // anything else.
    static constexpr long long kIplRegionSectors = 8192;
    // Low storage publishes the exclusive end (sectors + 1) in 24 bits; the
    // largest whole-block count below that limit.
    static constexpr long long kMaxDiskSectors = (0xFFFFFELL / kBlockSectors) * kBlockSectors;

    // "200M"/"200m" (binary megabytes) or an exact byte count.  The result is
    // a size SSP accepts; anything else throws std::invalid_argument naming
    // the rule and the nearest usable sizes.
    static long long parseDiskBytes(const std::string& text);
    static std::string describeDisk(long long bytes);
    // The sizes offered for a new disk, as parseDiskBytes takes them.
    static const std::vector<std::string>& diskSizes();

    // ---- diskette
    struct DisketteFormat {
        bool eightInch = true;     // 8-inch: label track (cylinder 0 head 0) is 26 x 128 B
        bool diskette1 = false;    // Diskette 1: one-sided, 26 x 128 B data
        int dataSectorBytes = 1024;
        int heads() const { return diskette1 ? 1 : 2; }
        int sectorsPerTrack() const;
        int labelSectorBytes() const { return eightInch ? 128 : 256; }
        // Cylinders 0..76: 1-74 primary, 75-76 alternates.
        static constexpr int kCylinders = 77;
        long long totalBytes() const;
        // The token `save config`-style output and messages use: 1, 8 or 5.25.
        std::string typeName() const;
        std::string describe() const;
        // Whether a data track can have sectors of this size.
        bool takesSectorBytes(int bytes) const { return diskette1 ? bytes == 128 : bytes != 128; }
    };
    // Every format parseDisketteType can return, the default of each type first.
    static std::vector<DisketteFormat> disketteFormats();
    static const std::vector<int>& disketteSectorSizes();

    // `type` is 8, 5.25, 2D (= 8) or 1; `sectorBytes` is empty for the
    // default (1024 for 8/5.25/2D, 128 for 1) or 128/256/512/1024.  Throws
    // std::invalid_argument for a combination the drive cannot mount.
    static DisketteFormat parseDisketteType(const std::string& type, const std::string& sectorBytes);

    // The whole of cylinder 0: head 0's label track, then (two-sided) head 1.
    static std::vector<uint8_t> disketteCylinderZero(const DisketteFormat& f);

    // Write the image at `path`.  With `replace` false the file is created
    // exclusively and an existing file is refused (never truncated); with
    // true the image is written beside it and renamed over it in one step.
    // Data the image does not spell out is zero, left sparse where the host
    // allows.  Throws std::runtime_error naming the host failure.
    static void writeDisk(const std::string& path, long long bytes, bool replace);
    static void writeDiskette(const std::string& path, const DisketteFormat& f, bool replace);

    // True when another emulator holds `path` attached (its lock is held);
    // `why` names the holder.
    static bool inUse(const std::string& path, std::string& why);

private:
    static void writeImage(const std::string& path, const std::vector<uint8_t>& prefix, long long bytes,
                           bool replace);
};

}  // namespace sim36::storage
