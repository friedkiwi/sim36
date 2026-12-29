#include "Storage/DisketteBackend.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <system_error>

#include <fmt/format.h>

#include "Host/HostFile.h"
#include "Install/ImageDisk.h"
#include "Storage/DiskBackend.h"
#include "Storage/Ebcdic.h"

namespace sim36::storage {

using host::HostFile;

namespace {

const uint8_t kVol1[4] = {0xE5, 0xD6, 0xD3, 0xF1};   // EBCDIC "VOL1"

bool match(const std::vector<uint8_t>& b, std::size_t at, const uint8_t* want, std::size_t n)
{
    for (std::size_t i = 0; i < n; i++)
        if (b[at + i] != want[i]) return false;
    return true;
}

std::string trimEnd(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    return s;
}

std::string ebcdic(const std::vector<uint8_t>& b, std::size_t at, std::size_t len)
{
    if (at + len > b.size()) return "";
    return trimEnd(Ebcdic::toAscii(b.data() + at, len));
}

// Two-digit or one-digit decimal fields of an extent; false on anything
// that is not a digit.
bool parseDigits(const std::string& s, std::size_t at, std::size_t len, int& v)
{
    v = 0;
    if (at + len > s.size()) return false;
    for (std::size_t i = 0; i < len; i++) {
        char c = s[at + i];
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    return true;
}

// HDR1 field offsets within the 128-byte label record.
constexpr int kHdr1First = 8;   // first label-track record that can be a HDR1
constexpr std::size_t kHdr1NameAt = 5, kHdr1NameLen = 17;
constexpr std::size_t kHdr1BoeAt = 28, kHdr1PrlAt = 33, kHdr1EoeAt = 34, kHdr1ExtentLen = 5;

bool parseExtent(const std::string& s, std::size_t at, int& c, int& h, int& r)
{
    c = h = r = 0;
    if (at + kHdr1ExtentLen > s.size()) return false;
    return parseDigits(s, at, 2, c) && parseDigits(s, at + 2, 1, h) && parseDigits(s, at + 3, 2, r);
}

std::string trim(const std::string& s)
{
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
    return s.substr(a, b - a);
}

}  // namespace

long long DisketteGeometry::trackOffset(int cylinder, int head) const
{
    long long at = 0;
    if (cylinder > 0) {
        at = cylinderZeroBytes();
        at += static_cast<long long>(cylinder - 1) * heads_ * dataTrackBytes();
    }
    for (int h = 0; h < head; h++) at += trackBytes(cylinder, h);
    return at;
}

bool DisketteGeometry::sequentialToRecord(int ss, int& cylinder, int& head, int& record) const
{
    cylinder = head = record = 0;
    if (ss < 1) return false;
    int perTrack = dataSectorsPerTrack_;
    int perCylinder = perTrack * heads_;
    int zero = ss - 1;
    cylinder = 1 + zero / perCylinder;
    int within = zero % perCylinder;
    head = within / perTrack;
    record = within % perTrack + 1;
    return cylinder <= lastSequentialCylinder();
}

bool DisketteGeometry::tryProbe(const std::vector<uint8_t>& labelTrack, long long length, DisketteGeometry& g,
                                std::string& reason)
{
    int labelSectorBytes = 0;
    std::size_t at = 0;
    for (int candidate : {128, 256}) {
        std::size_t probe = static_cast<std::size_t>((kVolumeLabelSector - 1) * candidate);
        if (probe + 128 > labelTrack.size()) continue;
        if (!match(labelTrack, probe, kVol1, 4)) continue;
        labelSectorBytes = candidate;
        at = probe;
        break;
    }
    if (labelSectorBytes == 0) {
        reason = fmt::format("no EBCDIC VOL1 (E5 D6 D3 F1) at label sector {} - neither at 6 x 128 ({:06X}) nor at 6 x 256 "
                             "({:06X}). This is not System/36 diskette media; the PC-DOS diskettes in the media corpus "
                             "identify themselves exactly this way.",
                             kVolumeLabelSector, 6 * 128, 6 * 256);
        return false;
    }

    uint8_t prl = labelTrack[at + kVolumeLabelPrlOffset];
    int dataSectorBytes;
    switch (prl) {
        case 0xF3: dataSectorBytes = 1024; break;
        case 0xF2: dataSectorBytes = 512; break;
        case 0xF1: dataSectorBytes = 256; break;
        case 0x40: dataSectorBytes = 128; break;   // EBCDIC blank: the 3740 default
        default:
            reason = fmt::format("VOL1+{} is {:02X}, which is not a physical record length code. The code is EBCDIC: F3 = "
                                 "1024, F2 = 512, F1 = 256, and blank (40) = 128",
                                 kVolumeLabelPrlOffset, prl);
            return false;
    }

    // Sidedness is NOT arithmetic.  A 256 256-byte Diskette 1 divides evenly
    // under both the one-sided and the two-sided parse (76 and 37 cylinders
    // respectively), so the length cannot break the tie.  What breaks it is
    // the format: a volume declaring 128-byte data sectors IS the 3740
    // "Diskette 1", which is single-sided FM by definition.  512-byte data
    // sectors are the one size both media carry (2D 15 x 512 two-sided,
    // Diskette 1 8 x 512 one-sided, the layout INIT FORMAT2 gives a Diskette
    // 1); the two-sided reading comes first and the one-sided one is taken
    // only when the length fits it and not the other.
    int heads = dataSectorBytes == 128 ? 1 : 2;
    int spt = sectorsPerTrackFor(dataSectorBytes, heads);

    DisketteGeometry probeGeometry;
    probeGeometry.labelSectorBytes_ = labelSectorBytes;
    probeGeometry.dataSectorBytes_ = dataSectorBytes;
    probeGeometry.dataSectorsPerTrack_ = spt;
    probeGeometry.heads_ = heads;
    probeGeometry.cylinders_ = 1;
    probeGeometry.volumeId_ = ebcdic(labelTrack, at + 4, 6);
    probeGeometry.ownerId_ = ebcdic(labelTrack, at + 37, 14);

    auto fits = [length](const DisketteGeometry& candidate) {
        long long rest = length - candidate.cylinderZeroBytes();
        long long perCylinder = static_cast<long long>(candidate.heads_) * candidate.dataTrackBytes();
        return rest >= 0 && rest % perCylinder == 0;
    };
    if (dataSectorBytes == 512 && !fits(probeGeometry)) {
        DisketteGeometry oneSided = probeGeometry;
        oneSided.heads_ = 1;
        oneSided.dataSectorsPerTrack_ = sectorsPerTrackFor(512, 1);
        if (fits(oneSided)) probeGeometry = oneSided;
    }
    heads = probeGeometry.heads_;
    spt = probeGeometry.dataSectorsPerTrack_;

    long long rest = length - probeGeometry.cylinderZeroBytes();
    long long perCylinder = static_cast<long long>(heads) * probeGeometry.dataTrackBytes();
    if (rest < 0 || rest % perCylinder != 0) {
        reason = fmt::format("the image is {} bytes: {} for cylinder 0 ({} x {} B label track{}) leaves {}, which is not a "
                             "whole number of {}-byte cylinders ({} head(s) x {} x {} B). Either the image is truncated or "
                             "it is not a physical sector image in C/H/S order - see `tools/s36dskt.py --export`",
                             length, probeGeometry.cylinderZeroBytes(), kLabelSectorsPerTrack, labelSectorBytes,
                             heads > 1 ? " plus a 26 x 256 B head 1" : ", one-sided", rest, perCylinder, heads, spt,
                             dataSectorBytes);
        return false;
    }

    probeGeometry.cylinders_ = 1 + static_cast<int>(rest / perCylinder);
    g = probeGeometry;
    reason.clear();
    return true;
}

int DisketteGeometry::sectorsPerTrackFor(int dataSectorBytes, int heads)
{
    if (heads == 2) {
        switch (dataSectorBytes) {
            case 1024: return 8;
            case 512: return 15;
            case 256: return 26;
            default: return 0;
        }
    }
    if (heads == 1) {
        switch (dataSectorBytes) {
            case 512: return 8;
            case 128: return 26;
            default: return 0;
        }
    }
    return 0;
}

bool DisketteGeometry::forLayout(int labelSectorBytes, int dataSectorBytes, int heads, DisketteGeometry& g)
{
    int spt = sectorsPerTrackFor(dataSectorBytes, heads);
    if (spt == 0 || (labelSectorBytes != 128 && labelSectorBytes != 256)) return false;
    DisketteGeometry out;
    out.labelSectorBytes_ = labelSectorBytes;
    out.dataSectorBytes_ = dataSectorBytes;
    out.dataSectorsPerTrack_ = spt;
    out.heads_ = heads;
    out.cylinders_ = kCylinders;
    g = out;
    return true;
}

std::vector<DisketteGeometry> DisketteGeometry::knownLayouts()
{
    std::vector<DisketteGeometry> out;
    for (int label : {128, 256}) {
        for (int heads : {2, 1}) {
            for (int bytes : {1024, 512, 256, 128}) {
                DisketteGeometry g;
                if (forLayout(label, bytes, heads, g)) out.push_back(g);
            }
        }
    }
    return out;
}

bool DisketteGeometry::fromLength(long long length, DisketteGeometry& g)
{
    for (const DisketteGeometry& candidate : knownLayouts()) {
        if (candidate.totalBytes() == length) {
            g = candidate;
            return true;
        }
    }
    return false;
}

std::string DisketteGeometry::toString() const
{
    return fmt::format("{} cylinders x {} head(s); label track {} x {} B, data {} x {} B; {}-inch; {} bytes", cylinders_,
                       heads_, kLabelSectorsPerTrack, labelSectorBytes_, dataSectorsPerTrack_, dataSectorBytes_,
                       isEightInch() ? "8" : "5 1/4", totalBytes());
}

DisketteBackend::~DisketteBackend()
{
    if (file_ == nullptr) return;
    sync();
    if (locked_) HostFile::unlock(file_);
    std::fclose(file_);
}

int DisketteTrack::find(const DisketteSectorId& id) const
{
    const auto at = std::find(ids.begin(), ids.end(), id);
    return at == ids.end() ? -1 : static_cast<int>(at - ids.begin());
}

bool DisketteBackend::sync()
{
    if (!dirty_ || file_ == nullptr) return true;
    if (!HostFile::sync(file_)) return false;
    dirty_ = false;
    return true;
}

std::unique_ptr<DisketteBackend> DisketteBackend::openCapture(const std::string& path, const std::vector<uint8_t>& bytes,
                                                              bool readOnly, std::string& reason)
{
    install::FlatDiskette flat;
    try {
        flat = install::ImageDisk::toFlat(bytes, false);
    } catch (const install::ImageDiskError& e) {
        reason = fmt::format("an ImageDisk capture SIM/36 cannot use: {}", e.what());
        return nullptr;
    }
    DisketteGeometry g;
    const std::size_t probe = std::min<std::size_t>(flat.image.size(), DisketteGeometry::kLabelSectorsPerTrack * 256);
    const std::vector<uint8_t> head(flat.image.begin(), flat.image.begin() + static_cast<std::ptrdiff_t>(probe));
    const auto length = static_cast<long long>(flat.image.size());
    if (!DisketteGeometry::tryProbe(head, length, g, reason) && !DisketteGeometry::fromLength(length, g)) return nullptr;
    reason.clear();
    std::unique_ptr<DisketteBackend> medium(new DisketteBackend(path, readOnly, nullptr, g));
    medium->capture_ = true;
    medium->image_ = std::move(flat.image);
    for (const auto& d : flat.deletedData) medium->deleted_.insert({d.cylinder, d.head, d.record});
    return medium;
}

bool DisketteBackend::deletedMark(int cylinder, int head, int record) const
{
    if (const DisketteTrack* t = heldTrack(cylinder, head)) {
        for (std::size_t k = 0; k < t->ids.size(); ++k)
            if (t->ids[k].r == record) return t->deleted[k];
        return false;
    }
    return deleted_.count({cylinder, head, record}) != 0;
}

std::string DisketteBackend::sizeText(long long bytes) { return fmt::format("{}K", bytes / 1024); }

long long DisketteBackend::imageBytes(const std::string& path)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return -1;
    char sig[4] = {};
    const bool imd = std::fread(sig, 1, 4, f) == 4 && std::memcmp(sig, "IMD ", 4) == 0;
    const long long length = std::fseek(f, 0, SEEK_END) == 0 ? std::ftell(f) : -1;
    std::fclose(f);
    if (imd) {
        std::string reason;
        if (const auto d = open(path, true, reason)) return d->geometry().totalBytes();
    }
    return length;
}

std::unique_ptr<DisketteBackend> DisketteBackend::open(const std::string& path, bool readOnly, std::string& reason)
{
    {
        // An ImageDisk capture is read whole and mounted from memory; the
        // file itself is never written (see the header).
        std::FILE* probe = std::fopen(path.c_str(), "rb");
        if (probe != nullptr) {
            char sig[4] = {};
            const bool imd = std::fread(sig, 1, 4, probe) == 4 && std::memcmp(sig, "IMD ", 4) == 0;
            std::vector<uint8_t> bytes;
            if (imd) {
                std::rewind(probe);
                std::vector<uint8_t> chunk(64 * 1024);
                for (;;) {
                    const std::size_t n = std::fread(chunk.data(), 1, chunk.size(), probe);
                    if (n == 0) break;
                    bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n));
                }
            }
            std::fclose(probe);
            if (imd) return openCapture(path, bytes, readOnly, reason);
        }
    }
    std::FILE* f = std::fopen(path.c_str(), readOnly ? "rb" : "r+b");
    if (f == nullptr) {
        reason = std::strerror(errno);
        return nullptr;
    }
    // The same lock a fixed-disk image takes: exclusive when the drive may
    // write the medium, shared when it only reads it.
    std::string why;
    const HostFile::LockResult lock = HostFile::lock(f, !readOnly, why);
    if (lock == HostFile::LockResult::Held) {
        reason = readOnly ? fmt::format("it is inserted read-write in another drive or emulator ({})", why)
                          : fmt::format("it is already inserted in this drive (eject it first) or in another emulator ({}). Two writers "
                                        "corrupt the medium; insert it read-only or use a private copy", why);
        std::fclose(f);
        return nullptr;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        reason = std::strerror(errno);
        std::fclose(f);
        return nullptr;
    }
    long long length = std::ftell(f);
    std::rewind(f);

    // Enough to hold label sector 7 under either candidate sector size, and
    // nothing more: the probe must not depend on anything past the label
    // track.
    long long want = std::min<long long>(length, DisketteGeometry::kLabelSectorsPerTrack * 256);
    std::vector<uint8_t> head(static_cast<std::size_t>(want));
    std::size_t got = 0;
    while (got < head.size()) {
        std::size_t n = std::fread(head.data() + got, 1, head.size() - got, f);
        if (n == 0) break;
        got += n;
    }
    head.resize(got);

    DisketteGeometry g;
    bool formatted = true;
    if (!DisketteGeometry::tryProbe(head, length, g, reason)) {
        // No VOL1.  A known layout's length still identifies the medium: all
        // zero is a diskette that was never formatted, anything else one
        // whose label has not been written yet.  Any other length is not
        // System/36 media, and the probe's reason says why.
        bool known = DisketteGeometry::fromLength(length, g);
        if (known) {
            formatted = false;
            std::vector<uint8_t> chunk(64 * 1024);
            std::rewind(f);
            for (;;) {
                std::size_t n = std::fread(chunk.data(), 1, chunk.size(), f);
                if (n == 0) break;
                if (std::any_of(chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n),
                                [](uint8_t b) { return b != 0; })) {
                    formatted = true;
                    break;
                }
            }
            std::rewind(f);
        }
        if (!known) {
            if (lock == HostFile::LockResult::Locked) HostFile::unlock(f);
            std::fclose(f);
            return nullptr;
        }
    }
    reason.clear();
    std::unique_ptr<DisketteBackend> medium(new DisketteBackend(path, readOnly, f, g));
    medium->locked_ = lock == HostFile::LockResult::Locked;
    medium->formatted_ = formatted;
    return medium;
}

