#include "Storage/SimhTapeBackend.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <system_error>

#include <fmt/format.h>

#include "Storage/TapeManifest.h"

namespace sim36::storage {

namespace fs = std::filesystem;

namespace {

std::uint32_t le32(const unsigned char* b)
{
    return static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8) |
           (static_cast<std::uint32_t>(b[2]) << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
}

void putLe32(std::vector<uint8_t>& out, std::uint32_t value)
{
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
    out.push_back(static_cast<uint8_t>(value >> 16));
    out.push_back(static_cast<uint8_t>(value >> 24));
}

void putAwsHeader(std::vector<uint8_t>& out, std::uint32_t length, std::uint32_t previous, std::uint8_t flags)
{
    out.push_back(static_cast<uint8_t>(length));
    out.push_back(static_cast<uint8_t>(length >> 8));
    out.push_back(static_cast<uint8_t>(previous));
    out.push_back(static_cast<uint8_t>(previous >> 8));
    out.push_back(flags);
    out.push_back(0);
}

bool readAt(std::istream& in, std::uint64_t offset, unsigned char* into, std::size_t length)
{
    in.clear();
    in.seekg(static_cast<std::streamoff>(offset));
    in.read(reinterpret_cast<char*>(into), static_cast<std::streamsize>(length));
    return static_cast<std::size_t>(in.gcount()) == length;
}

std::string hostError() { return std::strerror(errno); }

}  // namespace

bool SimhTapeBackend::isAwsPath(const std::string& path)
{
    std::string ext = fs::path(path).extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".aws";
}

const char* SimhTapeBackend::framingName(Framing f)
{
    switch (f) {
        case Framing::Simh: return "SIMH";
        case Framing::SimhUnpadded: return "SIMH, unpadded";
        case Framing::Aws: return "AWSTAPE";
    }
    return "?";
}

std::unique_ptr<SimhTapeBackend> SimhTapeBackend::open(const std::string& path, bool readOnly, std::string& reason,
                                                       bool create)
{
    reason.clear();
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        reason = path + " is a directory, not a tape image file";
        return nullptr;
    }
    if (!fs::exists(path, ec)) {
        if (readOnly) {
            reason = path + " does not exist";
            return nullptr;
        }
        if (!create) {
            reason = path + " does not exist; a blank tape is created only when asked for (`tape load <path> new`)";
            return nullptr;
        }
        std::ofstream blank(path, std::ios::binary | std::ios::app);
        if (!blank) {
            reason = path + ": " + hostError();
            return nullptr;
        }
    }
    if (!fs::is_regular_file(path, ec)) {
        reason = path + " is not a regular file";
        return nullptr;
    }

    std::string note;
    if (!readOnly) {
        // Probe the host: a file the host will not let us write is a
        // write-protected cartridge, and the guest must see it as one
        // rather than have its writes fail half-way.
        std::fstream probe(path, std::ios::binary | std::ios::in | std::ios::out);
        if (!probe) {
            note = fmt::format("{} is not writable by the host ({}); mounted read-only (write-protected)", path,
                               hostError());
            readOnly = true;
        }
    }

    auto tape = std::unique_ptr<SimhTapeBackend>(new SimhTapeBackend(path, readOnly));
    tape->mountNote_ = note;
    tape->framing_ = isAwsPath(path) ? Framing::Aws : Framing::Simh;
    try {
        tape->openStream();
    } catch (const std::exception& e) {
        reason = e.what();
        return nullptr;
    }
    if (!tape->index(reason)) return nullptr;
    tape->discoverVolumeId();
    return tape;
}

void SimhTapeBackend::openStream()
{
    file_.close();
    file_.clear();
    std::ios::openmode mode = std::ios::binary | std::ios::in;
    if (!readOnly_) mode |= std::ios::out;
    file_.open(path_, mode);
    if (!file_) throw TapeIoError(path_ + ": " + hostError());
}

bool SimhTapeBackend::index(std::string& reason)
{
    std::error_code ec;
    fileSize_ = fs::file_size(path_, ec);
    if (ec) {
        reason = path_ + ": " + ec.message();
        return false;
    }
    if (framing_ == Framing::Aws) return indexAws(reason);
    if (indexSimh(true, reason)) {
        framing_ = Framing::Simh;
        return true;
    }
    // Some writers leave the odd-length pad byte out.  Walk again without
    // it; when that fails too, the padded walk's complaint is the one shown.
    std::string unpaddedReason;
    if (indexSimh(false, unpaddedReason)) {
        framing_ = Framing::SimhUnpadded;
        reason.clear();
        return true;
    }
    return false;
}

