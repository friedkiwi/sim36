#include "Install/ImageDisk.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include <fmt/format.h>

namespace sim36::install {

namespace {

struct Sector {
    bool available = false;
    int kind = 0;
    std::size_t offset = 0;   // full record: offset of the data in the capture
    bool repeated = false;    // compressed record: one byte for the whole sector
    uint8_t fill = 0;
    bool deleted() const { return kind == 3 || kind == 4 || kind == 7 || kind == 8; }
    bool dataError() const { return kind >= 5 && kind <= 8; }
};

struct Track {
    int cylinder = 0, head = 0, size = 0;
    std::map<int, Sector> sectors;
};

int sectorSize(int code)
{
    if (code < 0 || code > 6) return 0;
    return 128 << code;
}

}  // namespace

FlatDiskette ImageDisk::toFlat(const std::vector<uint8_t>& data, bool allowBad)
{
    FlatDiskette out;
    const auto end = std::find(data.begin(), data.end(), uint8_t{0x1A});
    if (end == data.end()) throw ImageDiskError("no 0x1A comment terminator: not an ImageDisk file");
    out.comment.assign(data.begin(), end);
    std::size_t p = static_cast<std::size_t>(end - data.begin()) + 1;
    const std::size_t n = data.size();

    std::vector<Track> tracks;
    while (p < n) {
        if (p + 5 > n) throw ImageDiskError(fmt::format("truncated track header at {}", p));
        const int cylinder = data[p + 1];
        int head = data[p + 2];
        const int count = data[p + 3];
        const int code = data[p + 4];
        p += 5;
        const int size = sectorSize(code);
        if (size == 0) throw ImageDiskError(fmt::format("bad sector-size code {} at {}", code, p));
        const int maps = 1 + ((head & 0x80) ? 1 : 0) + ((head & 0x40) ? 1 : 0);
        if (p + static_cast<std::size_t>(maps * count) > n)
            throw ImageDiskError(fmt::format("cylinder {} head {}: truncated sector map at {} ({} sector(s) declared, "
                                             "{} byte(s) left)", cylinder, head & 0x3F, p, count, n - p));
        std::vector<int> ids(data.begin() + static_cast<std::ptrdiff_t>(p),
                             data.begin() + static_cast<std::ptrdiff_t>(p + static_cast<std::size_t>(count)));
        p += static_cast<std::size_t>(maps * count);
        head &= 0x3F;
        Track t;
        t.cylinder = cylinder;
        t.head = head;
        t.size = size;
        for (int id : ids) {
            if (t.sectors.count(id))
                throw ImageDiskError(fmt::format("cylinder {} head {} records sector id {} twice", cylinder, head, id));
            if (p >= n) throw ImageDiskError(fmt::format("truncated sector record at {}", p));
            Sector s;
            s.kind = data[p++];
            if (s.kind == 0) {
                s.available = false;
            } else if (s.kind == 1 || s.kind == 3 || s.kind == 5 || s.kind == 7) {
                if (p + static_cast<std::size_t>(size) > n)
                    throw ImageDiskError(fmt::format("cylinder {} head {} sector {}: truncated sector data at {}",
                                                     cylinder, head, id, p));
                s.available = true;
                s.offset = p;
                p += static_cast<std::size_t>(size);
            } else if (s.kind >= 2 && s.kind <= 8) {
                if (p >= n)
                    throw ImageDiskError(fmt::format("cylinder {} head {} sector {}: truncated sector data at {}",
                                                     cylinder, head, id, p));
                s.available = true;
                s.repeated = true;
                s.fill = data[p++];
            } else {
                throw ImageDiskError(fmt::format("unknown sector record type {} at {}", s.kind, p - 1));
            }
            t.sectors[id] = s;
        }
        tracks.push_back(std::move(t));
    }

    // One complete cylinder/head grid.
    if (tracks.empty()) throw ImageDiskError("the capture holds no tracks");
    std::set<std::pair<int, int>> seen;
    std::set<int> cylinders, heads;
    for (const Track& t : tracks) {
        if (!seen.insert({t.cylinder, t.head}).second)
            throw ImageDiskError(fmt::format("cylinder {} head {} appears twice", t.cylinder, t.head));
        cylinders.insert(t.cylinder);
        heads.insert(t.head);
    }
    const int last = *cylinders.rbegin();
    for (int c = 0; c <= last; ++c)
        if (!cylinders.count(c)) throw ImageDiskError(fmt::format("cylinders are not contiguous from 0: missing {}", c));
    for (int c = 0; c <= last; ++c)
        for (int h : heads)
            if (!seen.count({c, h}))
                throw ImageDiskError(fmt::format("cylinder {} head {} is missing (other cylinders have head {})", c, h, h));

    std::sort(tracks.begin(), tracks.end(), [](const Track& a, const Track& b) {
        return a.cylinder != b.cylinder ? a.cylinder < b.cylinder : a.head < b.head;
    });
    out.tracks = static_cast<int>(tracks.size());
    for (const Track& t : tracks) {
        if (t.sectors.empty()) continue;
        int expect = 1;
        for (const auto& entry : t.sectors) {
            if (entry.first != expect++) {
                std::string list;
                for (const auto& e : t.sectors) list += (list.empty() ? "" : ", ") + std::to_string(e.first);
                throw ImageDiskError(fmt::format("cylinder {} head {} has sector ids [{}], not 1..{}", t.cylinder,
                                                 t.head, list, t.sectors.size()));
            }
        }
        for (const auto& entry : t.sectors) {
            const int id = entry.first;
            const Sector& s = entry.second;
            if (!s.available) {
                if (!allowBad)
                    throw ImageDiskError(fmt::format("cylinder {} head {} sector {} is unreadable", t.cylinder, t.head, id));
                out.badSectors.push_back(fmt::format("{}/{}/{} unreadable - zero filled", t.cylinder, t.head, id));
                out.image.insert(out.image.end(), static_cast<std::size_t>(t.size), uint8_t{0});
                continue;
            }
            if (s.dataError()) {
                if (!allowBad)
                    throw ImageDiskError(fmt::format("cylinder {} head {} sector {} was read with a data error "
                                                     "(record type {})", t.cylinder, t.head, id, s.kind));
                out.badSectors.push_back(fmt::format("{}/{}/{} data error - kept as read", t.cylinder, t.head, id));
            }
            if (s.deleted()) out.deletedData.push_back({t.cylinder, t.head, id});
            if (s.repeated)
                out.image.insert(out.image.end(), static_cast<std::size_t>(t.size), s.fill);
            else
                out.image.insert(out.image.end(), data.begin() + static_cast<std::ptrdiff_t>(s.offset),
                                 data.begin() + static_cast<std::ptrdiff_t>(s.offset + static_cast<std::size_t>(t.size)));
        }
    }
    return out;
}

std::vector<uint8_t> ImageDisk::fromTracks(const std::string& comment, const std::vector<ImageDiskTrack>& tracks)
{
    constexpr uint8_t kFm500 = 0, kMfm500 = 3;
    constexpr uint8_t kCylinderMap = 0x80, kHeadMap = 0x40;
    std::vector<uint8_t> out(comment.begin(), comment.end());
    out.push_back(0x1A);
    for (const ImageDiskTrack& t : tracks) {
        const std::size_t size = t.sectors.empty() ? 128 : t.sectors.front().data.size();
        int code = 0;
        while (code < 6 && static_cast<std::size_t>(sectorSize(code)) < size) ++code;
        bool cylinders = false, heads = false;
        for (const ImageDiskTrack::Sector& s : t.sectors) {
            if (s.data.size() != size || static_cast<std::size_t>(sectorSize(code)) != size)
                throw ImageDiskError(fmt::format("cylinder {} head {} mixes sector sizes", t.cylinder, t.head));
            cylinders |= s.cylinder != t.cylinder;
            heads |= s.head != t.head;
        }
        out.push_back(t.mfm ? kMfm500 : kFm500);
        out.push_back(static_cast<uint8_t>(t.cylinder));
        out.push_back(static_cast<uint8_t>(t.head | (cylinders ? kCylinderMap : 0) | (heads ? kHeadMap : 0)));
        out.push_back(static_cast<uint8_t>(t.sectors.size()));
        out.push_back(static_cast<uint8_t>(code));
        for (const auto& s : t.sectors) out.push_back(static_cast<uint8_t>(s.record));
        if (cylinders)
            for (const auto& s : t.sectors) out.push_back(static_cast<uint8_t>(s.cylinder));
        if (heads)
            for (const auto& s : t.sectors) out.push_back(static_cast<uint8_t>(s.head));
        for (const auto& s : t.sectors) {
            const bool repeated = std::all_of(s.data.begin(), s.data.end(), [&s](uint8_t b) { return b == s.data.front(); });
            out.push_back(static_cast<uint8_t>((s.deleted ? 3 : 1) + (repeated ? 1 : 0)));
            if (repeated) out.push_back(s.data.front());
            else out.insert(out.end(), s.data.begin(), s.data.end());
        }
    }
    return out;
}

}  // namespace sim36::install
