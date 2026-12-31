#include "Storage/SaveFile.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <new>

#include <fmt/format.h>
#include <zlib.h>

#include "Storage/ByteOrder.h"
#include "Storage/Ebcdic.h"

namespace sim36::storage {

namespace {

constexpr int kDescriptorBytes = 512;
constexpr long long kBufferChunks = 128;
constexpr std::size_t kDisplacedBytes = 16;
constexpr uint32_t kMaxCatalogueBytes = 16u << 20;

uint64_t be64(const uint8_t* p) { return (static_cast<uint64_t>(be32(p)) << 32) | be32(p + 4); }

std::string text(const uint8_t* p, std::size_t n)
{
    std::string s = Ebcdic::toAscii(p, n, Ebcdic::CodePage::Cp037);
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; }), s.end());
    const std::size_t end = s.find_last_not_of(' ');
    s.erase(end == std::string::npos ? 0 : end + 1);
    return s.erase(0, s.find_first_not_of(' '));
}

// b[1..] += a * 2; b[0] += the carry and the bit shifted out of a.  b is one
// byte longer than a.
void fold(const uint8_t* a, int n, uint8_t* b)
{
    unsigned shifted = 0, carry = 0;
    for (int i = n - 1; i >= 0; --i) {
        const unsigned sum = (((a[i] << 1) | shifted) & 0xFFu) + b[i + 1] + carry;
        shifted = a[i] >> 7;
        carry = sum >> 8;
        b[i + 1] = static_cast<uint8_t>(sum);
    }
    b[0] = static_cast<uint8_t>(b[0] + carry + shifted);
}

// Cuts `data` into eight parts, each a byte longer than the one before, and
// folds them into the last.  The data fills the longest part before the
// second longest.  Returns that last part's offset in `data`.
int foldParts(uint8_t* data, int shortest)
{
    std::array<int, 8> at{};
    int next = 0;
    for (int part : {0, 1, 2, 3, 4, 5, 7, 6}) {
        at[static_cast<std::size_t>(part)] = next;
        next += shortest + part;
    }
    for (int i = 0; i < 7; ++i)
        fold(data + at[static_cast<std::size_t>(i)], shortest + i, data + at[static_cast<std::size_t>(i + 1)]);
    return at[7];
}

}  // namespace

const char* saveCompressionName(SaveCompression c)
{
    switch (c) {
        case SaveCompression::None: return "none";
        case SaveCompression::Low: return "*LOW";
        case SaveCompression::Medium: return "*MEDIUM";
        case SaveCompression::High: return "*HIGH";
        case SaveCompression::Zlib: return "*ZLIB";
    }
    return "";
}

std::array<uint8_t, 16> SaveFile::checksum(uint32_t chunk, const uint8_t* data, const uint8_t* seed)
{
    std::array<uint8_t, 4 + kChunkData> work{};
    putBe32(work.data(), chunk);
    std::memcpy(work.data() + 4, data, kChunkData);
    uint8_t* folded = work.data() + foldParts(work.data(), 61);   // 68 bytes
    const uint8_t* last = folded + foldParts(folded, 5);          // 12 bytes
    std::array<uint8_t, 16> out{};
    putBe32(out.data(), chunk);
    std::memcpy(out.data() + 4, last, 12);
    for (std::size_t i = 0; i < 8; ++i) out[4 + i] = static_cast<uint8_t>(out[4 + i] ^ seed[i]);
    return out;
}

SaveFile::SaveFile(const std::string& path) : file_(std::fopen(path.c_str(), "rb"))
{
    if (!file_) throw SaveFileError(std::strerror(errno));
    bytes_ = host::HostFile::length(file_.get());
    readHeader();
    readObjects();
}