bool SimhTapeBackend::indexSimh(bool padded, std::string& reason)
{
    items_.clear();
    cursor_ = 0;
    const std::uint64_t size = fileSize_;
    std::uint64_t pos = 0;
    while (pos < size) {
        unsigned char word[4];
        if (size - pos < 4 || !readAt(file_, pos, word, 4)) {
            reason = fmt::format("truncated SIMH record marker at byte {}", pos);
            return false;
        }
        const std::uint32_t marker = le32(word);
        if (marker == kTapeMark) {
            Item mark;
            mark.mark = true;
            mark.start = pos;
            items_.push_back(mark);
            pos += 4;
            continue;
        }
        // End of medium: the logical end of the tape.  Whatever follows is
        // not on the tape, and the next write replaces it.
        if (marker == kEndOfMedium) break;
        if (marker == kEraseGap) {
            pos += 4;
            continue;
        }
        if (marker == kForwardHalfGap) {
            // A half gap is half a marker long: the next marker begins two
            // bytes on.
            pos += 2;
            continue;
        }

        const std::uint32_t flags = marker & ~kLengthMask;
        if (flags != 0 && flags != kErrorFlag) {
            reason = fmt::format("unsupported SIMH record flags 0x{:08X} at byte {}", flags, pos);
            return false;
        }
        const std::uint32_t length = marker & kLengthMask;
        const std::uint64_t pad = padded ? (length & 1U) : 0;
        if (length == 0 || 4 + static_cast<std::uint64_t>(length) + pad + 4 > size - pos) {
            reason = fmt::format("truncated SIMH record of {} byte(s) at byte {}", length, pos);
            return false;
        }
        const std::uint64_t trailerAt = pos + 4 + length + pad;
        if (!readAt(file_, trailerAt, word, 4)) {
            reason = fmt::format("missing SIMH record trailer at byte {}", trailerAt);
            return false;
        }
        const std::uint32_t trailer = le32(word);
        if (trailer != marker) {
            reason = fmt::format("SIMH record marker mismatch at byte {}: 0x{:08X} != 0x{:08X}", trailerAt, marker,
                                 trailer);
            return false;
        }
        Item item;
        item.start = pos;
        item.dataOffset = pos + 4;
        item.length = length;
        item.recordError = flags == kErrorFlag;
        items_.push_back(item);
        pos = trailerAt + 4;
    }
    dataEnd_ = std::min(pos, size);
    return true;
}

bool SimhTapeBackend::indexAws(std::string& reason)
{
    items_.clear();
    cursor_ = 0;
    const std::uint64_t size = fileSize_;
    std::uint64_t pos = 0;
    bool open = false;
    Item record;
    while (pos < size) {
        unsigned char h[kAwsHeader];
        if (size - pos < static_cast<std::uint64_t>(kAwsHeader) || !readAt(file_, pos, h, kAwsHeader)) {
            reason = fmt::format("{} stray byte(s) after the last AWSTAPE chunk at byte {}", size - pos, pos);
            return false;
        }
        const std::uint32_t length = static_cast<std::uint32_t>(h[0]) | (static_cast<std::uint32_t>(h[1]) << 8);
        const std::uint8_t flags = h[4];
        if ((flags & ~(kAwsNewRecord | kAwsTapeMark | kAwsEndOfRecord)) != 0 || h[5] != 0) {
            reason = fmt::format("undecoded AWSTAPE chunk flags {:02X}{:02X} at byte {}", flags, h[5], pos);
            return false;
        }
        const std::uint64_t next = pos + kAwsHeader + length;
        if (next > size) {
            reason = fmt::format("the {}-byte AWSTAPE chunk at byte {} runs past the end of the file", length, pos);
            return false;
        }
        if ((flags & kAwsTapeMark) != 0) {
            if (open) {
                reason = fmt::format("an AWSTAPE tape mark at byte {} cuts the record begun at byte {}", pos,
                                     record.start);
                return false;
            }
            if (length != 0) {
                reason = fmt::format("an AWSTAPE tape mark at byte {} carries {} byte(s)", pos, length);
                return false;
            }
            Item mark;
            mark.mark = true;
            mark.start = pos;
            items_.push_back(mark);
        } else {
            const bool begins = (flags & kAwsNewRecord) != 0;
            if (begins == open) {
                reason = begins ? fmt::format("an AWSTAPE chunk at byte {} begins a record while the one at byte {} "
                                              "is open",
                                              pos, record.start)
                                : fmt::format("an AWSTAPE chunk at byte {} continues a record none began", pos);
                return false;
            }
            if (begins) {
                record = Item();
                record.start = pos;
                record.dataOffset = pos + kAwsHeader;
                open = true;
            }
            record.length += length;
            record.lastChunk = length;
            if ((flags & kAwsEndOfRecord) != 0) {
                if (record.length == 0) {
                    reason = fmt::format("an empty AWSTAPE record at byte {}", record.start);
                    return false;
                }
                items_.push_back(record);
                open = false;
            }
        }
        pos = next;
    }
    if (open) {
        reason = fmt::format("the AWSTAPE record begun at byte {} is never closed", record.start);
        return false;
    }
    dataEnd_ = pos;
    return true;
}

