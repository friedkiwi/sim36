// The diskette as the microcode CSP's diskette controller sees it: tracks of
// sectors found by their ID fields (cylinder, head, record, size code), not
// by an offset into an image.
//
// The bytes are the machine's diskette drive's (devices::DisketteDrive),
// the same flat image SIM/36's native diskette reads: a track of the image
// carries the IDs its geometry gives it, C = the cylinder, H = the head,
// R = 1..n, N = the size code of the track's sector size (128 << N).  A
// format command can give a track other IDs and another sector size.  The
// medium (storage::DisketteBackend::formatTrack) puts a track of the image's
// own layout on the image, and holds any other in memory until the whole
// diskette is in the new layout and the image can be rewritten.  The data
// mark of a sector is the medium's too (deletedMark): a flat image file has
// none, so its deleted labels get theirs at insertion and a mark written
// lasts while the diskette is in the drive.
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
#include "Storage/DisketteBackend.h"

namespace sim36::devices { class DisketteDrive; }

namespace sim36::processors::microcode {

class DisketteMedium {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    using SectorId = storage::DisketteSectorId;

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

    // The controller asks the drive for something (not in the wrap, which
    // never reaches it).
    void noteRequest();

    // The first ID on physical track (cylinder, head) in rotation order,
    // the one a read ID finds.  False on a track with none.
    bool firstId(int cylinder, int head, SectorId& id) const;
    // Where the sector whose ID is `id` passes the head on physical track
    // (cylinder, head): `index` of the track's `count` sectors in rotation
    // order, counted from the index hole.  False when no such ID is
    // recorded there.  A track of the image is in record order, 1..n.
    bool position(int cylinder, int head, const SectorId& id, int& index, int& count);
    // The data field of the sector whose ID is `id` on physical track
    // (cylinder, head).  False when no such ID is recorded there.
    bool read(int cylinder, int head, const SectorId& id, std::vector<uint8_t>& out, bool& deletedMark);
    // Write it, with a deleted-data mark or a normal one.  Short data keeps
    // the rest of the field.
    enum class WriteResult { Written, NotFound, Protected, Failed };
    WriteResult write(int cylinder, int head, const SectorId& id, const uint8_t* data, std::size_t length,
                      bool deletedMark = false);
    // Give the track the IDs `ids`, every field filled with `fill`, recorded
    // in double density (MFM) or single (FM) as the format command said.
    // NotFound with no diskette in the drive.
    WriteResult format(int cylinder, int head, const std::vector<SectorId>& ids, uint8_t fill, bool mfm = true);
    // Whether physical track (cylinder, head) is recorded in double density.
    // A track formatted here is as its format command said.  A track of an
    // 8-inch image is as the S/36 formats record it: the label track
    // (cylinder 0, head 0) and 128-byte data tracks in FM, every other track
    // in MFM.  Unknown (no answer) on 5.25-inch media, in the wrap and with
    // no diskette.
    std::optional<bool> doubleDensity(int cylinder, int head) const;

    static uint8_t sizeCode(int bytes);

private:
    using Track = storage::DisketteTrack;
    // The track formatted on (cylinder, head) and not on the image: the
    // wrap's, or one the medium holds.  Null for a track of the image.
    const Track* formattedTrack(int cylinder, int head) const;
    // The image's own ID for (cylinder, head, id), as a record number; 0 if none.
    int imageRecord(int cylinder, int head, const SectorId& id) const;

    devices::DisketteDrive* drive_;
    bool wrap_ = false;
    std::map<std::pair<int, int>, Track> wrapTracks_;
};

}  // namespace sim36::processors::microcode
