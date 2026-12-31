// A diskette image in the drive: a flat physical sector image in C/H/S
// order, whose geometry is derived from the volume itself.
//
// There is deliberately no configuration knob for the geometry.  A System/36
// diskette declares its own layout in the VOL1 label on the label track, and
// that declaration is enough to recover every geometry in the media corpus,
// so the user experience is "insert the image and it works" rather than
// "insert the image and then describe it".
//
// A flat image is what the drive reads and writes.  The one container it
// takes besides is an ImageDisk (.IMD) capture, recognised by its "IMD "
// signature: it is converted in memory by install::ImageDisk (the same
// rules as tools/imd2flat.py) and mounted from memory.  A capture is a
// record of a real diskette, so it is never written back: inserted
// read-only the guest sees a write-protected diskette, inserted read-write
// it sees a write-enabled one whose writes change only the copy in memory
// and are gone when it is ejected (the 5362's customer setup checks that
// the diagnostic diskette in the drive is write-enabled).  The capture's
// deleted-data marks, which a flat image cannot hold, are kept beside the
// converted image (deletedMark); the microcode CSP's diskette controller
// needs them, SIM/36's native diskette reads every sector as data.
//
// Formatting.  The flat layout has one data-track format per volume, and
// that is also all a System/36 diskette ever has: SSP's INIT formats the
// label cylinder and then every data track alike, and the Advanced/36's own
// driver turns the first data track's format command into ONE format of the
// whole diskette (see VirtualDiskette::formatTrack).  So a format that
// changes the data-sector size rewrites the whole image in the new layout
// (DisketteBackend::reformat), and the image is never left holding tracks of
// two data formats.  The one thing a format never changes is the size of the
// label track's head-0 sectors: that is the medium (8-inch FM 128 or
// 5 1/4-inch 256), not the format.
//
// The microcode CSP formats track by track instead (formatTrack).  A track
// formatted in the image's own layout goes straight to the image.  Any other
// is held beside the image, in memory, and answers in the image's place;
// once every primary track (cylinders 1-74) is held in one known layout the
// whole image is rewritten in it and nothing is held any more.  Until then
// the image is as it was, so an interrupted format loses only the held
// tracks.
//
// An image that carries no VOL1 is mounted when its length is the length of
// a known layout: an image of nothing but zero bytes is an UNFORMATTED
// diskette, which mounts but whose every record is "not found" until it is
// formatted, the way a new diskette behaves in a real drive; any other such
// image is a formatted diskette whose label has not been written yet.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace sim36::storage {

// The geometry of one diskette volume, derived in four steps, every one of
// them measured against the corpus rather than assumed:
//
// 1. Probe the label track for the EBCDIC VOL1 (E5 D6 D3 F1) at label sector
//    7: byte offset 6 x 128 first, then 6 x 256.  Whichever hits gives the
//    label-track sector size, and therefore whether this is 8-inch or 5 1/4-inch
//    media.  A volume with neither is not S/36 media.
// 2. VOL1+75 is the data-area sector size: F3 1024, F2 512, F1 256, and
//    EBCDIC blank (40) = 128, the 3740 default the "Diskette 1" volumes carry.
// 3. Sectors per track follows from that size: 1024 -> 8, 512 -> 15, 256 -> 26,
//    128 -> 26.
// 4. The cylinder count comes from the remaining file length.  Total size
//    alone identifies nothing: two volumes of the same length can have
//    different layouts.
class DisketteGeometry {
public:
    // 26 on every S/36 label track, both media sizes: the label track is the
    // 3740's index track and its sector count never changed.
    static constexpr int kLabelSectorsPerTrack = 26;
    // The VOL1 label lives in label sector 7, 1-based, which is also the
    // record number SSP asks for: IPL phase 1's CHRNX field reads C=0 H=0 R=7
    // N=0 X=2, three 128-byte records from sector 7.
    static constexpr int kVolumeLabelSector = 7;
    // Offset of the physical record length code within VOL1.
    static constexpr int kVolumeLabelPrlOffset = 75;
    // Cylinder 0 head 1 is 26 x 256 on BOTH media sizes.  On 8-inch media head
    // 0 is FM 26 x 128 while head 1 is MFM 26 x 256, so a single cylinder
    // carries two tracks of different lengths; on 5 1/4-inch media both heads
    // are 26 x 256.  Getting this wrong shifts every data cylinder by 3 328
    // bytes.
    static constexpr int kBackLabelTrackSectorBytes = 256;
    // Every S/36 diskette has 77 cylinders: 0 the label cylinder, 1-74 the
    // primary data cylinders, 75 and 76 the alternates (SA21-9243-4 8-2).
    // The Advanced/36 driver's whole-diskette format names the same 77.
    static constexpr int kCylinders = 77;
    // What a freshly formatted data field holds.  Not decoded from the
    // driver (the fill is the attachment's own); measured instead: it is the
    // byte every never-written sector of the IBM-written media in the
    // corpus repeats (S36_GAMES, and the 5727 program-product diskettes).
    static constexpr uint8_t kFormatFill = 0xF6;