bool DisketteBackend::findDataSet(const std::string& name, DataSet& out)
{
    std::string want = trim(name);
    for (int r = kHdr1First; r <= DisketteGeometry::kLabelSectorsPerTrack; r++) {
        std::vector<uint8_t> rec;
        if (!readRecord(0, 0, r, rec)) break;
        std::string label = Ebcdic::toAscii(rec.data(), std::min<std::size_t>(128, rec.size()));
        if (label.compare(0, 4, "HDR1") != 0) continue;
        if (label.size() < kHdr1NameAt + kHdr1NameLen) continue;
        if (trim(label.substr(kHdr1NameAt, kHdr1NameLen)) != want) continue;

        DataSet d;
        d.name = want;
        if (!parseExtent(label, kHdr1BoeAt, d.cylinder, d.head, d.record)) return false;
        if (!parseExtent(label, kHdr1EoeAt, d.endCylinder, d.endHead, d.endRecord)) return false;
        if (label.size() <= kHdr1PrlAt) return false;
        switch (label[kHdr1PrlAt]) {
            case '0': d.recordBytes = 128; break;
            case '1': d.recordBytes = 256; break;
            case '2': d.recordBytes = 512; break;
            case '3': d.recordBytes = 1024; break;
            default: return false;
        }
        out = d;
        return true;
    }
    return false;
}