void SaveFile::readHeader()
{
    std::array<uint8_t, kChunkBytes> head{};
    if (bytes_ < kChunkBytes || std::fread(head.data(), 1, head.size(), file_.get()) != head.size())
        throw SaveFileError("not a save file");
    std::memcpy(seed_.data(), head.data(), seed_.size());
    const auto sum = checksum(1, head.data(), seed_.data());
    if (!std::equal(sum.begin(), sum.end(), head.begin() + kChunkData)) throw SaveFileError("not a save file");

    const uint64_t wide = be64(head.data() + 0x38);
    const uint64_t count = wide > 0xFFFFFFFFu ? wide : be32(head.data() + 0x08);
    const long long present = bytes_ / kChunkBytes;
    if (count > static_cast<uint64_t>(present))
        throw SaveFileError(fmt::format("the file is incomplete: {} of {} records", present, count));
    if (count < 2) throw SaveFileError("the save file is empty");
    chunks_ = static_cast<long long>(count);
    // The model and the type, in that order.
    const std::string model = text(head.data() + 0x10, 3), type = text(head.data() + 0x14, 4);
    system_ = type.empty() ? model : type + "-" + model;
    releaseLevel_ = static_cast<int32_t>(be32(head.data() + 0x30));
    const uint32_t headerBytes = be32(head.data() + 0x34);
    firstObject_ = headerBytes != 0 ? headerBytes : kChunkData;
    if (firstObject_ < kChunkData) throw SaveFileError("the save file header is damaged");
    std::memcpy(displaced_.data(), head.data() + 0x40, displaced_.size());
}

void SaveFile::load(long long chunk)
{
    const long long count = std::min(kBufferChunks, chunks_ - chunk);
    std::vector<uint8_t> raw(static_cast<std::size_t>(count * kChunkBytes));
    if (!host::HostFile::seek(file_.get(), chunk * kChunkBytes) ||
        std::fread(raw.data(), 1, raw.size(), file_.get()) != raw.size())
        throw SaveFileError(fmt::format("cannot read record {}", chunk + 1));
    buffer_.clear();
    bufferFirst_ = chunk;
    std::vector<uint8_t> data(static_cast<std::size_t>(count * kChunkData));
    for (long long i = 0; i < count; ++i) {
        const uint8_t* from = raw.data() + i * kChunkBytes;
        const auto sum = checksum(static_cast<uint32_t>(chunk + i + 1), from, seed_.data());
        if (!std::equal(sum.begin(), sum.end(), from + kChunkData))
            throw SaveFileError(fmt::format("record {} is damaged", chunk + i + 1));
        std::memcpy(data.data() + i * kChunkData, from, kChunkData);
    }
    // The file's last 16 data bytes hold a checksum of the whole file; the
    // header keeps what they were.
    if (chunk + count == chunks_ && releaseLevel_ != 0)
        std::memcpy(data.data() + data.size() - kDisplacedBytes, displaced_.data(), kDisplacedBytes);
    buffer_ = std::move(data);
}

void SaveFile::read(long long offset, uint8_t* to, std::size_t count)
{
    const long long end = chunks_ * kChunkData;
    if (offset < 0 || offset > end || count > static_cast<unsigned long long>(end - offset))
        throw SaveFileError("the save file is damaged: an object runs past its end");
    while (count > 0) {
        const long long within = offset - bufferFirst_ * kChunkData;
        if (within < 0 || within >= static_cast<long long>(buffer_.size())) {
            load(offset / kChunkData);
            continue;
        }
        const std::size_t take = std::min(count, buffer_.size() - static_cast<std::size_t>(within));
        std::memcpy(to, buffer_.data() + within, take);
        to += take;
        offset += static_cast<long long>(take);
        count -= take;
    }
}

