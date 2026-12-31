#include "Storage/M36Object.h"

#include <algorithm>
#include <cctype>

#include <fmt/format.h>

#include "Storage/ByteOrder.h"
#include "Storage/Ebcdic.h"

namespace sim36::storage {

namespace {

constexpr int kDescriptorBytes = 512;
constexpr long long kPage = 4096;
constexpr uint32_t kMaxDescriptorBytes = 1u << 20;
constexpr uint32_t kHeaderSegmentBytes = 0x20000;
constexpr uint32_t kDataSegmentBytes = 0x801000;
constexpr uint32_t kTrailerBytes = 0xA000;
constexpr long long kSegmentHeaderBytes = 0x1000;
constexpr long long kSegmentDataBytes = kDataSegmentBytes - kSegmentHeaderBytes;   // 8 MiB
constexpr long long kSegmentSectors = kSegmentDataBytes / DiskBackend::kSectorBytes;

// The header segment's table of data segments: 8-byte entries, a 5-byte
// segment ID first.  After its page comes the disk's end, sectors + 1.
constexpr long long kSegmentTable = 0x100C0;
constexpr int kSegmentTableEntries = 512;
constexpr long long kDiskEnd = kSegmentTable + 0x1000;

// The trailer's directory starts with the applied configuration: its offset,
// counted from 20, and its length.
constexpr long long kTrailerDirectory = 0xD8;
constexpr long long kTrailerBase = 0x20;
constexpr uint32_t kConfigurationBytes = 0x2BF0;

// Inside the configuration.
constexpr std::size_t kUserProfile = 0x04;
constexpr std::size_t kControllerNames = 0x30;
constexpr std::size_t kDeviceRecords = 0x70;
constexpr std::size_t kDeviceRecordBytes = 0x30;
constexpr std::size_t kSignOnAtIpl = 0x0A;   // in a device record: 00 yes, 01 no
constexpr std::size_t kTapes = 0x2A70;       // T1, T2, TC, then the diskette
constexpr std::size_t kLineNames = 0x2AB0;
constexpr std::size_t kNameStride = 0x10;

std::string upper(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string nameAt(const std::vector<uint8_t>& b, std::size_t at)
{
    std::string s = Ebcdic::toAscii(b.data() + at, 10, Ebcdic::CodePage::Cp037);
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; }), s.end());
    const std::size_t end = s.find_last_not_of(' ');
    s.erase(end == std::string::npos ? 0 : end + 1);
    return s == "*NONE" ? std::string() : s;
}

SavedObject find(const SaveFile& file, const std::string& name)
{
    std::vector<SavedObject> all = M36Object::list(file);
    const std::string wanted = upper(name);
    const auto at = std::find_if(all.begin(), all.end(), [&](const SavedObject& o) { return upper(o.name) == wanted; });
    if (at == all.end())
        throw SaveFileError(all.empty() ? "no Advanced/36 machine in this file" : "no Advanced/36 machine " + wanted);
    return *at;
}

}  // namespace

const M36Configuration::Device* M36Configuration::find(int controller, int port, int address) const
{
    for (const Device& d : devices)
        if (d.controller == controller && d.port == port && d.address == address) return &d;
    return nullptr;
}

std::vector<SavedObject> M36Object::list(const SaveFile& file)
{
    std::vector<SavedObject> out;
    for (const SavedObject& o : file.objects())
        if (o.type == SaveFile::kTypeM36) out.push_back(o);
    return out;
}

M36Object::M36Object(SaveFile& file, const std::string& name) : object_(find(file, name)), reader_(file, object_)
{
    readSegments();
    checkOrder();
}

void M36Object::readSegments()
{
    std::vector<uint8_t> d(kDescriptorBytes);
    reader_.read(0, d.data(), d.size());
    const uint32_t used = be32(d.data() + 0x44);
    const uint32_t count = be32(d.data() + 0x64);
    if (used < kDescriptorBytes || used > kMaxDescriptorBytes || be16(d.data() + 0x54) <= 32)
        throw SaveFileError("unknown layout: object descriptor");
    d.resize(used);
    reader_.read(0, d.data(), d.size());
    // An address whose low 24 bits are the table's offset plus one page.
    const long long table = static_cast<long long>(be24(d.data() + 0x100 + 8 + 5)) - kPage;
    if (count < 3 || count > kSegmentTableEntries + 2 || table < 0 || table + count * 16LL > used)
        throw SaveFileError("unknown layout: segment table");
    long long at = (used + kPage - 1) / kPage * kPage;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = d.data() + table + i * 16LL;
        Segment s;
        s.offset = at;
        s.length = be32(e + 4);
        s.address = (static_cast<uint64_t>(be32(e + 8)) << 32) | be32(e + 12);
        at += s.length;
        segments_.push_back(s);
    }
    const bool known = segments_.front().length == kHeaderSegmentBytes && segments_.back().length == kTrailerBytes &&
                       std::all_of(segments_.begin() + 1, segments_.end() - 1,
                                   [](const Segment& s) { return s.length == kDataSegmentBytes; });
    if (!known) throw SaveFileError("unknown layout: segment lengths");
    if (at > object_.totalBytes) throw SaveFileError("the save file is damaged: a segment runs past its object");
}