bool DisketteBackend::readRecord(int cylinder, int head, int record, std::vector<uint8_t>& out)
{
    if (const DisketteTrack* t = heldTrack(cylinder, head)) {
        for (std::size_t k = 0; k < t->ids.size(); ++k)
            if (t->ids[k].r == record) {
                out = t->data[k];
                return true;
            }
        return false;
    }
    if (!formatted_) return false;
    int size = geometry_.trackSectorBytes(cylinder, head);
    out.assign(static_cast<std::size_t>(size), 0);
    if (capture_) {
        const long long at = geometry_.recordOffset(cylinder, head, record);
        if (at < 0 || at + size > static_cast<long long>(image_.size())) return false;
        std::copy_n(image_.begin() + static_cast<std::ptrdiff_t>(at), size, out.begin());
        return true;
    }
    if (std::fseek(file_, static_cast<long>(geometry_.recordOffset(cylinder, head, record)), SEEK_SET) != 0) return false;
    std::size_t got = 0;
    while (got < out.size()) {
        std::size_t n = std::fread(out.data() + got, 1, out.size() - got, file_);
        if (n == 0) return false;
        got += n;
    }
    return true;
}

bool DisketteBackend::writeRecord(int cylinder, int head, int record, const uint8_t* src, int count, std::string& why,
                                  bool deletedMark)
{
    if (readOnly_) {
        why = "the diskette is read-only";
        return false;
    }
    if (!formatted_) {
        why = "the diskette is not formatted: no sector has an ID to find";
        return false;
    }
    int size = geometry_.trackSectorBytes(cylinder, head);
    if (count > size) {
        why = fmt::format("record length {} is longer than the {}-byte sector that holds it (cylinder {}, head {})",
                          count, size, cylinder, head);
        return false;
    }
    std::vector<uint8_t> sector;
    const uint8_t* bytes = src;
    if (count != size) {
        if (!readRecord(cylinder, head, record, sector)) {
            why = "the image is shorter than its geometry declares";
            return false;
        }
        std::memcpy(sector.data(), src, static_cast<std::size_t>(count));
        bytes = sector.data();
    }
    if (!writeImageAt(geometry_.recordOffset(cylinder, head, record), bytes, static_cast<std::size_t>(size), why)) return false;
    if (deletedMark) deleted_.insert({cylinder, head, record});
    else deleted_.erase({cylinder, head, record});
    if (cylinder == 0 && head == 0 && record == DisketteGeometry::kVolumeLabelSector) readLabel();
    return true;
}