void SaveFile::readObjects()
{
    const long long end = (chunks_ - 1) * kChunkData;
    std::vector<SavedObject> described;   // what the last catalogue says
    std::array<uint8_t, kDescriptorBytes> d{};
    for (long long at = firstObject_; at + kDescriptorBytes <= end;) {
        read(at, d.data(), d.size());
        if (be32(d.data()) != 0xFFFFFFFFu)
            throw SaveFileError(fmt::format("the save file is damaged: no object at {:X}", at));
        SavedObject o;
        const bool directoryObject = (d[0x24] & 0xC0) != 0;   // not in a library: no name here
        if (!directoryObject) o.name = text(d.data() + 0x04, 10);
        o.type = be16(d.data() + 0x22);
        o.offset = at;
        const long long stored = (static_cast<long long>(be32(d.data() + 0x48)) + 1) * 512;
        o.totalBytes = static_cast<long long>(be32(d.data() + 0xCC)) * 512;
        const uint64_t packedField = be64(d.data() + 0x170);
        if (packedField > static_cast<uint64_t>(end)) throw SaveFileError("the save file is damaged: object length");
        const long long packed = static_cast<long long>(packedField) + 512;

        if (packed != 512 || o.totalBytes != stored) {
            o.compression = SaveCompression::Low;
            static const struct {
                std::array<uint8_t, 6> eyecatcher;
                SaveCompression compression;
            } kinds[] = {
                {{0xD3, 0xC4, 0x6D, 0xE3, 0xD9, 0xE2}, SaveCompression::Medium},
                {{0xD3, 0xC4, 0x6D, 0xD3, 0xE9, 0xF1}, SaveCompression::High},
                {{0xD3, 0xC4, 0x6D, 0xE9, 0xD3, 0xC2}, SaveCompression::Zlib},
            };
            std::array<uint8_t, 6> start{};
            read(at + kDescriptorBytes, start.data(), start.size());
            for (const auto& kind : kinds)
                if (start == kind.eyecatcher) o.compression = kind.compression;
        }

        long long step = stored;
        if (packed != 512) {
            const long long slack = stored - packed;
            const long long within = at % 512;
            if (slack < 0) step = packed;
            else if (slack > 0 && within != 0) step = within < slack ? packed + slack - within : stored + 512 - within;
        }
        o.storedBytes = std::max(stored, packed);

        if (o.type == kTypeCatalogue) {
            // Others of this type continue the catalogue before them.
            if (o.name.rfind("QSRDSSPC.", 0) == 0 && o.name.rfind("QSRDSSPC.E", 0) != 0) {
                described.clear();
                if (o.compression == SaveCompression::None && at + o.totalBytes <= chunks_ * kChunkData)
                    readCatalogue(at, o.totalBytes, be32(d.data() + 0x56), described);
            }
        } else {
            for (const SavedObject& c : described)
                if (c.type == o.type && c.name == o.name) {
                    o.library = c.library;
                    o.owner = c.owner;
                }
            objects_.push_back(std::move(o));
        }
        at += step;
    }
}

void SaveFile::readCatalogue(long long offset, long long totalBytes, uint32_t length,
                             std::vector<SavedObject>& described)
{
    if (length < 0x50 || length > kMaxCatalogueBytes || length > totalBytes) return;
    std::vector<uint8_t> c(length);
    read(offset + totalBytes - length, c.data(), c.size());
    const uint8_t release = c[1];
    const std::string library = text(c.data() + 0x02, 30);
    if (serial_.empty()) serial_ = text(c.data() + 0x34, 8);
    const std::size_t entry = release > 48 ? 151 : 87;
    const uint32_t count = be32(c.data() + 0x2A);
    std::size_t at = release >= 66 ? 0x70 : 0x50;
    for (uint32_t i = 0; i < count && at + entry <= c.size(); ++i, at += entry) {
        SavedObject o;
        o.name = text(c.data() + at, 30);
        o.type = be16(c.data() + at + 0x1E);
        o.owner = text(c.data() + at + 0x20, 10);
        o.library = library;
        described.push_back(std::move(o));
    }
}

std::string SaveFile::release() const
{
    switch (releaseLevel_) {
        case 0x3600: return "V4R4";
        case 0x3700: return "V4R5";
        default: return fmt::format("{:04X}", static_cast<uint32_t>(releaseLevel_));
    }
}

std::string SaveFile::savedAt() const
{
    // Microseconds, in bits 0-51, from 1928-08-23 12:03:06.
    constexpr long long kEpoch = -1305115014;
    const long long seconds = kEpoch + static_cast<long long>((be64(seed_.data()) >> 12) / 1000000);
    long long days = seconds / 86400, rest = seconds % 86400;
    if (rest < 0) {
        rest += 86400;
        --days;
    }
    // Gregorian date from days since 1970-01-01, in years that start in March.
    const long long z = days + 719468;
    const long long era = z / 146097;
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp = (5 * doy + 2) / 153;
    const long long day = doy - (153 * mp + 2) / 5 + 1;
    const long long month = mp < 10 ? mp + 3 : mp - 9;
    const long long year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    return fmt::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", year, month, day, rest / 3600, rest / 60 % 60, rest % 60);
}

// ---- compressed objects

class SavedObjectReader::Decoder {
public:
    Decoder(SaveFile& file, const SavedObject& object)
        : file_(file), at_(object.offset + kDescriptorBytes), end_(object.offset + object.storedBytes)
    {
    }
    virtual ~Decoder() = default;
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // Replaces `out` with the next bytes, at least one.
    virtual void next(std::vector<uint8_t>& out) = 0;