    int labelSectorBytes() const { return labelSectorBytes_; }
    int dataSectorBytes() const { return dataSectorBytes_; }
    int dataSectorsPerTrack() const { return dataSectorsPerTrack_; }
    int heads() const { return heads_; }
    int cylinders() const { return cylinders_; }

    // The volume identifier from VOL1+4, EBCDIC, for the monitor.
    const std::string& volumeId() const { return volumeId_; }
    // The owner identifier from VOL1+37: the program-product number on IBM
    // product media, IBMROCHESTERMN on microcode.
    const std::string& ownerId() const { return ownerId_; }

    // 8-inch media is the one whose label track is 128-byte sectors.  A
    // report, not an input: nothing in the addressing depends on it.
    bool isEightInch() const { return labelSectorBytes_ == 128; }

    // Bytes per data track.  Not a constant of the volume: cylinder 0 is the
    // label track and is sized differently.
    int dataTrackBytes() const { return dataSectorsPerTrack_ * dataSectorBytes_; }

    int cylinderZeroBytes() const
    {
        return kLabelSectorsPerTrack * labelSectorBytes_ +
               (heads_ > 1 ? kLabelSectorsPerTrack * kBackLabelTrackSectorBytes : 0);
    }

    long long totalBytes() const
    {
        return cylinderZeroBytes() + static_cast<long long>(cylinders_ - 1) * heads_ * dataTrackBytes();
    }

    // Sector size of one physical track.  Per track, never per volume: this
    // is the single fact a naive reader gets wrong.
    int trackSectorBytes(int cylinder, int head) const
    {
        if (cylinder != 0) return dataSectorBytes_;
        return head == 0 ? labelSectorBytes_ : kBackLabelTrackSectorBytes;
    }

    int trackSectors(int cylinder, int /*head*/) const
    {
        return cylinder == 0 ? kLabelSectorsPerTrack : dataSectorsPerTrack_;
    }

    int trackBytes(int cylinder, int head) const
    {
        return trackSectors(cylinder, head) * trackSectorBytes(cylinder, head);
    }

    // Byte offset of the start of one track in the flat image, in the C/H/S
    // linearisation the export tool writes.
    long long trackOffset(int cylinder, int head) const;

    // Byte offset of one record.  `record` is the recorded sector ID, 1-based,
    // which is what a CHRNX field carries.
    long long recordOffset(int cylinder, int head, int record) const
    {
        return trackOffset(cylinder, head) + static_cast<long long>(record - 1) * trackSectorBytes(cylinder, head);
    }

    // The last cylinder sequential addressing reaches.  NOT the last cylinder
    // on the volume: SA21-9243-4 8-2, "Of the 77 cylinders, only 75 are
    // normally used.  Cylinder 00 is the index cylinder ...; cylinders 1
    // through 74, the primary cylinders, store data records.  Cylinders 75 and
    // 76 (alternative cylinders) are available for data storage in the event
    // that one or two of the primary cylinders becomes damaged", and 8-12 on
    // the address space itself: it "extends through the last sector on
    // cylinder 74".  The two spare cylinders are reachable only by CHRNX.
    int lastSequentialCylinder() const { return cylinders_ - 3; }