bool DisketteBackend::writeImageAt(long long at, const uint8_t* bytes, std::size_t count, std::string& why)
{
    if (capture_) {
        if (at < 0 || at + static_cast<long long>(count) > static_cast<long long>(image_.size())) {
            why = "the image is shorter than its geometry declares";
            return false;
        }
        std::copy_n(bytes, count, image_.begin() + static_cast<std::ptrdiff_t>(at));
        dirty_ = true;
        why.clear();
        return true;
    }
    if (!HostFile::seek(file_, at) || std::fwrite(bytes, 1, count, file_) != count) {
        why = std::strerror(errno);
        return false;
    }
    dirty_ = true;
    if (std::fflush(file_) != 0) {
        why = std::strerror(errno);
        return false;
    }
    why.clear();
    return true;
}

bool DisketteBackend::reopen(std::string& why)
{
    file_ = std::fopen(path_.c_str(), "r+b");
    if (file_ == nullptr) {
        why = fmt::format("cannot reopen the image: {}", std::strerror(errno));
        return false;
    }
    std::string lockWhy;
    locked_ = HostFile::lock(file_, true, lockWhy) == HostFile::LockResult::Locked;
    return true;
}

bool DisketteBackend::readImage(std::vector<uint8_t>& out) const
{
    if (capture_) {
        out = image_;
        return true;
    }
    const long long length = HostFile::length(file_);
    if (length < 0 || !HostFile::seek(file_, 0)) return false;
    out.resize(static_cast<std::size_t>(length));
    return std::fread(out.data(), 1, out.size(), file_) == out.size();
}