    [[noreturn]] static void damaged() { throw SaveFileError("the compressed data is damaged"); }

protected:
    unsigned long long remaining() const { return static_cast<unsigned long long>(end_ - at_); }
    void take(uint8_t* to, std::size_t n)
    {
        if (n > remaining()) damaged();
        file_.read(at_, to, n);
        at_ += static_cast<long long>(n);
    }

private:
    SaveFile& file_;
    long long at_;
    long long end_;
};

namespace {

// Records of a control byte, whose low six bits are a length: 00 the bytes
// that follow, 10 EBCDIC blanks, 11 the one byte that follows, repeated.
class LowDecoder final : public SavedObjectReader::Decoder {
public:
    using Decoder::Decoder;
    void next(std::vector<uint8_t>& out) override
    {
        out.clear();
        while (out.size() < 4096 && remaining() > 0) {
            uint8_t control = 0;
            take(&control, 1);
            const std::size_t n = control & 0x3F;
            if (n == 0) break;   // the padding after the last record
            const std::size_t old = out.size();
            switch (control >> 6) {
                case 0:
                    out.resize(old + n);
                    take(out.data() + old, n);
                    break;
                case 2: out.resize(old + n, 0x40); break;
                case 3: {
                    uint8_t value = 0;
                    take(&value, 1);
                    out.resize(old + n, value);
                    break;
                }
                default: damaged();
            }
        }
        if (out.empty()) damaged();
    }
};

constexpr std::array<uint8_t, 6> kMediumEyecatcher{0xD3, 0xC4, 0x6D, 0xE3, 0xD9, 0xE2};
constexpr std::array<uint8_t, 6> kHighEyecatcher{0xD3, 0xC4, 0x6D, 0xD3, 0xE9, 0xF1};
constexpr std::array<uint8_t, 6> kZlibEyecatcher{0xD3, 0xC4, 0x6D, 0xE9, 0xD3, 0xC2};

// The strings of a *MEDIUM (TERSE) block: LZW with 12-bit codes, where a new
// string takes the place of one that no other string starts with.  Codes
// 1-256 are the byte values and 258-4095 start as 2-3839 EBCDIC blanks.
class TerseStrings {
public:
    static constexpr int kCodes = 4096;

    TerseStrings()
    {
        for (int i = 1; i <= 256; ++i) strings_[at(i)] = {0, 1, static_cast<uint8_t>(i - 1), static_cast<uint8_t>(i - 1)};
        for (int i = 258; i < kCodes; ++i) strings_[at(i)] = {0, static_cast<uint32_t>(i - 256), 0x40, 0x40};
        for (int i = 1; i <= 257; ++i) users_[at(i)] = 1;   // never replaced
    }

    std::size_t length(int code) const { return strings_[at(code)].length; }   // 0: no such string

    // The string at out[0..length(code)).
    void copy(int code, uint8_t* out) const
    {
        const String* s = &strings_[at(code)];
        for (; s->prefix != 0; s = &strings_[at(s->prefix)]) out[s->length - 1] = s->last;
        std::fill_n(out, s->length, s->last);
    }

    // Adds the string of `code` and the first byte of the one that follows.
    // False when the data cannot be right.
    bool add(int code, int following)
    {
        const int slot = choose();
        if (slot == 0 || slot == code) return false;
        if (code > 257) recent_.moveToBack(code);
        recent_.moveToBack(slot);
        // The new string itself can be the one that follows.
        const uint8_t last = strings_[at(following == slot ? code : following)].first;
        strings_[at(slot)] = {code, strings_[at(code)].length + 1, strings_[at(code)].first, last};
        for (int p = code; p != 0; p = strings_[at(p)].prefix)
            if (++users_[at(p)] == 1) free_.remove(p);
        return true;
    }

private:
    struct String {
        int prefix = 0;   // the code of all but the last byte; 0: `last` repeated
        uint32_t length = 0;
        uint8_t first = 0;
        uint8_t last = 0;
    };

    // Codes in order; 0 is the anchor.
    class List {
    public:
        List() { next_[0] = previous_[0] = 0; }
        int front() const { return next_[0]; }
        int back() const { return previous_[0]; }
        int after(int code) const { return next_[at(code)]; }
        void remove(int code)
        {
            if (!in_[at(code)]) return;
            in_[at(code)] = false;
            next_[at(previous_[at(code)])] = next_[at(code)];
            previous_[at(next_[at(code)])] = previous_[at(code)];
        }
        void moveToBack(int code) { insertAfter(previous_[0], code); }
        void moveToFront(int code) { insertAfter(0, code); }

