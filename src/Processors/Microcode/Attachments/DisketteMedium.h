// The diskette as the microcode CSP's diskette controller sees it: tracks of
// sectors found by their ID fields (cylinder, head, record, size code), not
// by an offset into an image.
//
// The bytes are the machine's diskette drive's (devices::DisketteDrive),
// the same flat image SIM/36's native diskette reads: a track of the image
// carries the IDs its geometry gives it, C = the cylinder, H = the head,
// R = 1..n, N = the size code of the track's sector size (128 << N).  A
// format command can give a track other IDs and another sector size, which a
// flat image of one data format cannot hold, so a formatted track is kept
// here, in memory, until the medium changes (ASSUMED: the diagnostics that
// format do so on a scratch diskette; nothing of SIM/36's needs the result
// on the image).  The data mark of a sector of the image is the medium's:
// an ImageDisk capture keeps the marks it was recorded with
// (storage::DisketteBackend::deletedMark), a flat image has none and every
// sector reads as normal data.  A track kept here has a mark per sector,
// normal when formatted and as the last write left it.
//
// In the card's diagnostic wrap (CA 80) the drive is not used: the data
// loop back through the card, so what the diagnostics format, write and
// read there is a set of tracks of its own, never the diskette in the
// drive (the ROS formats and writes "cylinder 0" in the wrap at SRC 2130).
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>
#include "Processors/Microcode/CspArchive.h"

namespace sim36::devices { class DisketteDrive; }

namespace sim36::processors::microcode {

class DisketteMedium {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    struct SectorId {
        uint8_t c = 0, h = 0, r = 0, n = 0;
        bool operator==(const SectorId& o) const { return c == o.c && h == o.h && r == o.r && n == o.n; }
    };

    // The drive is borrowed; null is a drive with nothing in it.
    explicit DisketteMedium(devices::DisketteDrive* drive) : drive_(drive) {}

    // A read or write command ended having moved `records` sectors: the
    // drive's traffic count for `trace disk`.  False in the wrap, which is
    // not counted.
    bool noteCommand(bool write, long long records);
    const devices::DisketteDrive* drive() const { return drive_; }

    // The card's diagnostic wrap: on, every operation is on the wrap's own
    // tracks.
    void setWrap(bool on) { wrap_ = on; }
    // A diskette is in the drive (always, in the wrap).
    bool present() const;
    bool writeProtected() const;
    bool twoSided() const;

    // The first ID on physical track (cylinder, head) in rotation order,
    // the one a read ID finds.  False on a track with none.
    bool firstId(int cylinder, int head, SectorId& id);
    // Where the sector whose ID is `id` passes the head on physical track
    // (cylinder, head): `index` of the track's `count` sectors in rotation
    // order, counted from the index hole.  False when no such ID is
    // recorded there.  A track of the image is in record order, 1..n.
    bool position(int cylinder, int head, const SectorId& id, int& index, int& count);
    // The data field of the sector whose ID is `id` on physical track
    // (cylinder, head).  False when no such ID is recorded there.
    bool read(int cylinder, int head, const SectorId& id, std::vector<uint8_t>& out, bool& deletedMark);
    // Write it, with a deleted-data mark or a normal one.  Short data keeps
    // the rest of the field.  A sector of a flat image keeps no mark; one of
    // a capture keeps the mark in memory with the data.
    enum class WriteResult { Written, NotFound, Protected, Failed };
    WriteResult write(int cylinder, int head, const SectorId& id, const uint8_t* data, std::size_t length,
                      bool deletedMark = false);
    // Give the track the IDs `ids`, every field filled with `fill`, recorded
    // in double density (MFM) or single (FM) as the format command said.
    void format(int cylinder, int head, const std::vector<SectorId>& ids, uint8_t fill, bool mfm = true);
    // Whether physical track (cylinder, head) is recorded in double density.
    // A track formatted here is as its format command said.  A track of an
    // 8-inch image is as the S/36 formats record it: the label track
    // (cylinder 0, head 0) and 128-byte data tracks in FM, every other track
    // in MFM.  Unknown (no answer) on 5.25-inch media, in the wrap and with
    // no diskette.
    std::optional<bool> doubleDensity(int cylinder, int head);

    static uint8_t sizeCode(int bytes);

private:
    struct Track {
        std::vector<SectorId> ids;
        std::vector<std::vector<uint8_t>> data;
        std::vector<bool> deleted;
        bool mfm = true;
    };
    // Forget the formatted tracks when the drive's content changed.
    void follow();
    // The image's own ID for (cylinder, head, id), as a record number; 0 if none.
    int imageRecord(int cylinder, int head, const SectorId& id) const;

    std::map<std::pair<int, int>, Track>& tracks() { return wrap_ ? wrapTracks_ : formatted_; }

    devices::DisketteDrive* drive_;
    uint64_t seen_ = 0;
    bool wrap_ = false;
    std::map<std::pair<int, int>, Track> formatted_;
    std::map<std::pair<int, int>, Track> wrapTracks_;
};

}  // namespace sim36::processors::microcode