bool DisketteBackend::replaceImage(std::vector<uint8_t> bytes, std::string& why)
{
    if (capture_) {
        image_ = std::move(bytes);
        dirty_ = true;
        why.clear();
        return true;
    }
    std::vector<uint8_t> old;
    if (!readImage(old)) {
        why = "cannot read the image";
        return false;
    }
    if (!writeImageAt(0, bytes.data(), bytes.size(), why) || !sync()) {
        if (why.empty()) why = "cannot flush the image";
        std::string ignored;
        writeImageAt(0, old.data(), old.size(), ignored);
        std::error_code cut;
        if (HostFile::length(file_) > static_cast<long long>(old.size())) std::filesystem::resize_file(path_, old.size(), cut);
        return false;
    }
    if (old.size() <= bytes.size()) return true;
    // A smaller layout: the bytes past its end would make the image
    // unreadable on the next mount, so the file is cut to the new length.
    // The image is closed for the resize (a host may refuse to shorten a
    // file another handle holds) and reopened and relocked.
    if (locked_) HostFile::unlock(file_);
    std::fclose(file_);
    file_ = nullptr;
    std::error_code ec;
    std::filesystem::resize_file(path_, static_cast<std::uintmax_t>(bytes.size()), ec);
    if (!reopen(why)) return false;
    if (ec) {
        why = fmt::format("cannot shorten the image to {} bytes: {}", bytes.size(), ec.message());
        std::string ignored;
        writeImageAt(0, old.data(), old.size(), ignored);
        return false;
    }
    return true;
}

