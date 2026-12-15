// A single-file tape container exposed as a generic tape backend: SIMH .tap
// or, for a file named .aws, AWSTAPE.
//
// SIMH: each data record is a 32-bit little-endian length, its bytes, one
// padding byte when the length is odd, and the same length again.  A zero
// length word is a tape mark.  Images written without the odd-length pad
// byte are accepted too (the walk is retried without it) and are written
// back the same way.  0xFFFFFFFF (end of medium) is the logical end: nothing
// after it is indexed, and the next write replaces it.  Erase gaps
// (0xFFFFFFFE) and forward half-gaps (0xFFFEFFFF) are skipped.  The SIMH
// error flag (0x80000000) is retained and reported as
// TapeResult::RecordError when that record is read.
//
// AWSTAPE: every record is one or more chunks behind a 6-byte header
// (u16 LE chunk length, u16 LE previous chunk length, flags1, flags2).
// Flags1 0x80 opens a record, 0x20 closes it, 0x40 is a tape mark.  No pad,
// no trailer; the end of the file is the end of data.
//
// The file extension decides the framing; a blank file takes the form its
// name gives.  Writes go straight through to the file: the image is
// truncated at the head and the new record appended, so a host crash loses
// at most the block being written.
#pragma once

#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "Storage/TapeBackend.h"

namespace sim36::storage {

class SimhTapeBackend : public ITapeBackend {
public:
    static constexpr std::uint32_t kTapeMark = 0x00000000U;
    static constexpr std::uint32_t kEndOfMedium = 0xFFFFFFFFU;
    static constexpr std::uint32_t kEraseGap = 0xFFFFFFFEU;
    static constexpr std::uint32_t kForwardHalfGap = 0xFFFEFFFFU;
    static constexpr std::uint32_t kErrorFlag = 0x80000000U;
    static constexpr std::uint32_t kLengthMask = 0x00FFFFFFU;

    static constexpr int kAwsHeader = 6;
    static constexpr std::uint32_t kAwsChunk = 0xFFFF;
    static constexpr std::uint8_t kAwsNewRecord = 0x80;
    static constexpr std::uint8_t kAwsTapeMark = 0x40;
    static constexpr std::uint8_t kAwsEndOfRecord = 0x20;

    enum class Framing { Simh, SimhUnpadded, Aws };

    // True when `path` names an AWSTAPE image (extension .aws, any case).
    static bool isAwsPath(const std::string& path);

    // A missing path is refused unless `create` asks for a blank tape, which
    // is then created as an empty file.  A zero-length regular file is
    // already a valid empty tape.  A writable open that the host refuses to
    // write is mounted read-only and says why in mountNote().  Directories
    // are refused; backend selection belongs to openTapeBackend().
    static std::unique_ptr<SimhTapeBackend> open(const std::string& path, bool readOnly, std::string& reason,
                                                 bool create = false);

    const std::string& path() const override { return path_; }
    bool readOnly() const override { return readOnly_; }
    bool loaded() const override { return loaded_; }
    std::string volumeId() const override { return volumeId_; }
    std::string mountNote() const override { return mountNote_; }
    Framing framing() const { return framing_; }
    static const char* framingName(Framing f);

    void load() override;
    void unload() override;
    void rewind() override;
    TapeResult readBlock(std::vector<uint8_t>& data) override;
    TapeResult writeBlock(const uint8_t* data, int offset, int length) override;
    TapeResult writeTapeMark() override;
    TapeResult spaceRecords(int count, int& spaced) override;
    TapeResult spaceFiles(int count, int& spaced) override;
    TapePosition readPosition() const override;
    // Writes are already on the file; this only flushes the host stream.
    void sync() override;

private:
    struct Item {
        bool mark = false;
        bool recordError = false;
        std::uint64_t start = 0;       // the record's first header byte
        std::uint64_t dataOffset = 0;  // SIMH: the record's first data byte
        std::uint32_t length = 0;      // the record's data length
        std::uint32_t lastChunk = 0;   // AWSTAPE: the length of the record's last chunk (0 for a mark)
    };

    SimhTapeBackend(std::string path, bool readOnly) : path_(std::move(path)), readOnly_(readOnly) {}

    bool index(std::string& reason);
    bool indexSimh(bool padded, std::string& reason);
    bool indexAws(std::string& reason);
    bool readItem(const Item& item, std::vector<uint8_t>& data, std::string& reason);
    // Append one record (or a mark when `data` is null) at the head,
    // truncating the image there first.
    void appendAtHead(const uint8_t* data, std::uint32_t length);
    bool forwardToAfterNextMark();
    bool backwardToStartOfFile();
    void discoverVolumeId();
    void openStream();

    std::string path_;
    bool readOnly_ = false;
    bool loaded_ = false;
    Framing framing_ = Framing::Simh;
    std::string volumeId_;
    std::string mountNote_;
    std::vector<Item> items_;
    std::size_t cursor_ = 0;
    std::uint64_t dataEnd_ = 0;   // just past the last indexed record: the logical end of data
    std::uint64_t fileSize_ = 0;
    std::fstream file_;
};

}  // namespace sim36::storage
