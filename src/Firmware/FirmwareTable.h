// The IPL read-only storage (ROS) image each hardware control storage
// processor (CSP) model loads at power-on, as data compiled into the binary.
//
// A hardware CSP runs IBM's own CSP microcode, and its first program is the
// IPL ROS: the basic assurance test, the attachment probe and the staged
// disk loader.  SIM/36 ships no IBM bytes.  Each entry below names the file
// a user supplies, or that `firmware fetch` downloads from bitsavers on the
// user's say-so, and pins it by size and SHA-256:
//
//   5362  8264791.bin  8 KiB, the whole file is the ROS (CS 0000-0FFF);
//   5363  92X7338.bin  the 32 KiB system ROM.  Bytes 0000-1FFF are the
//                      control panel processor's own program; only bytes
//                      2000-3FFF are CSP code, loaded at CS 0000-0FFF;
//   5364  S36ROS.CSP   10 240 bytes, the whole file (CS 0000-13FF).  The PC
//                      writes it into control storage at power-on; it is a
//                      file on the PC-DOS diskette PC CODE 01, which
//                      bitsavers holds as PCCODE1.IMD inside S36-5.25.zip.
//
// The file kept in the folder is always the INTACT file (the whole ROM, the
// whole S36ROS.CSP), never the slice, so a user can put a copy of their own
// there and never need the downloader or the extractor.  Words are
// big-endian: byte 2n is the high half of word n.  See docs/firmware.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Install/ReleaseDefinition.h"

namespace sim36::firmware {

// How the downloaded file holds the ROS file.
enum class DisketteFormat {
    None,       // the download is the ROS file itself
    ImageDisk,  // the ZIP member is an ImageDisk (.IMD) capture of a FAT12 diskette
    Flat,       // the ZIP member is a flat FAT12 diskette image
};

struct RosImage {
    std::string model;          // the `set machine model` name: "5364"
    std::string fileName;       // the well-known name in the folder: "S36ROS.CSP"
    long long fileBytes = 0;    // the intact file's size
    std::string fileSha256;     // the intact file's SHA-256 (lower-case hex)
    std::string description;    // what the file is, for status and messages

    // What is downloaded: the file itself, or the archive that holds it.
    install::MediaFile download;
    // Inside the download: the ZIP member holding the diskette (empty when
    // the download is the file), its format, and the file's name in the
    // diskette's FAT12 root directory.
    std::string zipMember;
    DisketteFormat diskette = DisketteFormat::None;
    std::string disketteFile;

    // The part of the intact file the CSP loads, and where.
    std::size_t rosOffset = 0;      // first byte used
    std::size_t rosBytes = 0;       // bytes used (even)
    uint16_t loadAddress = 0;       // control-storage word address of the first word

    std::size_t rosWords() const { return rosBytes / 2; }
};

// Every model with a known ROS, in model order.
const std::vector<RosImage>& rosImages();
// The entry for a model name (any case, aliases resolved); nullptr when the
// model has no ROS here.
const RosImage* findRosImage(const std::string& model);

// Problems with an entry (bad hash, an odd or out-of-file byte range, a
// non-https URL, an unsafe member name).  Empty when consistent.
std::vector<std::string> checkRosImage(const RosImage& image);

}  // namespace sim36::firmware