bool DisketteBackend::reformat(const DisketteGeometry& g, std::string& why)
{
    if (readOnly_) {
        why = "the diskette is read-only";
        return false;
    }
    if (!replaceImage(std::vector<uint8_t>(static_cast<std::size_t>(g.totalBytes()), DisketteGeometry::kFormatFill), why))
        return false;
    deleted_.clear();
    held_.clear();
    geometry_ = g;
    formatted_ = true;
    why.clear();
    return true;
}

const DisketteTrack* DisketteBackend::heldTrack(int cylinder, int head) const
{
    const auto t = held_.find({cylinder, head});
    return t == held_.end() ? nullptr : &t->second;
}

std::optional<bool> DisketteBackend::doubleDensity(int cylinder, int head) const
{
    if (!geometry_.isEightInch()) return std::nullopt;
    if (cylinder == 0 && head == 0) return false;
    return geometry_.trackSectorBytes(cylinder, head) > 128;
}

bool DisketteBackend::fits(const DisketteGeometry& g, int cylinder, int head, const DisketteTrack& t) const
{
    if (cylinder < 0 || cylinder >= g.cylinders() || head < 0 || head >= g.heads()) return false;
    const int sectors = g.trackSectors(cylinder, head);
    const int bytes = g.trackSectorBytes(cylinder, head);
    // 5.25-inch S/36 diskettes are MFM throughout (ASSUMED: doubleDensity
    // has no answer for them).
    const bool mfm = !g.isEightInch() || (!(cylinder == 0 && head == 0) && bytes > 128);
    if (t.mfm != mfm || static_cast<int>(t.ids.size()) != sectors) return false;
    // Records 1..n, in any order round the track.
    std::set<int> records;
    for (const DisketteSectorId& id : t.ids) {
        if (id.c != cylinder || id.h != head || id.n > 7 || (128 << id.n) != bytes) return false;
        if (id.r < 1 || id.r > sectors || !records.insert(id.r).second) return false;
    }
    return true;
}