    // The highest sequential-sector address on this volume: the last sector
    // of lastSequentialCylinder().  1184 on 8-inch 1024-byte media, which is
    // the constant the Advanced/36's own diskette driver compares against.
    int lastSequentialSector() const { return lastSequentialCylinder() * heads_ * dataSectorsPerTrack_; }

    // Sequential sector address -> cylinder/head/record, 1-based.
    //
    // SA21-9243-4 8-12: "Sequential sector addressing starts at hexadecimal
    // address 0001 (cylinder 1, data head 0, sector 1), increases by 1 for
    // each following sector, and extends through the last sector on cylinder
    // 74.  Cylinder 0 cannot be addressed by sequential sector addressing."
    // The label track is outside this address space entirely.  The traversal
    // is head-first then cylinder, the same order next() walks and the same
    // order HDR1 extents are written in.
    bool sequentialToRecord(int ss, int& cylinder, int& head, int& record) const;

    bool isValid(int cylinder, int head, int record) const
    {
        return cylinder >= 0 && cylinder < cylinders_ && head >= 0 && head < heads_ && record >= 1 &&
               record <= trackSectors(cylinder, head);
    }

    // Derive the geometry from the first bytes of the image and its length.
    // Returns false with a reason naming exactly what was missing, never a
    // silent default: a diskette whose layout is guessed reads plausible
    // rubbish.
    static bool tryProbe(const std::vector<uint8_t>& labelTrack, long long length, DisketteGeometry& g,
                         std::string& reason);

    std::string toString() const;

    // Data sectors per track for a data-sector size and side count: the
    // two-sided 2D layouts are 26 x 256, 15 x 512 and 8 x 1024, the
    // one-sided Diskette 1 layouts 26 x 128 and 8 x 512.  0 for any other
    // pair.
    static int sectorsPerTrackFor(int dataSectorBytes, int heads);

    // The 77-cylinder layout of a medium whose label head-0 sectors are
    // `labelSectorBytes` (128 on 8-inch, 256 on 5 1/4-inch), formatted with
    // `dataSectorBytes` data sectors on `heads` sides.  False for a pair
    // sectorsPerTrackFor does not know.
    static bool forLayout(int labelSectorBytes, int dataSectorBytes, int heads, DisketteGeometry& g);

    // The layout whose image is exactly `length` bytes, for an image with no
    // VOL1 to read it from.  Every known layout has a different length, so
    // the answer is unique or there is none.
    static bool fromLength(long long length, DisketteGeometry& g);

    // Every layout fromLength knows, for messages and tests.
    static std::vector<DisketteGeometry> knownLayouts();

    DisketteGeometry() = default;

private:

    int labelSectorBytes_ = 0;
    int dataSectorBytes_ = 0;
    int dataSectorsPerTrack_ = 0;
    int heads_ = 0;
    int cylinders_ = 0;
    std::string volumeId_;
    std::string ownerId_;

    friend class DisketteBackend;
};

// A sector's ID field as recorded: cylinder, head, record, size code
// (128 << n bytes).
struct DisketteSectorId {
    uint8_t c = 0, h = 0, r = 0, n = 0;
    bool operator==(const DisketteSectorId& o) const { return c == o.c && h == o.h && r == o.r && n == o.n; }
};

// One track as a format command laid it out: its IDs in rotation order, and
// the data field and deleted-data mark of each.
struct DisketteTrack {
    std::vector<DisketteSectorId> ids;
    std::vector<std::vector<uint8_t>> data;
    std::vector<bool> deleted;
    bool mfm = true;

    // The place of `id` in `ids`, or -1.
    int find(const DisketteSectorId& id) const;
};

class DisketteBackend {
public:
    ~DisketteBackend();
    DisketteBackend(const DisketteBackend&) = delete;
    DisketteBackend& operator=(const DisketteBackend&) = delete;

    const std::string& path() const { return path_; }
    bool readOnly() const { return readOnly_; }
    const DisketteGeometry& geometry() const { return geometry_; }

    // False for an unformatted diskette (an all-zero image with no VOL1):
    // it has no sector IDs, so every read and write finds no record.  A
    // format makes it true.
    bool formatted() const { return formatted_; }

