// An OS/400 save file: the 528-byte chunks of the file (512 bytes of data and
// a checksum), the save stream they carry, and the objects saved in it.
//
// Everything is big-endian and text is EBCDIC.  Nothing in the file is
// trusted: every offset, length and count is checked before it is used, and
// every chunk's checksum before its data is.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Host/HostFile.h"

namespace sim36::storage {

// what() has no file name: the caller knows which file it opened.
class SaveFileError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class SaveCompression {
    None,
    Low,      // DTACPR(*LOW): SNA run lengths
    Medium,   // DTACPR(*MEDIUM): TERSE
    High,     // DTACPR(*HIGH): LZ1
    Zlib,     // DTACPR(*ZLIB): deflate
};
const char* saveCompressionName(SaveCompression c);

struct SavedObject {
    std::string name;
    uint16_t type = 0;
    std::string library;   // from the save's catalogue, as is the owner
    std::string owner;
    SaveCompression compression = SaveCompression::None;
    long long offset = 0;        // in the save stream
    long long storedBytes = 0;   // up to the next object
    long long totalBytes = 0;    // descriptor and data, uncompressed
};

class SaveFile {
public:
    static constexpr int kChunkData = 512;
    static constexpr int kChunkBytes = 528;
    static constexpr uint16_t kTypeM36 = 0x1E04;
    static constexpr uint16_t kTypeCatalogue = 0x19DB;

    // Reads the header and the list of objects.  Throws SaveFileError.
    explicit SaveFile(const std::string& path);

    long long bytes() const { return bytes_; }
    // The system that saved it: machine type and model ("9402-436").
    const std::string& system() const { return system_; }
    const std::string& serial() const { return serial_; }
    // "V4R4", or the code in hexadecimal where the name is not known.
    std::string release() const;
    std::string savedAt() const;   // "2016-04-04 01:41:24"
    // The saved objects, without the save's own catalogues.
    const std::vector<SavedObject>& objects() const { return objects_; }

    // Bytes of the save stream.  Throws SaveFileError past its end and for a
    // damaged chunk.
    void read(long long offset, uint8_t* to, std::size_t count);

    static std::array<uint8_t, 16> checksum(uint32_t chunk, const uint8_t* data, const uint8_t* seed);

private:
    void readHeader();
    void readObjects();
    void readCatalogue(long long offset, long long totalBytes, uint32_t length, std::vector<SavedObject>& described);
    void load(long long chunk);

    host::UniqueFile file_;
    long long bytes_ = 0;
    long long chunks_ = 0;
    long long firstObject_ = 0;
    int32_t releaseLevel_ = 0;
    std::array<uint8_t, 8> seed_{};
    std::array<uint8_t, 16> displaced_{};   // what the whole-file checksum overwrote
    std::string system_;
    std::string serial_;
    std::vector<SavedObject> objects_;
    std::vector<uint8_t> buffer_;   // checked data of the chunks from bufferFirst_
    long long bufferFirst_ = 0;
};

// The bytes of one saved object, uncompressed, by their offset from its
// descriptor.  Reading backwards in a compressed object starts it again.
class SavedObjectReader {
public:
    SavedObjectReader(SaveFile& file, const SavedObject& object);
    ~SavedObjectReader();
    void read(long long offset, uint8_t* to, std::size_t count);

    class Decoder;

private:
    SaveFile& file_;
    SavedObject object_;
    std::unique_ptr<Decoder> decoder_;
    std::vector<uint8_t> unpacked_;
    long long unpackedAt_ = 0;   // the object offset of unpacked_[0]
};

}  // namespace sim36::storage
