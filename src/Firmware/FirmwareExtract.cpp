#include "Firmware/FirmwareExtract.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#include <fmt/format.h>

#include "Install/ImageDisk.h"
#include "Install/ZipArchive.h"

namespace sim36::firmware {

namespace {

unsigned le16(const std::vector<uint8_t>& b, std::size_t at)
{
    return static_cast<unsigned>(b[at]) | static_cast<unsigned>(b[at + 1]) << 8;
}

uint32_t le32(const std::vector<uint8_t>& b, std::size_t at)
{
    return static_cast<uint32_t>(le16(b, at)) | static_cast<uint32_t>(le16(b, at + 2)) << 16;
}

bool powerOfTwo(unsigned v) { return v != 0 && (v & (v - 1)) == 0; }

std::string upper(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::vector<uint8_t> readFile(const std::string& path)
{
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    if (!in) throw FirmwareError("cannot read " + path);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool startsWith(const std::vector<uint8_t>& b, const char* magic)
{
    const std::string m(magic);
    return b.size() >= m.size() && std::equal(m.begin(), m.end(), b.begin());
}

// The file on a diskette, given as an ImageDisk capture or a flat image.
std::vector<uint8_t> fromDiskette(const RosImage& image, std::vector<uint8_t> bytes, DisketteFormat format,
                                  const std::string& source)
{
    if (format == DisketteFormat::ImageDisk) {
        try {
            bytes = install::ImageDisk::toFlat(bytes, false).image;
        } catch (const install::ImageDiskError& e) {
            throw FirmwareError(fmt::format("{}: {}", source, e.what()));
        }
    }
    try {
        return Fat12Volume(std::move(bytes)).read(image.disketteFile);
    } catch (const FirmwareError& e) {
        throw FirmwareError(fmt::format("{}: {}", source, e.what()));
    }
}

std::vector<uint8_t> fromZip(const RosImage& image, const std::string& path)
{
    if (image.zipMember.empty())
        throw FirmwareError(fmt::format("{}: a ZIP, but {} is not taken from one", path, image.fileName));
    std::vector<uint8_t> member;
    try {
        install::ZipArchive zip(path);
        member = zip.read(install::ZipArchive::safeRelativePath(image.zipMember));
    } catch (const install::ZipError& e) {
        throw FirmwareError(e.what());
    }
    return fromDiskette(image, std::move(member), image.diskette, path + ":" + image.zipMember);
}

}  // namespace

// ---------------------------------------------------------------- FAT12

Fat12Volume::Fat12Volume(std::vector<uint8_t> image) : image_(std::move(image))
{
    if (image_.size() < 512) throw FirmwareError("the diskette image is too short for a boot sector");
    bytesPerSector_ = le16(image_, 11);
    sectorsPerCluster_ = image_[13];
    const unsigned reserved = le16(image_, 14);
    const unsigned fats = image_[16];
    rootEntries_ = le16(image_, 17);
    uint32_t totalSectors = le16(image_, 19);
    if (totalSectors == 0) totalSectors = le32(image_, 32);
    const unsigned sectorsPerFat = le16(image_, 22);
    if (bytesPerSector_ < 128 || bytesPerSector_ > 4096 || !powerOfTwo(bytesPerSector_) ||
        !powerOfTwo(sectorsPerCluster_) || reserved == 0 || fats == 0 || rootEntries_ == 0 || sectorsPerFat == 0 ||
        totalSectors == 0)
        throw FirmwareError("the diskette has no FAT boot sector (BIOS parameter block)");

    const std::size_t bps = bytesPerSector_;
    const std::size_t volumeBytes = static_cast<std::size_t>(totalSectors) * bps;
    if (volumeBytes > image_.size())
        throw FirmwareError(fmt::format("the FAT volume claims {} bytes; the image holds {}", volumeBytes,
                                        image_.size()));
    fatOffset_ = reserved * bps;
    fatBytes_ = sectorsPerFat * bps;
    rootOffset_ = fatOffset_ + fats * fatBytes_;
    const std::size_t rootBytes = rootEntries_ * std::size_t{32};
    dataOffset_ = rootOffset_ + (rootBytes + bps - 1) / bps * bps;
    if (dataOffset_ >= volumeBytes) throw FirmwareError("the FAT volume's tables leave no room for data");
    clusters_ = static_cast<unsigned>((volumeBytes - dataOffset_) / (bps * sectorsPerCluster_));
    if (clusters_ == 0 || clusters_ >= 4085)
        throw FirmwareError(fmt::format("{} data clusters: not a FAT12 volume", clusters_));
    if ((static_cast<std::size_t>(clusters_) + 2) * 3 / 2 + 1 > fatBytes_)
        throw FirmwareError("the FAT is too short for the volume's clusters");
}

uint16_t Fat12Volume::next(uint16_t cluster) const
{
    const std::size_t at = fatOffset_ + cluster * std::size_t{3} / 2;
    const unsigned pair = le16(image_, at);
    return static_cast<uint16_t>(cluster & 1 ? pair >> 4 : pair & 0x0FFF);
}

std::vector<Fat12Volume::Entry> Fat12Volume::files() const
{
    std::vector<Entry> out;
    for (unsigned i = 0; i < rootEntries_; ++i) {
        const std::size_t e = rootOffset_ + i * std::size_t{32};
        const uint8_t first = image_[e];
        if (first == 0x00) break;   // no entry after this one is in use
        if (first == 0xE5) continue;
        const uint8_t attributes = image_[e + 11];
        if (attributes == 0x0F || (attributes & 0x18) != 0) continue;   // long name, label, directory
        auto field = [&](std::size_t from, std::size_t length) {
            std::string s(image_.begin() + static_cast<std::ptrdiff_t>(e + from),
                          image_.begin() + static_cast<std::ptrdiff_t>(e + from + length));
            while (!s.empty() && s.back() == ' ') s.pop_back();
            return s;
        };
        Entry entry;
        entry.name = field(0, 8);
        if (!entry.name.empty() && static_cast<uint8_t>(entry.name[0]) == 0x05) entry.name[0] = static_cast<char>(0xE5);
        const std::string extension = field(8, 3);
        if (!extension.empty()) entry.name += "." + extension;
        entry.attributes = attributes;
        entry.firstCluster = static_cast<uint16_t>(le16(image_, e + 26));
        entry.bytes = le32(image_, e + 28);
        out.push_back(entry);
    }
    return out;
}

std::vector<uint8_t> Fat12Volume::read(const std::string& name) const
{
    const std::string wanted = upper(name);
    for (const Entry& f : files()) {
        if (upper(f.name) != wanted) continue;
        const std::size_t clusterBytes = std::size_t{bytesPerSector_} * sectorsPerCluster_;
        if (f.bytes > static_cast<std::size_t>(clusters_) * clusterBytes)
            throw FirmwareError(fmt::format("{} claims {} bytes, more than the volume holds", f.name, f.bytes));
        std::vector<uint8_t> out;
        out.reserve(f.bytes);
        uint16_t cluster = f.firstCluster;
        std::vector<bool> visited(clusters_ + 2u, false);
        while (out.size() < f.bytes) {
            if (cluster < 2 || cluster > clusters_ + 1)
                throw FirmwareError(fmt::format("{}: its cluster chain {} at cluster {} after {} of {} bytes",
                                                f.name, cluster >= 0xFF8 ? "ends early" : "leaves the volume",
                                                cluster, out.size(), f.bytes));
            if (visited[cluster])
                throw FirmwareError(fmt::format("{}: its cluster chain loops back to cluster {}", f.name, cluster));
            visited[cluster] = true;
            const std::size_t at = dataOffset_ + (cluster - 2u) * clusterBytes;
            const std::size_t take = std::min<std::size_t>(clusterBytes, f.bytes - out.size());
            out.insert(out.end(), image_.begin() + static_cast<std::ptrdiff_t>(at),
                       image_.begin() + static_cast<std::ptrdiff_t>(at + take));
            cluster = next(cluster);
        }
        return out;
    }
    throw FirmwareError(name + " is not in the diskette's root directory");
}

// ---------------------------------------------------------------- the ROS file

std::vector<uint8_t> extractIntact(const RosImage& image, const std::string& download)
{
    if (image.zipMember.empty()) return readFile(download);
    return fromZip(image, download);
}

std::vector<uint8_t> extractFromLocal(const RosImage& image, const std::string& path)
{
    std::vector<uint8_t> bytes = readFile(path);
    if (static_cast<long long>(bytes.size()) == image.fileBytes && !startsWith(bytes, "PK\x03\x04") &&
        !startsWith(bytes, "IMD "))
        return bytes;
    if (image.diskette == DisketteFormat::None)
        throw FirmwareError(fmt::format("{} holds {} bytes; {} is a plain file of {} bytes", path, bytes.size(),
                                        image.fileName, image.fileBytes));
    if (startsWith(bytes, "PK\x03\x04")) return fromZip(image, path);
    if (startsWith(bytes, "IMD ")) return fromDiskette(image, std::move(bytes), DisketteFormat::ImageDisk, path);
    return fromDiskette(image, std::move(bytes), DisketteFormat::Flat, path);
}

}  // namespace sim36::firmware
