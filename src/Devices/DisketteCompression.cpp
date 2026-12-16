#include "Devices/DisketteCompression.h"

#include <algorithm>
#include <cstring>

namespace sim36::devices {

namespace {

// Slack past each buffer's nominal size; see small_ in the header.
constexpr int kSlack = 8;

// The first sector after the 8-sector diskette track that holds sequential
// sector ss (sequential sectors are 1-based; a 1024-byte track holds 8),
// as NuCompress computes it: ((ss - 1) / 8) * 8 + 8, signed and truncating
// (ffffffffc184a3f0..a408, ffffffffc184b4ec..b4fc).
int trackEnd(int ss)
{
    const int prior = ss - 1;
    return (prior / 8) * 8 + 8;
}

}  // namespace

DisketteCompression::DisketteCompression()
    : small_(static_cast<std::size_t>(kSmallBuffer + kSlack), 0), large_(static_cast<std::size_t>(kLargeBuffer + kSlack), 0)
{
}

// ---- the disk legs ---------------------------------------------------------------
//
// dasdread (ffffffffc184b040) and dasdwrite (ffffffffc184ab90): the disk IOB
// gets command A1 or A2 at +10, the sector count - 1 at +16..18 and the
// 1-based sector at +19..21, and NuDiskIo::execute runs it with the assist's
// own buffer.  The status it returns is stored at +06 as it is, 40 included:
// the disk IOB is a parameter block here and nothing is posted through it.
// Any status but 40 makes the leg fail with 1.

int DisketteCompression::dasdRead(CompressionIo& io)
{
    io.setDiskByte(kDiskOffCommand, kDiskRead);
    io.setDiskField24(kDiskOffCount, (chunk_ - 1) & 0xFFFFFF);
    io.setDiskField24(kDiskOffSector, sector_ & 0xFFFFFF);
    const int status = io.disk(small_.data(), kSmallBuffer);
    io.setDiskByte(kDiskOffStatus, static_cast<uint8_t>(status));
    return status == 0x40 ? 0 : 1;
}

int DisketteCompression::dasdWrite(CompressionIo& io)
{
    io.setDiskByte(kDiskOffCommand, kDiskWrite);
    io.setDiskField24(kDiskOffCount, (chunk_ - 1) & 0xFFFFFF);
    io.setDiskField24(kDiskOffSector, sector_ & 0xFFFFFF);
    const int status = io.disk(large_.data(), kLargeBuffer);
    io.setDiskByte(kDiskOffStatus, static_cast<uint8_t>(status));
    return status == 0x40 ? 0 : 1;
}

// What is left in large_ after `pending_` bytes went to the disk in whole
// sectors moves to the front (ffffffffc184aa28..aa80, ab00..ab5c).
void DisketteCompression::keepCarry()
{
    const int rest = (pending_ - chunk_ * kDiskSectorBytes) & 0xFFFF;
    result_ = 0;
    sector_ += chunk_;
    if (rest > 0) {
        carry_ = rest;
        std::memmove(large_.data(), large_.data() + (outPos_ - rest), static_cast<std::size_t>(rest));
    } else {
        carry_ = 0;
    }
    outPos_ = carry_;
}

// ---- expansion -----------------------------------------------------------------
//
// NuCompress::decompress (ffffffffc184a360).  The request names the first
// sequential sector of the compressed data at iob+1E and the number of
// sectors - 1 at iob+11..12; the disk IOB names the first disk sector.  The
// diskette is read a track at a time (8 sectors of 1024 bytes, or what is
// left of the first track), each piece is expanded, and the disk is written
// as whole 256-byte sectors become available.
int DisketteCompression::decompress(CompressionIo& io, CompressionIo::DisketteRequest& request)
{
    if (state_ == kUnfinished) state_ = 0;
    sector_ = io.diskField24(kDiskOffSector);
    remaining_ = (((request.countHigh & 0xFF) << 8) | (request.countLow & 0xFF)) + 1;
    request.countHigh = 0;
    end_ = (request.sequentialSector + remaining_) & 0xFFFF;

    while ((request.sequentialSector & 0xFFFF) < end_) {
        const int left = (trackEnd(request.sequentialSector) - request.sequentialSector + 1) & 0xFF;   // +96
        int countMinusOne, advance;
        if (left < remaining_) {
            countMinusOne = left - 1;
            advance = left;
        } else if (remaining_ > 7) {
            countMinusOne = 7;
            advance = left;
        } else {
            countMinusOne = remaining_ - 1;
            advance = remaining_;
        }
        request.command = kReadData;
        request.countLow = countMinusOne & 0xFF;
        request.data = small_.data() + inPos_;
        request.capacity = kSmallBuffer - inPos_;
        const int code = io.diskette(request);
        if (code != 0) return code;
        length_ = ((request.countLow << 10) + kDisketteSectorBytes) & 0xFFFF;
        result_ = bigger(io);
        if (result_ != 0) return result_;
        request.sequentialSector = (request.sequentialSector + advance) & 0xFFFF;
        remaining_ -= advance;
    }

    // Something is still held back: an incomplete record at the end of the
    // diskette data, or bytes short of a disk sector.  The state survives
    // to the next request, which goes on from here.
    if ((carry_ > 0 || inPos_ > 0) && remaining_ == 0) state_ = kUnfinished;
    io.setDiskField24(kDiskOffSector, sector_ & 0xFFFFFF);
    return 0;
}

// NuCompress::bigger (ffffffffc184a710): expand small_[0, length_) into
// large_, writing 0x8000 bytes to the disk whenever that many are waiting
// and every whole sector at the end.  An incomplete record (a literal whose
// bytes are not all here, or a repeat whose byte is not) moves to the front
// of small_ and the next piece is read in behind it.
int DisketteCompression::bigger(CompressionIo& io)
{
    const int held = inPos_;
    inPos_ = 0;
    length_ = (length_ + held) & 0xFFFF;
    pending_ = 0;
    fill_ = 0;
    index_ = 1;   // 1-based position of the control byte
    bool incomplete = false;
    if (length_ >= 1) {
        for (;;) {
            const int p = inPos_;
            const int control = small_[static_cast<std::size_t>(p)];
            const int kind = control & 0xC0;
            const int n = control & 0x3F;
            inPos_ = p + 1;
            if (kind == 0x00) {
                if (n != 0) {
                    if (n > length_ - index_) {
                        const int keep = length_ - (index_ - 1);
                        std::memmove(small_.data(), small_.data() + p, static_cast<std::size_t>(keep));
                        inPos_ = keep;
                        incomplete = true;
                        break;
                    }
                    std::memcpy(large_.data() + outPos_, small_.data() + p + 1, static_cast<std::size_t>(n));
                    inPos_ += n;
                    index_ += n;
                    outPos_ += n;
                }
            } else if (kind == 0x80) {
                std::memset(large_.data() + outPos_, 0x40, static_cast<std::size_t>(n));
                outPos_ += n;
            } else if (kind == 0xC0) {
                if (index_ >= length_) {
                    small_[0] = small_[static_cast<std::size_t>(p)];
                    inPos_ = 1;
                    incomplete = true;
                    break;
                }
                fill_ = small_[static_cast<std::size_t>(p) + 1];
                std::memset(large_.data() + outPos_, fill_, static_cast<std::size_t>(n));
                inPos_ = p + 2;
                index_ += 1;
                outPos_ += n;
            } else {
                // 01: one byte, copied once.  When that byte is the next to
                // last one in the piece, the last byte is copied too
                // (ffffffffc184a9c8..aa08).  Nothing bounds the read of the
                // byte itself.
                large_[static_cast<std::size_t>(outPos_)] = small_[static_cast<std::size_t>(p) + 1];
                index_ += 1;
                outPos_ += 1;
                inPos_ = p + 2;
                if (index_ == length_ - 1) {
                    large_[static_cast<std::size_t>(outPos_)] = small_[static_cast<std::size_t>(p) + 2];
                    index_ += 1;
                    outPos_ += 1;
                    inPos_ = p + 3;
                }
            }
            if (outPos_ >= kFlushBytes) {
                chunk_ = kFlushBytes / kDiskSectorBytes;
                pending_ = outPos_;
                if (dasdWrite(io) != 0) {
                    result_ = 1 | 0xFF00;
                    return result_;
                }
                // dasdwrite went first, so keepCarry's arithmetic is the
                // 0x8000 the flush took.
                keepCarry();
            }
            index_ += 1;
            if (index_ > length_) break;
        }
    }
    if (!incomplete) inPos_ = 0;

    pending_ = outPos_;
    if (pending_ > 255) {
        chunk_ = (pending_ / kDiskSectorBytes) & 0xFF;
        if (dasdWrite(io) != 0) {
            result_ = 1 | 0xF000;
            return result_;
        }
        keepCarry();
    }
    return 0;
}

// ---- compression ---------------------------------------------------------------
//
// NuCompress::compress (ffffffffc184ace0).  The disk IOB names the first
// disk sector and the number of sectors - 1; the request names the first
// sequential sector of the diskette file.  Unless iob+08 bit 0x08 is on, the
// IOB's own data buffer is written first as one sector.  Then the disk is
// read 32 sectors at a time and each piece compressed; whole diskette
// sectors are written as they fill, and the last piece's partial sector,
// padded with x'00', ends the file.
int DisketteCompression::compress(CompressionIo& io, CompressionIo::DisketteRequest& request)
{
    if (state_ == kUnfinished) {
        result_ = smaller(io, request);
        if (mode_ == Mode::Done) return result_;
    }
    if ((request.flags & kFlagNoHeader) == 0) {
        request.countHigh = 0;
        request.countLow = 0;
        request.command = kWriteData;
        const int code = io.diskette(request);
        if (code != 0) return code;
        request.sequentialSector = (request.sequentialSector + 1) & 0xFFFF;
    }
    request.data = large_.data();
    request.capacity = kLargeBuffer;
    sector_ = io.diskField24(kDiskOffSector);
    remaining_ = io.diskField24(kDiskOffCount) + 1;
    request.command = kWriteData;

    auto unfinished = [&](int code) {
        // ffffffffc184ae3c / ffffffffc184af68: the diskette is full.  The
        // disk IOB is left naming what is still to be read.
        if (state_ != kUnfinished) return code;
        result_ = kEndOfVolume;
        sector_ += chunk_;
        remaining_ -= chunk_;
        io.setDiskField24(kDiskOffSector, sector_ & 0xFFFFFF);
        if (remaining_ > 0) io.setDiskField24(kDiskOffCount, (remaining_ - 1) & 0xFFFFFF);
        return result_;
    };

    while (remaining_ > kDiskSectorsPerPiece) {
        chunk_ = kDiskSectorsPerPiece;
        if (dasdRead(io) != 0) {
            result_ = 1 | 0xF000;
            return result_;
        }
        result_ = 0;
        length_ = kDiskSectorsPerPiece * kDiskSectorBytes;
        mode_ = Mode::Middle;
        result_ = smaller(io, request);
        if (result_ != 0) return unfinished(result_);
        remaining_ -= chunk_;
        sector_ += chunk_;
    }
    if (remaining_ == 0) return 0;
    chunk_ = remaining_ & 0xFF;
    if (dasdRead(io) != 0) {
        result_ = 1 | 0xF000;
        return result_;
    }
    result_ = 0;
    mode_ = Mode::Last;
    length_ = (chunk_ << 8) & 0xFFFF;
    result_ = smaller(io, request);
    if (result_ != 0) return unfinished(result_);
    sector_ += chunk_;
    remaining_ -= chunk_;
    return remaining_ != 0 ? 1 : 0;
}

// One diskette write of countMinusOne + 1 sectors from wherever the request
// points.
int DisketteCompression::disketteWrite(CompressionIo& io, CompressionIo::DisketteRequest& request, int countMinusOne)
{
    request.countLow = countMinusOne & 0xFF;
    request.countHigh = 0;
    return io.diskette(request);
}

// NuCompress::smaller (ffffffffc184b230).
int DisketteCompression::smaller(CompressionIo& io, CompressionIo::DisketteRequest& request)
{
    if (state_ == kUnfinished) {
        // The request that found the diskette full is being continued on
        // the next diskette (ffffffffc184b248..b4a0).  The write goes from
        // wherever THIS request's data address points: nurdsetup set it to
        // the IOB's own buffer, and smaller() runs before compress() points
        // it at the output.
        state_ = 0;
        if (mode_ == Mode::Last) {
            int sectors = (outLength_ >> 10) + 1;
            int countMinusOne = outLength_ >> 10;
            if (countMinusOne + request.sequentialSector > kLastSequentialSector) {
                state_ = kUnfinished;
                sectors = kLastSequentialSector + 1 - request.sequentialSector;
                countMinusOne = sectors - 1;
            }
            written_ = sectors;
            const int code = disketteWrite(io, request, countMinusOne);
            if (code != 0) return code;
            if (state_ == kUnfinished) {
                resumeAt_ = sectors * kDisketteSectorBytes;
                request.data = large_.data() + resumeAt_;
                request.capacity = kLargeBuffer - resumeAt_;
                outLength_ = (outLength_ - sectors * kDisketteSectorBytes) & 0xFFFF;
                return kEndOfVolume;
            }
            mode_ = Mode::Done;
            return 0;
        }
        int sectors = outLength_ >> 10;
        written_ = sectors;
        if (sectors == 0) {
            request.data = large_.data();
            request.capacity = kLargeBuffer;
            outPos_ = outLength_;
            return 0;
        }
        if (sectors + request.sequentialSector > kLastSequentialSector) {
            state_ = kUnfinished;
            sectors = kLastSequentialSector + 1 - request.sequentialSector;
            written_ = sectors;
        }
        const int code = disketteWrite(io, request, sectors - 1);
        if (code != 0) return code;
        if (state_ == kUnfinished) {
            resumeAt_ = sectors * kDisketteSectorBytes;
            request.data = large_.data() + resumeAt_;
            request.capacity = kLargeBuffer - resumeAt_;
            outLength_ = (outLength_ - sectors * kDisketteSectorBytes) & 0xFFFF;
            return kEndOfVolume;
        }
        request.data = large_.data();
        request.capacity = kLargeBuffer;
        outLength_ = (outLength_ - sectors * kDisketteSectorBytes) & 0xFFFF;
        outPos_ = outLength_;
        return 0;
    }

    // A new piece: small_[0, length_) is compressed onto the end of
    // large_, whose next 8328 bytes are cleared first.
    inPos_ = 0;
    fill_ = 0;
    count_ = 0;
    index_ = 0;
    {
        const int clear = std::min(kClearAhead, static_cast<int>(large_.size()) - outPos_);
        if (clear > 0) std::memset(large_.data() + outPos_, 0, static_cast<std::size_t>(clear));
    }
    if (index_ < length_) scan();

    const int full = outLength_ >> 10;
    if (full + request.sequentialSector > kLastSequentialSector) mode_ = Mode::Middle;
    else if (mode_ == Mode::Last) {
        // The last piece: every sector that holds output, the partial one
        // too (ffffffffc184b854..b930).
        int sectors = full + 1;
        int countMinusOne = full;
        if (full + request.sequentialSector > kLastSequentialSector) {
            state_ = kUnfinished;
            sectors = kLastSequentialSector + 1 - request.sequentialSector;
            countMinusOne = sectors - 1;
        }
        written_ = sectors;
        const int code = disketteWrite(io, request, countMinusOne);
        if (code != 0) return code;
        if (state_ != kUnfinished) return 0;
        resumeAt_ = sectors * kDisketteSectorBytes;
        request.data = large_.data() + resumeAt_;
        request.capacity = kLargeBuffer - resumeAt_;
        outLength_ = (outLength_ - sectors * kDisketteSectorBytes) & 0xFFFF;
        return 2;
    } else if (mode_ != Mode::Middle) {
        return 0;
    }

    // A middle piece: the whole sectors go, the rest moves to the front
    // (ffffffffc184b94c..ba60).
    int sectors = outLength_ >> 10;
    written_ = sectors;
    if (sectors > 0) {
        if (sectors + request.sequentialSector > kLastSequentialSector) {
            state_ = kUnfinished;
            sectors = kLastSequentialSector + 1 - request.sequentialSector;
            written_ = sectors;
        }
        const int code = disketteWrite(io, request, sectors - 1);
        request.sequentialSector = (request.sequentialSector + sectors) & 0xFFFF;
        if (code != 0) return code;
        const int rest = (outLength_ - sectors * kDisketteSectorBytes) & 0xFFFF;
        if (rest > 0) {
            carry_ = rest;
            std::memmove(large_.data(), large_.data() + (outPos_ - rest), static_cast<std::size_t>(rest));
        } else {
            carry_ = 0;
        }
        outPos_ = carry_;
        outLength_ = carry_;
    }
    return state_ == kUnfinished ? 2 : 0;
}

// The compressor's loop over one piece (ffffffffc184b530..b81c).  budget_
// counts toward 63, the largest record; it starts above 0 within 63 bytes
// of the end of the piece so that no record reaches past it.
void DisketteCompression::scan()
{
    auto in = [this](int at) { return static_cast<int>(small_[static_cast<std::size_t>(at)]); };
    auto put = [this](int value) {
        if (outPos_ >= kLargeBuffer) return;   // cannot happen: a piece never outgrows the clearance
        large_[static_cast<std::size_t>(outPos_)] = static_cast<uint8_t>(value);
        outPos_ += 1;
        outLength_ = (outLength_ + 1) & 0xFFFF;
    };
    do {
        const int p = inPos_;
        const int nearEnd = length_ - 63;
        budget_ = index_ < nearEnd ? 0 : index_ - nearEnd;
        const int c = in(p);
        if (c == in(p + 1) && budget_ < 61 && c == in(p + 2)) {
            // Three or more equal bytes: a run.
            inPos_ = p + 3;
            count_ = 3;
            budget_ += 3;
            index_ += 3;
            if (c != 0x40) fill_ = c;
            while (in(inPos_) == c && budget_ < 63) {
                index_ += 1;
                budget_ += 1;
                count_ += 1;
                inPos_ += 1;
            }
            if (c == 0x40) {
                put(count_ | 0x80);
            } else {
                put(count_ | 0xC0);
                put(fill_);
            }
            count_ = 0;
        } else {
            // A literal: its control byte is filled in when it ends, at a
            // run of three that the budget still has room for, or at 63.
            const int control = outPos_;
            put(0);
            while (budget_ < 63) {
                index_ += 1;
                budget_ += 1;
                count_ += 1;
                const int at = inPos_;
                put(in(at));
                inPos_ = at + 1;
                if (in(at + 1) == in(at + 2) && in(at + 1) == in(at + 3) && budget_ < 61) break;
            }
            large_[static_cast<std::size_t>(control)] = static_cast<uint8_t>(count_ & 0x3F);
            count_ = 0;
        }
    } while (index_ < length_);
}

// ---- checkpoint ----------------------------------------------------------------

namespace {

void put32(std::vector<uint8_t>& o, int v)
{
    for (int s = 24; s >= 0; s -= 8) o.push_back(static_cast<uint8_t>((static_cast<uint32_t>(v) >> s) & 0xFF));
}

bool get32(const std::vector<uint8_t>& in, std::size_t& at, int& v)
{
    if (at + 4 > in.size()) return false;
    uint32_t x = 0;
    for (int i = 0; i < 4; ++i) x = (x << 8) | in[at++];
    v = static_cast<int>(x);
    return true;
}

}  // namespace

std::vector<uint8_t> DisketteCompression::serialize() const
{
    std::vector<uint8_t> o;
    const int fields[] = {state_, inPos_, outPos_, length_, index_, budget_, count_, fill_, outLength_, carry_, chunk_,
                          sector_, remaining_, end_, pending_, result_, written_, static_cast<int>(mode_), resumeAt_};
    for (int f : fields) put32(o, f);
    o.insert(o.end(), small_.begin(), small_.end());
    o.insert(o.end(), large_.begin(), large_.end());
    return o;
}

bool DisketteCompression::deserialize(const std::vector<uint8_t>& bytes, DisketteCompression& out)
{
    std::size_t at = 0;
    int v[19];
    for (int& f : v)
        if (!get32(bytes, at, f)) return false;
    if (bytes.size() - at != out.small_.size() + out.large_.size()) return false;
    out.state_ = static_cast<uint8_t>(v[0]);
    out.inPos_ = v[1];
    out.outPos_ = v[2];
    out.length_ = v[3];
    out.index_ = v[4];
    out.budget_ = v[5];
    out.count_ = v[6];
    out.fill_ = v[7];
    out.outLength_ = v[8];
    out.carry_ = v[9];
    out.chunk_ = v[10];
    out.sector_ = v[11];
    out.remaining_ = v[12];
    out.end_ = v[13];
    out.pending_ = v[14];
    out.result_ = v[15];
    out.written_ = v[16];
    if (v[17] < 0 || v[17] > 3) return false;
    out.mode_ = static_cast<Mode>(v[17]);
    out.resumeAt_ = v[18];
    if (out.inPos_ < 0 || out.inPos_ > kSmallBuffer || out.outPos_ < 0 || out.outPos_ > kLargeBuffer) return false;
    std::copy(bytes.begin() + static_cast<std::ptrdiff_t>(at),
              bytes.begin() + static_cast<std::ptrdiff_t>(at + out.small_.size()), out.small_.begin());
    std::copy(bytes.begin() + static_cast<std::ptrdiff_t>(at + out.small_.size()), bytes.end(), out.large_.begin());
    return true;
}

}  // namespace sim36::devices