void DisketteBackend::place(const DisketteGeometry& g, int cylinder, int head, const DisketteTrack& t,
                            std::vector<uint8_t>& image, std::set<std::tuple<int, int, int>>& deleted)
{
    for (std::size_t k = 0; k < t.ids.size(); ++k) {
        const int record = t.ids[k].r;
        std::copy(t.data[k].begin(), t.data[k].end(),
                  image.begin() + static_cast<std::ptrdiff_t>(g.recordOffset(cylinder, head, record)));
        if (t.deleted[k]) deleted.insert({cylinder, head, record});
        else deleted.erase({cylinder, head, record});
    }
}

bool DisketteBackend::formatTrack(int cylinder, int head, DisketteTrack track, std::string& why)
{
    why.clear();
    if (readOnly_) {
        why = "the diskette is read-only";
        return false;
    }
    if (formatted_ && fits(geometry_, cylinder, head, track)) {
        std::vector<uint8_t> bytes;
        const auto size = static_cast<std::size_t>(geometry_.trackSectorBytes(cylinder, head));
        bytes.resize(size * track.ids.size());
        for (std::size_t k = 0; k < track.ids.size(); ++k)
            std::copy(track.data[k].begin(), track.data[k].end(),
                      bytes.begin() + static_cast<std::ptrdiff_t>(size * static_cast<std::size_t>(track.ids[k].r - 1)));
        if (!writeImageAt(geometry_.trackOffset(cylinder, head), bytes.data(), bytes.size(), why)) {
            held_[{cylinder, head}] = std::move(track);
            return false;
        }
        for (std::size_t k = 0; k < track.ids.size(); ++k) {
            if (track.deleted[k]) deleted_.insert({cylinder, head, track.ids[k].r});
            else deleted_.erase({cylinder, head, track.ids[k].r});
        }
        held_.erase({cylinder, head});
        if (cylinder == 0 && head == 0) readLabel();
        return true;
    }
    held_[{cylinder, head}] = std::move(track);
    return convertHeld(why);
}

bool DisketteBackend::writeHeld(int cylinder, int head, const DisketteSectorId& id, const uint8_t* data, std::size_t length,
                                bool deletedMark)
{
    const auto t = held_.find({cylinder, head});
    if (readOnly_ || t == held_.end()) return false;
    const int k = t->second.find(id);
    if (k < 0) return false;
    std::vector<uint8_t>& field = t->second.data[static_cast<std::size_t>(k)];
    std::copy_n(data, std::min(length, field.size()), field.begin());
    t->second.deleted[static_cast<std::size_t>(k)] = deletedMark;
    return true;
}