void M36Object::checkOrder()
{
    const std::size_t count = segments_.size() - 2;
    std::vector<uint8_t> table((count + 1) * 8);
    reader_.read(segments_.front().offset + kSegmentTable, table.data(), table.size());
    for (std::size_t i = 0; i < count; ++i) {
        const uint8_t* e = table.data() + i * 8;
        const uint64_t id = (static_cast<uint64_t>(be32(e)) << 8) | e[4];
        if (id != segments_[i + 1].address >> 24)
            throw SaveFileError("the order of the disk's segments cannot be confirmed");
    }
    std::array<uint8_t, 4> end{};
    reader_.read(segments_.front().offset + kDiskEnd, end.data(), end.size());
    sectors_ = static_cast<long long>(be32(end.data())) - 1;
    const auto held = static_cast<long long>(count) * kSegmentSectors;
    if (sectors_ <= held - kSegmentSectors || sectors_ > held)
        throw SaveFileError(fmt::format("the disk size does not match its {} segments", count));
}

bool M36Object::readSector(long long sector, uint8_t* dst) const
{
    if (sector < 0 || sector >= sectors_) return false;
    const Segment& s = segments_[static_cast<std::size_t>(sector / kSegmentSectors) + 1];
    reader_.read(s.offset + kSegmentHeaderBytes + sector % kSegmentSectors * DiskBackend::kSectorBytes, dst,
                 DiskBackend::kSectorBytes);
    return true;
}

void M36Object::readDisk(const std::function<void(const uint8_t*, std::size_t)>& piece) const
{
    std::vector<uint8_t> buffer(256 * 1024);
    long long left = diskBytes();
    for (std::size_t i = 1; left > 0; ++i) {
        long long at = segments_[i].offset + kSegmentHeaderBytes;
        long long here = std::min(left, kSegmentDataBytes);
        left -= here;
        while (here > 0) {
            const std::size_t take = std::min(buffer.size(), static_cast<std::size_t>(here));
            reader_.read(at, buffer.data(), take);
            piece(buffer.data(), take);
            at += static_cast<long long>(take);
            here -= static_cast<long long>(take);
        }
    }
}

std::optional<M36Configuration> M36Object::configuration() const
{
    const long long trailer = segments_.back().offset;
    std::array<uint8_t, 8> entry{};
    reader_.read(trailer + kTrailerDirectory, entry.data(), entry.size());
    const long long offset = kTrailerBase + be32(entry.data());
    if (be32(entry.data() + 4) != kConfigurationBytes || offset + kConfigurationBytes > kTrailerBytes)
        return std::nullopt;
    std::vector<uint8_t> b(kConfigurationBytes);
    reader_.read(trailer + offset, b.data(), b.size());

    M36Configuration c;
    c.userProfile = nameAt(b, kUserProfile);
    for (std::size_t i = 0; i < c.controllers.size(); ++i)
        c.controllers[i] = nameAt(b, kControllerNames + i * kNameStride);
    std::size_t at = kDeviceRecords;
    for (int controller = 1; controller <= M36Configuration::kControllers; ++controller)
        for (int port = 0; port < M36Configuration::kPorts; ++port)
            for (int address = 0; address < M36Configuration::kAddresses; ++address, at += kDeviceRecordBytes) {
                M36Configuration::Device d;
                d.controller = controller;
                d.port = port;
                d.address = address;
                d.name = nameAt(b, at);
                d.signOnAtIpl = b[at + kSignOnAtIpl] == 0;
                if (!d.name.empty()) c.devices.push_back(std::move(d));
            }
    c.tape1 = nameAt(b, kTapes);
    c.tape2 = nameAt(b, kTapes + kNameStride);
    c.cartridge = nameAt(b, kTapes + 2 * kNameStride);
    c.diskette = nameAt(b, kTapes + 3 * kNameStride);
    for (std::size_t i = 0; i < c.lines.size(); ++i) c.lines[i] = nameAt(b, kLineNames + i * kNameStride);
    const bool any = !c.devices.empty() ||
                     std::any_of(c.controllers.begin(), c.controllers.end(), [](const std::string& s) { return !s.empty(); });
    if (!any) return std::nullopt;
    return c;
}

}  // namespace sim36::storage