    // Format the whole medium in `g`'s layout: every sector of every track
    // becomes DisketteGeometry::kFormatFill and the image file is rewritten
    // to exactly g.totalBytes(), shrinking it if the old layout was larger.
    // The volume ID and owner are gone with the label.  False on a read-only
    // medium or a host failure; `why` says which.
    bool reformat(const DisketteGeometry& g, std::string& why);

    // One physical track (cylinder, head) formatted: written to the image,
    // or held until the image can take it (see the header).  The spare
    // cylinders 75 and 76 an image is rewritten without having them held get
    // the format fill, and a formatted image's cylinder 0 is carried over
    // (both ASSUMED: a flat image has one layout).  False on a read-only
    // medium, or when the host refuses; the track is held in that last case.
    bool formatTrack(int cylinder, int head, DisketteTrack track, std::string& why);
    // The track as held, or null when the image has it.
    const DisketteTrack* heldTrack(int cylinder, int head) const;
    int heldTracks() const { return static_cast<int>(held_.size()); }
    // Write the sector `id` of a held track.  False when the track is not
    // held, has no such sector, or the medium is read-only.
    bool writeHeld(int cylinder, int head, const DisketteSectorId& id, const uint8_t* data, std::size_t length,
                   bool deletedMark);
    // How the image's own track is recorded: double density (MFM) or single
    // (FM).  An 8-inch diskette has its label track (cylinder 0, head 0) and
    // 128-byte tracks in FM, every other in MFM.  Unknown on 5.25-inch media.
    std::optional<bool> doubleDensity(int cylinder, int head) const;

    // What ejecting the diskette would lose: held tracks, or on a capture
    // anything written since it was mounted.
    bool capturedWrites() const { return capture_ && dirty_; }

    // What the image file does not hold, for a checkpoint.  A capture's
    // whole content and layout are in it.  restoreMemory is false, and
    // changes nothing, when this medium cannot take the state.
    struct Memory {
        bool capture = false;
        bool written = false;
        bool formatted = true;
        int labelSectorBytes = 0, dataSectorBytes = 0, heads = 0, cylinders = 0;
        std::vector<uint8_t> image;
        std::vector<std::vector<int>> deleted;   // cylinder, head, record
        std::map<std::pair<int, int>, DisketteTrack> held;
    };
    Memory memory() const;
    bool restoreMemory(const Memory& m, std::string& why);

    // Open an image, lock it (exclusive when writable, shared when
    // read-only; see host::HostFile::lock) and derive its geometry.  Returns null with a reason
    // rather than throwing, because "that is not a System/36 diskette" is an
    // answer the operator should see, not an emulator failure.
    static std::unique_ptr<DisketteBackend> open(const std::string& path, bool readOnly, std::string& reason);

    // A diskette's size for the operator: always in K, since M would not
    // tell one format from another.
    static std::string sizeText(long long bytes);
    // The size of the diskette in an image that is not inserted, in bytes.
    // Of an ImageDisk capture it is the diskette's, not the file's.  Below
    // zero when the file cannot be read.
    static long long imageBytes(const std::string& path);

    // A data set named by an HDR1 label on the cylinder-0 label track.
    // Extents are CCHRR: two digits of cylinder, one of head, two of record,
    // so 01001 is cylinder 1, head 0, record 1.
    struct DataSet {
        std::string name;
        int cylinder = 0, head = 0, record = 0;            // beginning of extent
        int endCylinder = 0, endHead = 0, endRecord = 0;   // end of extent
        int recordBytes = 0;                               // from the HDR1 PRL code
    };

    // Find a data set by name, walking the HDR1 labels from label-track
    // record 8.  False when there is none, which is an ordinary answer: most
    // volumes in the corpus carry no #IPLBOOT.  The label is 128 bytes
    // wherever it lives (on 5 1/4-inch media it is left-justified in a
    // 256-byte sector), so only the first 128 bytes of the record are read.
    bool findDataSet(const std::string& name, DataSet& out);

    // Read one record.  `record` is the 1-based recorded sector ID.  False
    // when the image is shorter than its geometry declares.  A held track
    // answers with its own record, whose size may not be the geometry's.
    bool readRecord(int cylinder, int head, int record, std::vector<uint8_t>& out);

