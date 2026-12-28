// ImageDisk (.IMD) captures converted to the flat diskette images SIM/36's
// diskette drive attaches.  This is the in-process twin of tools/imd2flat.py
// and follows the same rules (see that script's description):
//
//   - tracks in ascending (cylinder, head) order; a track with no sectors
//     contributes nothing;
//   - within a track, sectors in ascending recorded sector id, each at its
//     own track's sector size;
//   - sector ids must be exactly 1..n, cylinders 0..n with none missing or
//     repeated, and every cylinder must hold the same heads.
//
// An unreadable sector (record type 0) or one recorded with a data error
// (types 5-8) is refused unless the caller allows bad sectors; then an
// unreadable sector is zero-filled, a data-error sector keeps the bytes read,
// and both are reported.  A deleted-data mark (types 3, 4, 7, 8) is converted
// as data; a flat image cannot carry it, so the sectors that had one are
// listed beside the image (DisketteBackend keeps them for a capture it
// mounts).
//
// ImageDisk format (Dave Dunfield, public): an ASCII comment ended by 0x1A,
// then per track a 5-byte header (mode, cylinder, head, sector count,
// sector-size code), the sector-id map, an optional cylinder map (head bit 7)
// and head map (head bit 6), and one record per sector: 0 = unavailable,
// 1/3/5/7 = stored in full, 2/4/6/8 = one byte repeated for the whole sector.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace sim36::install {

class ImageDiskError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct FlatDiskette {
    std::vector<uint8_t> image;
    std::string comment;            // the capture's ASCII comment
    int tracks = 0;
    // The sectors recorded with a deleted-data mark, in image order; the
    // image holds their data like any other sector's.
    struct SectorAddress {
        int cylinder = 0, head = 0, record = 0;
    };
    std::vector<SectorAddress> deletedData;
    // One line per sector converted under allowBad ("c/h/s unreadable -
    // zero filled", "c/h/s data error - kept as read").
    std::vector<std::string> badSectors;
};

// One track to write as an ImageDisk track.
struct ImageDiskTrack {
    int cylinder = 0, head = 0;
    bool mfm = true;
    struct Sector {
        int cylinder = 0, head = 0, record = 0;   // as its ID field has them
        bool deleted = false;
        std::vector<uint8_t> data;
    };
    std::vector<Sector> sectors;   // in rotation order
};

class ImageDisk {
public:
    // An ImageDisk file of `tracks`, recorded at 500 kbit/s (the S/36's
    // 8-inch and 5.25-inch drives).  `comment` is its ASCII comment, whose
    // first line readers expect to be "IMD v.vv: dd/mm/yyyy hh:mm:ss".
    // Throws ImageDiskError when a track cannot be recorded: an ImageDisk
    // track has one sector size.
    static std::vector<uint8_t> fromTracks(const std::string& comment, const std::vector<ImageDiskTrack>& tracks);

    // Throws ImageDiskError naming the first problem.
    static FlatDiskette toFlat(const std::vector<uint8_t>& capture, bool allowBad);
};

}  // namespace sim36::install