bool DisketteBackend::convertHeld(std::string& why)
{
    const DisketteTrack* first = heldTrack(1, 0);
    if (geometry_.cylinders() != DisketteGeometry::kCylinders || first == nullptr || first->ids.empty()) return true;
    DisketteGeometry g;
    if (first->ids[0].n > 7 ||
        !DisketteGeometry::forLayout(geometry_.labelSectorBytes(), 128 << first->ids[0].n, geometry_.heads(), g))
        return true;
    // Every primary track has to be there.  Whatever else is held has to be
    // the layout's too, and a diskette that was never formatted has no
    // cylinder 0 to carry over.
    for (int c = 0; c <= g.lastSequentialCylinder(); ++c)
        for (int h = 0; h < g.heads(); ++h)
            if ((c > 0 || !formatted_) && heldTrack(c, h) == nullptr) return true;
    for (const auto& [at, t] : held_)
        if (!fits(g, at.first, at.second, t)) return true;

    std::vector<uint8_t> image(static_cast<std::size_t>(g.totalBytes()), DisketteGeometry::kFormatFill);
    std::set<std::tuple<int, int, int>> deleted;
    if (formatted_) {
        std::vector<uint8_t> old;
        const auto zero = static_cast<std::size_t>(g.cylinderZeroBytes());   // the same in every layout of one medium
        if (!readImage(old) || old.size() < zero) {
            why = "cannot read the image";
            return false;
        }
        std::copy_n(old.begin(), zero, image.begin());
        for (const auto& d : deleted_)
            if (std::get<0>(d) == 0) deleted.insert(d);
    }
    for (const auto& [at, t] : held_) place(g, at.first, at.second, t, image, deleted);
    if (!replaceImage(std::move(image), why)) return false;
    geometry_ = g;
    deleted_ = std::move(deleted);
    held_.clear();
    formatted_ = true;
    readLabel();
    return true;
}

void DisketteBackend::readLabel()
{
    geometry_.volumeId_.clear();
    geometry_.ownerId_.clear();
    std::vector<uint8_t> label;
    if (!readRecord(0, 0, DisketteGeometry::kVolumeLabelSector, label) || label.size() < 128 || !match(label, 0, kVol1, 4)) return;
    geometry_.volumeId_ = ebcdic(label, 4, 6);
    geometry_.ownerId_ = ebcdic(label, 37, 14);
}

DisketteBackend::Memory DisketteBackend::memory() const
{
    Memory m;
    m.capture = capture_;
    m.written = capture_ && dirty_;
    m.formatted = formatted_;
    m.labelSectorBytes = geometry_.labelSectorBytes();
    m.dataSectorBytes = geometry_.dataSectorBytes();
    m.heads = geometry_.heads();
    m.cylinders = geometry_.cylinders();
    if (capture_) m.image = image_;
    for (const auto& [c, h, r] : deleted_) m.deleted.push_back({c, h, r});
    m.held = held_;
    return m;
}

bool DisketteBackend::restoreMemory(const Memory& m, std::string& why)
{
    if (m.capture != capture_) {
        why = m.capture ? "the diskette was an ImageDisk capture" : "the diskette was a flat image";
        return false;
    }
    if (readOnly_ && (m.written || !m.held.empty())) {
        why = "the diskette was written and is read-only now";
        return false;
    }
    DisketteGeometry g = geometry_;
    if (m.labelSectorBytes != g.labelSectorBytes() || m.dataSectorBytes != g.dataSectorBytes() || m.heads != g.heads() ||
        m.cylinders != g.cylinders()) {
        // Only a capture's layout is the checkpoint's to set, and only a
        // whole-diskette format changes one.
        if (!capture_ || !DisketteGeometry::forLayout(m.labelSectorBytes, m.dataSectorBytes, m.heads, g) ||
            m.cylinders != g.cylinders()) {
            why = "the diskette's layout differs";
            return false;
        }
    }
    if (capture_ && static_cast<long long>(m.image.size()) != g.totalBytes()) {
        why = "the diskette's length differs";
        return false;
    }
    for (const auto& d : m.deleted)
        if (d.size() != 3) {
            why = "a deleted-data mark without an address";
            return false;
        }
    for (const auto& [at, t] : m.held)
        if (t.data.size() != t.ids.size() || t.deleted.size() != t.ids.size()) {
            why = "a held track with parts missing";
            return false;
        }
    if (capture_) {
        geometry_ = g;
        image_ = m.image;
        dirty_ = m.written;
        formatted_ = m.formatted;
    }
    deleted_.clear();
    for (const auto& d : m.deleted) deleted_.insert({d[0], d[1], d[2]});
    held_ = m.held;
    readLabel();
    return true;
}

bool DisketteBackend::next(int& cylinder, int& head, int& record) const
{
    record++;
    if (record <= geometry_.trackSectors(cylinder, head)) return true;
    record = 1;
    head++;
    if (head < geometry_.heads()) return true;
    head = 0;
    cylinder++;
    return cylinder < geometry_.cylinders();
}

}  // namespace sim36::storage