    // The medium came from an ImageDisk capture, held in memory.
    bool isCapture() const { return capture_; }
    // The record was recorded with a deleted-data mark.  A capture brings
    // its marks.  A flat image has none: at insertion its label cylinder
    // takes them from deletedLabel(), and the mark of a record written since
    // is remembered while the diskette is in the drive.
    bool deletedMark(int cylinder, int head, int record) const;
    // Whether a label-cylinder record read from an image without marks has a
    // deleted-data mark on the diskette: on 8-inch media it starts with the
    // deleted label's EBCDIC 'D' (C4).  The two agree on every
    // label-cylinder record of the 377 ImageDisk captures in the release
    // corpus: 13532 records carry the mark and every one starts with 'D',
    // and no record without the mark does.  The 5 1/4-inch captures record
    // their 'D' labels without the mark, so there no record has one.
    static bool deletedLabel(const DisketteGeometry& g, const std::vector<uint8_t>& record);

    // Write one record.  `count` is the caller's record length, which may be
    // SHORTER than the physical sector: a 128-byte label lives in a 256-byte
    // sector on 5 1/4-inch media.  A short record is read-modify-written so
    // the rest of the sector keeps whatever the medium already had.  False on
    // a read-only medium, a record longer than its sector, or a host I/O
    // failure; `why` says which.  The record takes the data mark
    // `deletedMark` (see deletedMark()).
    bool writeRecord(int cylinder, int head, int record, const uint8_t* src, int count, std::string& why,
                     bool deletedMark = false);

    // The record after (c, h, r) in the volume's linear traversal: head first,
    // then cylinder, which is the order HDR1 extents are written in (57008 is
    // followed by 57101, so the head digit carries).
    bool next(int& cylinder, int& head, int& record) const;

    // Put every record written so far on stable storage; also done when the
    // medium is ejected.  True when there was nothing to do.
    bool sync();

private:
    DisketteBackend(const std::string& path, bool readOnly, std::FILE* f, const DisketteGeometry& g)
        : path_(path), readOnly_(readOnly), file_(f), geometry_(g) {}
    bool reopen(std::string& why);
    // Give the label cylinder of a flat image its marks.
    void markDeletedLabels();
    // The whole image replaced by `bytes`, the file resized to fit.  On a
    // failure the old bytes are put back as far as the host allows.
    bool replaceImage(std::vector<uint8_t> bytes, std::string& why);
    bool readImage(std::vector<uint8_t>& out) const;
    bool writeImageAt(long long at, const uint8_t* bytes, std::size_t count, std::string& why);
    // `t` is what `g` records on (cylinder, head).
    bool fits(const DisketteGeometry& g, int cylinder, int head, const DisketteTrack& t) const;
    // Put `t`'s bytes and marks at (cylinder, head) of `image`.
    static void place(const DisketteGeometry& g, int cylinder, int head, const DisketteTrack& t,
                      std::vector<uint8_t>& image, std::set<std::tuple<int, int, int>>& deleted);
    // Rewrite the image in the held tracks' layout if they are complete.
    bool convertHeld(std::string& why);
    // The volume ID and owner as VOL1 has them now.
    void readLabel();
    // Mount the capture in `bytes`, read from `path`.
    static std::unique_ptr<DisketteBackend> openCapture(const std::string& path, const std::vector<uint8_t>& bytes,
                                                        bool readOnly, std::string& reason);

    std::string path_;
    bool readOnly_;
    std::FILE* file_;
    DisketteGeometry geometry_;
    bool locked_ = false;
    bool dirty_ = false;
    bool formatted_ = true;
    // An ImageDisk capture: the converted image, in memory.  dirty_ then
    // says that it was written.
    bool capture_ = false;
    std::vector<uint8_t> image_;
    // The records with a deleted-data mark, as (cylinder, head, record).
    std::set<std::tuple<int, int, int>> deleted_;
    // Tracks formatted in a layout the image does not have.
    std::map<std::pair<int, int>, DisketteTrack> held_;
};

}  // namespace sim36::storage
