// The module directory of a System/36 microcode or diagnostic diskette, read
// from the diskette itself, for the monitor's media inspection.
//
// What a microcode diskette holds (DSKTnn, DIAGnn).  Its data area (cylinder
// 1 on) opens with an identification module: one 512-byte record that names
// the diskette, its level and its part number in EBCDIC, and gives in
// binary where the module directory lies.  The directory is a run of 64-byte
// records, one a module, from that start to that end.  Every module, the
// identification module included, has one.
//
// The identification module, as SIM/36 reads it (INFERRED: the same layout
// on every 5360 and 5362 microcode and diagnostic diskette examined, and the
// two addresses bracket exactly the run of directory records found by their
// shape):
//   +6..7   the first record of the directory, as a CHR pair (below)
//   +A..B   the last record of the directory, as a CHR pair
//   +10     the identification text, EBCDIC
//
// A CHR pair is two bytes: the cylinder, then head << 6 | record.
//
// A directory record (the meanings come from how SSP's microcode linker
// reads them; the fields SSP does not read are shown raw):
//   +00..07  module name, EBCDIC
//   +08..09  attribute
//   +0A..29  description, EBCDIC
//   +2A      a flag SSP does not read
//   +2B      size in 256-byte pages, minus one
//   +2C      link type: EBCDIC N or O for the functional microcode SSP's
//            generation links onto the disk; anything else is loaded from
//            the diskette by the diskette's own loader
//   +2D      class (bit 08: a data area SSP allocates and does not load)
//   +2E      attachment selector: SSP links the module only when the
//            attachment map byte at this selector is FF
//   +2F..30  module ID, the ID of the disk load-module directory
//   +31..33  sectors SSP allocates for a class-08 data area
//   +35      text length in 256-byte sectors, minus one
//   +36..37  the module's first record on the diskette, CHR
//   +39      where the external symbol records start in the last text
//            sector (0: at the start of the sector after it)
//   +3A..3B  the module's last record on the diskette, CHR
//   +3C      flags: 80 the symbol addresses count bytes, not words;
//            08 the module carries a link table
//   +3E..3F  origin: the control storage word address the module is linked
//            for; its high byte is the control storage page, 4C the
//            transient area, 00 a place decided at IPL
//
// External symbol records follow the text: 12 bytes each, a flag byte,
// an 8-byte EBCDIC name, a 2-byte address and a zero byte.  Flags 40 and
// 41 define an entry; 8x and 9x refer to another module's entry; 01 is
// skipped; any other flag ends the list.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Storage/DisketteBackend.h"

namespace sim36::storage {

struct DisketteAddress {
    int cylinder = 0, head = 0, record = 0;

    static DisketteAddress fromChr(uint8_t cylinder, uint8_t headRecord)
    {
        return {cylinder, headRecord >> 6, headRecord & 0x3F};
    }
    bool operator==(const DisketteAddress& o) const
    {
        return cylinder == o.cylinder && head == o.head && record == o.record;
    }
    // "cc/h/rr", decimal, as HDR1 extents read.
    std::string toString() const;
};

struct MicrocodeSymbol {
    uint8_t flag = 0;
    std::string name;
    uint16_t address = 0;

    bool isEntry() const { return flag == 0x40 || flag == 0x41; }
};

struct MicrocodeModule {
    std::string name;
    std::string description;
    uint16_t attribute = 0;
    uint8_t flag = 0;            // +2A
    int pages = 0;               // +2B plus one
    uint8_t linkType = 0;        // +2C
    uint8_t moduleClass = 0;     // +2D
    uint8_t selector = 0;        // +2E
    uint16_t id = 0;             // +2F..30
    int allocation = 0;          // +31..33
    int textSectors = 0;         // +35 plus one, 256-byte sectors
    DisketteAddress first;       // +36..37
    uint8_t symbolOffset = 0;    // +39
    DisketteAddress last;        // +3A..3B
    uint8_t flags = 0;           // +3C
    uint16_t origin = 0;         // +3E..3F
    int directoryIndex = 0;      // its place in the directory, from 0

    // SSP's generation links it onto the disk (link type N or O).
    bool functional() const { return linkType == 0xD5 || linkType == 0xD6; }
    bool byteAddressed() const { return (flags & 0x80) != 0; }
    // Bytes of text: the module's code and constants, before its symbols.
    int textBytes() const
    {
        return symbolOffset != 0 ? (textSectors - 1) * 256 + symbolOffset : textSectors * 256;
    }
};

class MicrocodeDiskette {
public:
    static constexpr int kRecordBytes = 64;

    struct Identification {
        std::string text;              // the EBCDIC identification, trimmed
        DisketteAddress directoryFirst;
        DisketteAddress directoryLast;
    };

    // The identification module at the first data record, or nullopt when
    // the diskette has none (a program-product or data diskette): its
    // directory addresses must lie on the data cylinders, in order.
    static std::optional<Identification> identify(DisketteBackend& d);

    // Every directory record from the first to the last record the
    // identification names, ended early by a record whose name is blank.
    static std::vector<MicrocodeModule> directory(DisketteBackend& d, const Identification& id);

    // The module's records, first to last in the diskette's traversal
    // order.  Empty when an address is off the medium.
    static std::vector<uint8_t> extent(DisketteBackend& d, const MicrocodeModule& m);
    // The module's text: the first textBytes() bytes of its extent.
    static std::vector<uint8_t> text(DisketteBackend& d, const MicrocodeModule& m);
    // Its external symbols, read where SSP's linker reads them.
    static std::vector<MicrocodeSymbol> symbols(DisketteBackend& d, const MicrocodeModule& m);

    // Parse one 64-byte record.
    static MicrocodeModule parseRecord(const uint8_t* record);
    // Parse symbols from `bytes` at `at`, up to the first flag that ends them.
    static std::vector<MicrocodeSymbol> parseSymbols(const std::vector<uint8_t>& bytes, std::size_t at);

    // The module whose name (case-insensitive) or 4-digit hex ID is `key`.
    static const MicrocodeModule* find(const std::vector<MicrocodeModule>& modules, const std::string& key);
};

}  // namespace sim36::storage