    private:
        void insertAfter(int place, int code)
        {
            if (place == code) return;
            remove(code);
            in_[at(code)] = true;
            next_[at(code)] = next_[at(place)];
            previous_[at(code)] = place;
            previous_[at(next_[at(place)])] = code;
            next_[at(place)] = code;
        }
        std::array<int, kCodes> next_{}, previous_{};
        std::array<bool, kCodes> in_{};
    };

    static constexpr std::size_t at(int i) { return static_cast<std::size_t>(i); }

    // The code of the next string: 4095 and down until one is in use, then
    // the codes that came free, then a second time down, then the unused
    // code that is longest out of use.
    int choose()
    {
        if (filling_) {
            --scan_;
            if (users_[at(scan_)] == 0 && scan_ != lowest_) return scan_;
            lowest_ = bound_ = scan_;
            scan_ = kCodes;
            filling_ = false;
        }
        if (int slot = free_.back(); slot != 0) {
            free_.remove(slot);
            release(slot, false);
            if (slot == lowest_ && slot > 258 && users_[at(--lowest_)] == 0) free_.moveToFront(lowest_);
            return slot;
        }
        int slot = 0;
        if (scan_ > bound_) {
            do --scan_;
            while (scan_ > bound_ && users_[at(scan_)] != 0);
            if (scan_ > bound_) slot = scan_;
        }
        if (slot == 0) {
            slot = recent_.front();
            while (slot != 0 && (users_[at(slot)] != 0 || slot < lowest_)) slot = recent_.after(slot);
            recent_.remove(slot);
        }
        if (slot != 0) release(slot, true);
        return slot;
    }

    void release(int slot, bool front)
    {
        for (int p = strings_[at(slot)].prefix; p != 0; p = strings_[at(p)].prefix)
            if (--users_[at(p)] == 0 && p >= lowest_) front ? free_.moveToFront(p) : free_.moveToBack(p);
        strings_[at(slot)].prefix = 0;
    }

    std::array<String, kCodes> strings_{};
    std::array<int, kCodes> users_{};   // the strings that start with this one
    List recent_, free_;
    int lowest_ = 257;
    int bound_ = 0;
    int scan_ = kCodes;
    bool filling_ = true;
};

// Blocks, each compressed in its own way: a 14-byte header (eyecatcher,
// unpacked and packed lengths), 12 more bytes, and the compressed data.
class BlockDecoder final : public SavedObjectReader::Decoder {
public:
    using Decoder::Decoder;
    void next(std::vector<uint8_t>& out) override
    {
        std::array<uint8_t, 14> head{};
        take(head.data(), head.size());
        const uint32_t unpacked = be32(head.data() + 6), packed = be32(head.data() + 10);
        if (packed <= kDataStart || packed > kMaxBlock || unpacked == 0 || unpacked > kMaxBlock) damaged();
        in_.resize(packed);
        take(in_.data(), in_.size());

        const auto is = [&](const std::array<uint8_t, 6>& e) { return std::equal(e.begin(), e.end(), head.begin()); };
        out.clear();
        if (is(kHighEyecatcher)) unpackHigh(out, unpacked);
        else if (is(kMediumEyecatcher)) unpackMedium(out, unpacked);
        else if (is(kZlibEyecatcher)) unpackZlib(out, unpacked);
        else damaged();
        if (out.size() != unpacked) damaged();
        history_.insert(history_.end(), out.end() - static_cast<std::ptrdiff_t>(std::min(out.size(), kHistory)), out.end());
        if (history_.size() > kHistory) history_.erase(history_.begin(), history_.end() - static_cast<std::ptrdiff_t>(kHistory));
    }

private:
    static constexpr uint32_t kDataStart = 12;
    static constexpr uint32_t kMaxBlock = 16u << 20;
    static constexpr std::size_t kHistory = 2047;

    // Bits: 0 and a literal byte, or 1, a length and a distance into the
    // last 2047 bytes, which may be a block before.
    void unpackHigh(std::vector<uint8_t>& out, std::size_t unpacked)
    {
        bit_ = kDataStart * 8;
        for (;;) {
            if (bits(1) == 0) {
                out.push_back(static_cast<uint8_t>(bits(8)));
            } else {
                int width = 1;
                while (bits(1) == 0)
                    if (++width > 7) damaged();
                const uint32_t length = (1u << width) | bits(width);
                if (length == 255) return;
                const uint32_t distance = bits(bits(1) == 0 ? 11 : 7);
                if (distance == 0 || distance > out.size() + history_.size()) damaged();
                for (uint32_t i = 0; i < length; ++i)
                    out.push_back(distance <= out.size() ? out[out.size() - distance]
                                                         : history_[history_.size() + out.size() - distance]);
            }
            if (out.size() > unpacked) damaged();
        }
    }