bool SimhTapeBackend::readItem(const Item& item, std::vector<uint8_t>& data, std::string& reason)
{
    data.assign(item.length, 0);
    if (framing_ != Framing::Aws) {
        if (readAt(file_, item.dataOffset, data.data(), data.size())) return true;
        reason = path_ + ": the tape changed or was truncated while mounted";
        return false;
    }
    std::uint64_t at = item.start;
    std::size_t got = 0;
    while (got < data.size()) {
        unsigned char h[kAwsHeader];
        if (!readAt(file_, at, h, kAwsHeader)) break;
        const std::size_t length = static_cast<std::size_t>(h[0]) | (static_cast<std::size_t>(h[1]) << 8);
        const std::size_t take = std::min(length, data.size() - got);
        if (!readAt(file_, at + kAwsHeader, data.data() + got, take)) break;
        got += take;
        at += kAwsHeader + length;
    }
    if (got == data.size()) return true;
    reason = path_ + ": the tape changed or was truncated while mounted";
    return false;
}

void SimhTapeBackend::discoverVolumeId()
{
    volumeId_.clear();
    if (items_.empty() || items_.front().mark || items_.front().length != 80) return;
    std::vector<uint8_t> record;
    std::string reason;
    if (!readItem(items_.front(), record, reason) || record.size() != 80 || record[0] != 0xE5 ||
        record[1] != 0xD6 || record[2] != 0xD3 || record[3] != 0xF1)
        return;
    volumeId_ = TapeLabel::decodeVol1(record, 0).value("volumeId", std::string());
}

void SimhTapeBackend::load()
{
    cursor_ = 0;
    loaded_ = true;
}

void SimhTapeBackend::unload()
{
    if (loaded_) sync();
    loaded_ = false;
}

void SimhTapeBackend::rewind() { cursor_ = 0; }

void SimhTapeBackend::sync()
{
    if (readOnly_ || !file_.is_open()) return;
    file_.flush();
    if (!file_) {
        file_.clear();
        throw TapeIoError(path_ + ": " + hostError());
    }
}

TapeResult SimhTapeBackend::readBlock(std::vector<uint8_t>& data)
{
    data.clear();
    if (!loaded_) return TapeResult::NotReady;
    if (cursor_ >= items_.size()) return TapeResult::EndOfData;
    const Item item = items_[cursor_++];
    if (item.mark) return TapeResult::TapeMark;
    std::string reason;
    if (!readItem(item, data, reason)) {
        --cursor_;
        data.clear();
        throw TapeIoError(reason);
    }
    return item.recordError ? TapeResult::RecordError : TapeResult::Ok;
}

TapeResult SimhTapeBackend::writeBlock(const uint8_t* data, int offset, int length)
{
    if (!loaded_) return TapeResult::NotReady;
    if (readOnly_) return TapeResult::WriteProtected;
    if (data == nullptr || offset < 0 || length < 1 || static_cast<std::uint32_t>(length) > kLengthMask)
        return TapeResult::InvalidArgument;
    appendAtHead(data + offset, static_cast<std::uint32_t>(length));
    return TapeResult::Ok;
}

TapeResult SimhTapeBackend::writeTapeMark()
{
    if (!loaded_) return TapeResult::NotReady;
    if (readOnly_) return TapeResult::WriteProtected;
    appendAtHead(nullptr, 0);
    return TapeResult::Ok;
}

