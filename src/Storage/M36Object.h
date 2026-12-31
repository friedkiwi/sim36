// An Advanced/36 machine (*M36) in an OS/400 save file: its fixed disk and
// the configuration the machine last ran with.
//
// The object is a header segment, one segment for every 8 MiB of disk (4 KiB
// of header, then the data) and a trailer.  The header segment's table lists
// the data segments in disk order; the trailer holds a copy of the applied
// configuration, laid out as in the *M36CFG object it came from.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "Storage/DiskBackend.h"
#include "Storage/SaveFile.h"

namespace sim36::storage {

// A display or printer of OS/400 that the machine's configuration names.
struct M36Device {
    int controller = 1;   // 1-4
    int port = 0;
    int address = 0;
    std::string name;
};

class M36Object final : public SectorReader {
public:
    // Finds the *M36 of that name, in any case.  Throws SaveFileError when
    // there is none, or when its disk cannot be put together with certainty.
    M36Object(SaveFile& file, const std::string& name);
    static std::vector<SavedObject> list(const SaveFile& file);

    const SavedObject& object() const { return object_; }
    long long diskBytes() const { return sectors_ * DiskBackend::kSectorBytes; }
    long long sectorCount() const { return sectors_; }

    bool readSector(long long sector, uint8_t* dst) const override;
    // The disk in order, in pieces; the callback gets each one.
    void readDisk(const std::function<void(const uint8_t*, std::size_t)>& piece) const;
    // Empty when whole controllers are mapped, which names no devices, or
    // when the configuration has a layout not known here.
    std::vector<M36Device> devices() const;

private:
    struct Segment {
        long long offset = 0;
        uint32_t length = 0;
        uint64_t address = 0;
    };
    void readSegments();
    void checkOrder();

    SavedObject object_;
    mutable SavedObjectReader reader_;
    std::vector<Segment> segments_;
    long long sectors_ = 0;
};

}  // namespace sim36::storage