    // 12-bit codes up to a zero or until none is left; byte 0 is the version, and the
    // unpacked length is there again at 8.
    void unpackMedium(std::vector<uint8_t>& out, std::size_t unpacked)
    {
        if (in_[0] != 2 || be32(in_.data() + 8) != unpacked) damaged();
        bit_ = kDataStart * 8;
        const auto code = [&] { return in_.size() * 8 - bit_ < 12 ? 0 : static_cast<int>(bits(12)); };
        const auto dictionary = std::make_unique<TerseStrings>();
        TerseStrings& strings = *dictionary;
        for (int current = code(); current != 0;) {
            const std::size_t length = strings.length(current), start = out.size();
            if (length == 0 || length > unpacked - start) damaged();
            out.resize(start + length);
            strings.copy(current, out.data() + start);
            const int following = code();
            if (following != 0 && !strings.add(current, following)) damaged();
            current = following;
        }
    }

    void unpackZlib(std::vector<uint8_t>& out, std::size_t unpacked)
    {
        z_stream z{};
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK) throw std::bad_alloc();
        out.resize(unpacked);
        z.next_in = in_.data() + kDataStart;
        z.avail_in = static_cast<uInt>(in_.size() - kDataStart);
        z.next_out = out.data();
        z.avail_out = static_cast<uInt>(out.size());
        const int result = inflate(&z, Z_FINISH);
        const bool whole = z.avail_out == 0;
        inflateEnd(&z);
        if (result != Z_STREAM_END || !whole) damaged();
    }

    // The next 1-12 bits.
    uint32_t bits(int n)
    {
        const std::size_t first = bit_ / 8, end = bit_ + static_cast<std::size_t>(n), last = (end - 1) / 8;
        if (last >= in_.size()) damaged();
        uint32_t v = 0;
        for (std::size_t i = first; i <= last; ++i) v = (v << 8) | in_[i];
        bit_ = end;
        return (v >> ((last + 1) * 8 - end)) & ((1u << n) - 1);
    }

    std::vector<uint8_t> in_;
    std::size_t bit_ = 0;
    std::vector<uint8_t> history_;   // the end of the blocks before
};

}  // namespace

SavedObjectReader::SavedObjectReader(SaveFile& file, const SavedObject& object) : file_(file), object_(object) {}

SavedObjectReader::~SavedObjectReader() = default;

void SavedObjectReader::read(long long offset, uint8_t* to, std::size_t count)
{
    if (offset < 0 || offset > object_.totalBytes ||
        count > static_cast<unsigned long long>(object_.totalBytes - offset))
        throw SaveFileError("the save file is damaged: a segment runs past its object");
    if (object_.compression == SaveCompression::None) {
        file_.read(object_.offset + offset, to, count);
        return;
    }
    // The descriptor itself is not compressed.
    if (offset < kDescriptorBytes) {
        const std::size_t take = std::min(count, static_cast<std::size_t>(kDescriptorBytes - offset));
        file_.read(object_.offset + offset, to, take);
        to += take;
        offset += static_cast<long long>(take);
        count -= take;
    }
    while (count > 0) {
        if (!decoder_ || offset < unpackedAt_) {
            if (object_.compression == SaveCompression::Low) decoder_ = std::make_unique<LowDecoder>(file_, object_);
            else decoder_ = std::make_unique<BlockDecoder>(file_, object_);
            unpacked_.clear();
            unpackedAt_ = kDescriptorBytes;
        }
        const long long within = offset - unpackedAt_;
        if (within >= static_cast<long long>(unpacked_.size())) {
            unpackedAt_ += static_cast<long long>(unpacked_.size());
            unpacked_.clear();
            decoder_->next(unpacked_);
            continue;
        }
        const std::size_t take = std::min(count, unpacked_.size() - static_cast<std::size_t>(within));
        std::memcpy(to, unpacked_.data() + within, take);
        to += take;
        offset += static_cast<long long>(take);
        count -= take;
    }
}

}  // namespace sim36::storage