void SimhTapeBackend::appendAtHead(const uint8_t* data, std::uint32_t length)
{
    const std::uint64_t pos = cursor_ < items_.size() ? items_[cursor_].start : dataEnd_;
    const bool atLoadPoint = cursor_ == 0;

    Item item;
    item.start = pos;
    item.mark = data == nullptr;
    item.length = length;
    std::vector<uint8_t> bytes;
    if (framing_ == Framing::Aws) {
        std::uint32_t previous = cursor_ > 0 ? items_[cursor_ - 1].lastChunk : 0;
        if (item.mark) {
            putAwsHeader(bytes, 0, previous, kAwsTapeMark);
        } else {
            item.dataOffset = pos + kAwsHeader;
            for (std::uint32_t done = 0; done < length;) {
                const std::uint32_t chunk = std::min(kAwsChunk, length - done);
                const std::uint8_t flags = static_cast<std::uint8_t>((done == 0 ? kAwsNewRecord : 0) |
                                                                     (done + chunk == length ? kAwsEndOfRecord : 0));
                putAwsHeader(bytes, chunk, previous, flags);
                bytes.insert(bytes.end(), data + done, data + done + chunk);
                previous = chunk;
                item.lastChunk = chunk;
                done += chunk;
            }
        }
    } else if (item.mark) {
        putLe32(bytes, kTapeMark);
    } else {
        item.dataOffset = pos + 4;
        putLe32(bytes, length);
        bytes.insert(bytes.end(), data, data + length);
        if (framing_ == Framing::Simh && (length & 1U) != 0) bytes.push_back(0);
        putLe32(bytes, length);
    }

    // Tape semantics: a write erases everything ahead of the head.  The
    // records ahead leave the index first, so a failure below cannot leave
    // the index naming bytes that are no longer on the file.
    items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(cursor_), items_.end());
    dataEnd_ = pos;
    std::error_code ec;
    if (fileSize_ > pos) {
        file_.close();
        fs::resize_file(path_, pos, ec);
        if (!ec) fileSize_ = pos;
        openStream();
        if (ec) throw TapeIoError(path_ + ": cannot truncate the tape: " + ec.message());
    }
    file_.clear();
    file_.seekp(static_cast<std::streamoff>(pos));
    file_.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file_.flush();
    if (!file_) {
        const std::string why = hostError();
        file_.close();
        fs::resize_file(path_, pos, ec);
        fileSize_ = fs::file_size(path_, ec);
        if (ec) fileSize_ = pos;
        openStream();
        throw TapeIoError(path_ + ": cannot write the tape: " + why);
    }
    items_.push_back(item);
    cursor_ = items_.size();
    dataEnd_ = fileSize_ = pos + bytes.size();
    if (atLoadPoint) discoverVolumeId();
}

TapeResult SimhTapeBackend::spaceRecords(int count, int& spaced)
{
    spaced = 0;
    if (!loaded_) return TapeResult::NotReady;
    if (count >= 0) {
        while (spaced < count) {
            if (cursor_ >= items_.size()) return TapeResult::EndOfData;
            if (items_[cursor_].mark) return TapeResult::TapeMark;
            ++cursor_;
            ++spaced;
        }
        return TapeResult::Ok;
    }
    while (spaced < -count) {
        if (cursor_ == 0) return TapeResult::BeginningOfTape;
        if (items_[cursor_ - 1].mark) return TapeResult::TapeMark;
        --cursor_;
        ++spaced;
    }
    return TapeResult::Ok;
}

TapeResult SimhTapeBackend::spaceFiles(int count, int& spaced)
{
    spaced = 0;
    if (!loaded_) return TapeResult::NotReady;
    if (count >= 0) {
        while (spaced < count) {
            if (!forwardToAfterNextMark()) return TapeResult::EndOfData;
            ++spaced;
        }
        return TapeResult::Ok;
    }
    while (spaced < -count) {
        if (!backwardToStartOfFile()) return TapeResult::BeginningOfTape;
        ++spaced;
    }
    return TapeResult::Ok;
}

bool SimhTapeBackend::forwardToAfterNextMark()
{
    while (cursor_ < items_.size()) {
        const bool mark = items_[cursor_++].mark;
        if (mark) return true;
    }
    return false;
}

bool SimhTapeBackend::backwardToStartOfFile()
{
    if (cursor_ == 0) return false;
    if (items_[cursor_ - 1].mark) --cursor_;
    while (cursor_ > 0 && !items_[cursor_ - 1].mark) --cursor_;
    return true;
}

TapePosition SimhTapeBackend::readPosition() const
{
    TapePosition result;
    for (std::size_t i = 0; i < cursor_ && i < items_.size(); ++i) {
        if (items_[i].mark) {
            ++result.fileNumber;
            result.blockNumber = 0;
        } else {
            ++result.blockNumber;
        }
    }
    result.beginningOfTape = cursor_ == 0;
    result.endOfData = cursor_ >= items_.size();
    result.atTapeMark = cursor_ < items_.size() && items_[cursor_].mark;
    return result;
}

}  // namespace sim36::storage
