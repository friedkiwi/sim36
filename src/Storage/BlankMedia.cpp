#include "Storage/BlankMedia.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <system_error>

#include <fmt/format.h>

#include "Host/HostFile.h"
#include "Storage/Ebcdic.h"

namespace sim36::storage {

namespace fs = std::filesystem;
using host::HostFile;

namespace {

constexpr uint8_t kBlank = 0x40;   // EBCDIC space
constexpr int kLabelBytes = 128;
constexpr int kLabelRecords = 26;
constexpr int kErrorMapRecord = 5;
constexpr int kVolumeLabelRecord = 7;
constexpr int kFirstDataSetLabel = 8;

// VOL1 fields, 0-based within the 128-byte label.
constexpr int kVol1VolumeId = 4;          // 6 characters
constexpr int kVol1SurfaceIndicator = 71; // blank = Diskette 1, M = Diskette 2D
constexpr int kVol1RecordLength = 75;     // blank = 128, 1 = 256, 2 = 512, 3 = 1024
constexpr int kVol1LabelVersion = 79;     // W

// The volume ID IBM's pre-initialized diskettes carry until INIT renames them.
const char* const kBlankVolumeId = "IBMIRD";

void put(std::vector<uint8_t>& b, std::size_t at, const std::string& text)
{
    std::vector<uint8_t> e = Ebcdic::fromAscii(text);
    for (std::size_t i = 0; i < e.size(); ++i) b[at + i] = e[i];
}

// One 128-byte label image at `at`.
void errorMap(std::vector<uint8_t>& b, std::size_t at) { put(b, at, "ERMAP"); }
void deletedLabel(std::vector<uint8_t>& b, std::size_t at) { put(b, at, "D"); }

void volumeLabel(std::vector<uint8_t>& b, std::size_t at, const BlankMedia::DisketteFormat& f)
{
    put(b, at, "VOL1");
    put(b, at + kVol1VolumeId, kBlankVolumeId);
    if (!f.diskette1) put(b, at + kVol1SurfaceIndicator, "M");
    switch (f.dataSectorBytes) {
        case 256: put(b, at + kVol1RecordLength, "1"); break;
        case 512: put(b, at + kVol1RecordLength, "2"); break;
        case 1024: put(b, at + kVol1RecordLength, "3"); break;
        default: break;   // 128: blank
    }
    put(b, at + kVol1LabelVersion, "W");
}

std::string trim(const std::string& s)
{
    std::size_t a = 0, e = s.size();
    while (a < e && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (e > a && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(a, e - a);
}

bool allDigits(const std::string& s)
{
    if (s.empty()) return false;
    for (char c : s)
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

[[noreturn]] void badSize(const std::string& text, const std::string& why)
{
    throw std::invalid_argument(fmt::format(
        "disk size '{}': {}; give a multiple of 5M (such as 200M) or of {} bytes",
        text, why, BlankMedia::kBlockBytes));
}

std::string mib(long long bytes)
{
    if (bytes % BlankMedia::kMegabyte == 0) return fmt::format("{}M", bytes / BlankMedia::kMegabyte);
    return fmt::format("{} bytes", bytes);
}

void checkRange(const std::string& text, long long bytes)
{
    const long long sectors = bytes / BlankMedia::kSectorBytes;
    if (sectors <= BlankMedia::kIplRegionSectors)
        badSize(text, fmt::format("{} sectors leave no room past the {}-sector IPL region", sectors,
                                  BlankMedia::kIplRegionSectors));
    if (sectors > BlankMedia::kMaxDiskSectors)
        badSize(text, fmt::format("{} sectors is more than the maximum of {} ({}M)",
                                  sectors, BlankMedia::kMaxDiskSectors,
                                  (BlankMedia::kMaxDiskSectors * BlankMedia::kSectorBytes / BlankMedia::kMegabyte) / 5 * 5));
}

}  // namespace

long long BlankMedia::parseDiskBytes(const std::string& raw)
{
    const std::string text = trim(raw);
    if (text.empty()) badSize(raw, "no size given");
    const char last = text.back();
    if (last == 'M' || last == 'm') {
        const std::string n = text.substr(0, text.size() - 1);
        if (!allDigits(n)) badSize(text, "the number before M must be whole decimal digits");
        if (n.size() > 6) badSize(text, "too large");
        const long long m = std::stoll(n);
        const long long bytes = m * kMegabyte;
        checkRange(text, bytes);
        if (m % 5 != 0) {
            const long long down = m / 5 * 5, up = down + 5;
            badSize(text, fmt::format(
                "{}M is not a whole number of {}-sector blocks (SYS-2848); the nearest sizes are {}{}M", m,
                kBlockSectors, down > 0 ? fmt::format("{}M and ", down) : "", up));
        }
        return bytes;
    }
    if (!allDigits(text)) {
        if (std::isalpha(static_cast<unsigned char>(last)))
            badSize(text, fmt::format("'{}' is not a size suffix; only M is", last));
        badSize(text, "not a whole number");
    }
    if (text.size() > 12) badSize(text, "too large");
    const long long bytes = std::stoll(text);
    checkRange(text, bytes);
    if (bytes % kBlockBytes != 0) {
        const long long down = bytes / kBlockBytes * kBlockBytes;
        badSize(text, fmt::format("{} bytes is not a whole number of {}-byte blocks (SYS-2848); the "
                                  "nearest sizes are {} and {} bytes",
                                  bytes, kBlockBytes, down, down + kBlockBytes));
    }
    return bytes;
}

std::string BlankMedia::describeDisk(long long bytes)
{
    return fmt::format("{} ({} bytes): {} sectors of {} bytes, {} blocks", mib(bytes), bytes, bytes / kSectorBytes,
                       kSectorBytes, bytes / kBlockBytes);
}

const std::vector<std::string>& BlankMedia::diskSizes()
{
    static const std::vector<std::string> sizes = {"20M", "30M", "60M", "120M", "200M"};
    return sizes;
}

const std::vector<int>& BlankMedia::disketteSectorSizes()
{
    static const std::vector<int> sizes = {128, 256, 512, 1024};
    return sizes;
}

std::vector<BlankMedia::DisketteFormat> BlankMedia::disketteFormats()
{
    std::vector<DisketteFormat> formats;
    for (const char* type : {"8", "5.25", "1"}) {
        const DisketteFormat standard = parseDisketteType(type, "");
        formats.push_back(standard);
        for (int bytes : disketteSectorSizes()) {
            if (bytes == standard.dataSectorBytes || !standard.takesSectorBytes(bytes)) continue;
            formats.push_back(standard);
            formats.back().dataSectorBytes = bytes;
        }
    }
    return formats;
}

int BlankMedia::DisketteFormat::sectorsPerTrack() const
{
    switch (dataSectorBytes) {
        case 1024: return 8;
        case 512: return 15;
        default: return 26;
    }
}

long long BlankMedia::DisketteFormat::totalBytes() const
{
    const long long cylinderZero = static_cast<long long>(kLabelRecords) * labelSectorBytes() +
                                   (heads() > 1 ? static_cast<long long>(kLabelRecords) * 256 : 0);
    return cylinderZero + static_cast<long long>(kCylinders - 1) * heads() * sectorsPerTrack() * dataSectorBytes;
}

std::string BlankMedia::DisketteFormat::typeName() const
{
    if (diskette1) return "1";
    return eightInch ? "8" : "5.25";
}

std::string BlankMedia::DisketteFormat::describe() const
{
    return fmt::format("{}-inch {}, {} cylinders x {} heads x {} x {} B data, {} bytes",
                       eightInch ? "8" : "5.25", diskette1 ? "Diskette 1" : "two-sided (2D)", kCylinders, heads(),
                       sectorsPerTrack(), dataSectorBytes, totalBytes());
}

BlankMedia::DisketteFormat BlankMedia::parseDisketteType(const std::string& rawType, const std::string& rawBytes)
{
    const std::string type = trim(rawType);
    DisketteFormat f;
    if (type == "8" || type == "2D" || type == "2d") {
        f.eightInch = true;
    } else if (type == "5.25") {
        f.eightInch = false;
    } else if (type == "1") {
        f.eightInch = true;
        f.diskette1 = true;
        f.dataSectorBytes = 128;
    } else {
        throw std::invalid_argument(fmt::format(
            "diskette type '{}': use 8 (8-inch), 5.25, 2D (same as 8) or 1 (Diskette 1)", rawType));
    }
    const std::string bytes = trim(rawBytes);
    if (bytes.empty()) return f;
    int n = 0;
    for (int size : disketteSectorSizes())
        if (bytes == std::to_string(size)) n = size;
    if (n == 0)
        throw std::invalid_argument(fmt::format("diskette sector size '{}' is not 128, 256, 512 or 1024", rawBytes));
    if (f.diskette1 && !f.takesSectorBytes(n))
        throw std::invalid_argument(fmt::format(
            "Diskette 1 (type 1) takes only 128-byte sectors; use type 8 for {}-byte sectors", n));
    if (!f.takesSectorBytes(n))
        throw std::invalid_argument(
            "128-byte data sectors are the one-sided Diskette 1 format; use type 1 for them");
    f.dataSectorBytes = n;
    return f;
}

std::vector<uint8_t> BlankMedia::disketteCylinderZero(const DisketteFormat& f)
{
    const int labelSector = f.labelSectorBytes();
    const std::size_t head0 = static_cast<std::size_t>(kLabelRecords * labelSector);
    const std::size_t head1 = f.heads() > 1 ? static_cast<std::size_t>(kLabelRecords * 256) : 0;
    std::vector<uint8_t> b(head0 + head1, kBlank);

    // Head 0, the label track.  A 128-byte label is left-justified in its
    // sector when the sector is 256 bytes (5 1/4-inch media), and on such a
    // sector the second half of a data-set label slot is a deleted label too.
    for (int r = 1; r <= kLabelRecords; ++r) {
        const std::size_t at = static_cast<std::size_t>((r - 1) * labelSector);
        if (r == kErrorMapRecord) errorMap(b, at);
        else if (r == kVolumeLabelRecord) volumeLabel(b, at, f);
        else if (r >= kFirstDataSetLabel) {
            deletedLabel(b, at);
            if (labelSector > kLabelBytes) deletedLabel(b, at + kLabelBytes);
        }
    }
    // Head 1 of a two-sided volume holds further data-set labels, two
    // 128-byte labels to each 256-byte sector, all deleted.
    for (std::size_t at = head0; at < b.size(); at += kLabelBytes) deletedLabel(b, at);
    return b;
}

bool BlankMedia::inUse(const std::string& path, std::string& why)
{
    // An exclusive lock needs a file open for writing.
    std::FILE* f = std::fopen(path.c_str(), "r+b");
    const bool writable = f != nullptr;
    if (!writable) f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    const HostFile::LockResult r = HostFile::lock(f, writable, why);
    if (r == HostFile::LockResult::Locked) HostFile::unlock(f);
    std::fclose(f);
    return r == HostFile::LockResult::Held;
}

void BlankMedia::writeImage(const std::string& path, const std::vector<uint8_t>& prefix, long long bytes,
                            bool replace)
{
    fs::path target(path);
    fs::path directory = target.parent_path();
    if (directory.empty()) directory = fs::current_path();
    if (!fs::is_directory(directory))
        throw std::runtime_error(fmt::format("folder \"{}\" does not exist (for \"{}\")", directory.string(), path));
    if (fs::is_directory(target)) throw std::runtime_error(fmt::format("{} is a folder", path));

    // A new file is created exclusively, so a file that appeared since the
    // caller looked is refused, never truncated.  A replacement is built
    // beside the old file and renamed over it, so a failure leaves the old
    // file as it was.
    const fs::path written = replace
        ? directory / ("." + target.filename().string() + "." + HostFile::randomHex(16) + ".tmp")
        : target;
    std::FILE* f = std::fopen(written.string().c_str(), "wbx");
    if (f == nullptr) {
        const int err = errno;
        if (!replace && fs::exists(target))
            throw std::runtime_error(fmt::format("{} already exists", path));
        throw std::runtime_error(fmt::format("cannot create {}: {}", written.string(), std::strerror(err)));
    }
    bool ok = prefix.empty() || std::fwrite(prefix.data(), 1, prefix.size(), f) == prefix.size();
    ok = (std::fclose(f) == 0) && ok;
    std::error_code ec;
    if (ok) fs::resize_file(written, static_cast<std::uintmax_t>(bytes), ec);
    if (!ok || ec) {
        const std::string why = ec ? ec.message() : std::string(std::strerror(errno));
        fs::remove(written, ec);
        throw std::runtime_error(fmt::format("cannot write {}: {}", written.string(), why));
    }
    if (replace) {
        HostFile::replace(written, target, ec);
        if (ec) {
            const std::string why = ec.message();
            fs::remove(written, ec);
            throw std::runtime_error(fmt::format("cannot replace {}: {}", path, why));
        }
    }
}

void BlankMedia::writeDisk(const std::string& path, long long bytes, bool replace)
{
    writeImage(path, {}, bytes, replace);
}

void BlankMedia::writeDiskette(const std::string& path, const DisketteFormat& f, bool replace)
{
    writeImage(path, disketteCylinderZero(f), f.totalBytes(), replace);
}

}  // namespace sim36::storage
