// The control storage load-module directory of a System/36 system unit: the
// disk structure a pre-Advanced/36 control storage processor IPLs from, and
// the one SSP generation rewrites when it loads the functional microcode.
//
// Where it is: SVC 0F direct area word 41 holds its first sector.  On a
// System/36 system unit that word is control storage word 0029, which the
// control storage microcode assembles as 0x0041 and the IPL bootstrap sets
// from word 12 of the unit definition table (0x0041 on every UDT on IBM
// media, 0x0041 again when the word is zero); the microcode's loader and
// IPL bootstrap both read the directory there (microcode analysis).  Every
// SSP release we hold (R1 to R5, 5.1) reads 30 or 40 sectors from there
// after linking the microcode diskette.  The Advanced/36 has no control
// storage microcode: its host code answers word 41 with the constant 0x0030 and
// SSP 7.5 never reads it, so that answer is kept for the Advanced/36.
//
// Numbering: the word, the directory's sector fields and the loader's answers
// are disk IOB sector addresses, which are 1-based (VirtualFixedDisk: the
// IOB sector minus one is the image sector).  SSP passes word 41 straight
// into an SVC 40 IOB to read and rewrite the directory, and the microcode
// reads the directory and the modules its entries name through one disk
// routine, so the word and the entries count sectors alike.  The directory
// therefore starts at 0-based image sector 64.  The sectors below it,
// 1-based 1 to 64, are where SSP's generation places the CE diagnostics
// and the other modules it allocates low on a 5362 or 5363.
//
// What it holds: 8-byte entries in insertion order,
//   +0..1 module ID, +2..3 1-based sector, +4 length in sectors,
//   +5 control storage page or class (4C = transient class), +6 a byte SSP
//   copies from the module's link table, +7 sectors allocated,
// ending with module ID FEFE, whose +2..3 is the limit SSP writes back as
// 1FFF and whose +4..5 is the sector of SSP's control record.  Entry 8080
// is the base of the 256-sector control storage image.  SSP's directory
// search (R4 MSPID 4DE5..4E0C, 5.1 MSPID ~5016) has no end bound, so a
// directory without 8080 makes it loop.
//
// What SIM/36 writes: only the baseline a machine has before SSP is first
// generated on it - entries 8080, C104 (the unit definition table, sector
// 27, 4 sectors) and the FEFE terminator - and only on a volume whose
// directory sectors are blank.  SSP writes every module, the rest of the
// directory and the control record itself.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sim36::processors::controlstorage {

struct MicrocodeEntry {
    uint16_t id = 0;
    uint16_t sector = 0;     // 1-based absolute sector
    uint8_t length = 0;      // sectors
    uint8_t page = 0;        // control storage page, 4C = transient class
    uint8_t misc = 0;
    uint8_t allocated = 0;   // sectors allocated, at least `length`
};

class MicrocodeDirectory {
public:
    // SVC 0F direct area word 41, control storage word 0029.
    static constexpr int kDirectoryWord = 41;
    // Its value on a System/36 system unit: the microcode's 0x0041, 1-based.
    static constexpr int kFirstSector = 0x0041;
    // Its value on an Advanced/36: the internal code's constant, 48.  No
    // directory is kept there.
    static constexpr int kAdvanced36Word41 = 0x0030;
    // R4 and 5.1 read 40 sectors from there (R1-R3 read 30); the baseline
    // is written over all 40.
    static constexpr int kSectors = 40;
    static constexpr int kEntryBytes = 8;
    static constexpr int kSectorBytes = 256;
    static constexpr int kBytes = kSectors * kSectorBytes;

    static constexpr uint16_t kTerminator = 0xFEFE;
    static constexpr uint16_t kImage = 0x8080;       // $CP0: the control storage image base
    static constexpr uint16_t kUnitDefinitionTable = 0xC104;
    static constexpr uint8_t kTransientClass = 0x4C;

    // The baseline values.  The image base clears the directory and leaves
    // base + 256 below sector 4096, where the transients must lie (their
    // area-2 words keep 12 bits of sector); FEFE's limit is the value SSP
    // writes back and the A/36 loader's FEFE answer (8191); the control record
    // is sector 1, which SSP reads and rewrites there.
    static constexpr uint16_t kBaselineImageBase = 0x0100;
    static constexpr uint16_t kBaselineUdtSector = 27;
    static constexpr uint8_t kBaselineUdtLength = 4;
    static constexpr uint16_t kBaselineLimit = 0x1FFF;
    static constexpr uint16_t kBaselineControlRecord = 1;

    // The area-2 words SSP puts after the copy: word 640 + n for transient
    // 00nn, value (nibble << 12) | 12-bit sector where the nibble is twice
    // the length, modulo 16 (all 38 of R4's puts follow this).  Words 584
    // and 585 are put zero.
    static constexpr int kTransientWordBase = 640;
    static constexpr int kTransientWordLast = 801;

    // The entries up to and including FEFE; nullopt when the bytes hold no
    // FEFE-terminated directory (a blank volume, or other data).
    static std::optional<std::vector<MicrocodeEntry>> parse(const std::vector<uint8_t>& bytes);
    static const MicrocodeEntry* find(const std::vector<MicrocodeEntry>& entries, uint16_t id);
    // The module that starts at a 1-based sector.
    static const MicrocodeEntry* startingAt(const std::vector<MicrocodeEntry>& entries, int sector);

    // kBytes of baseline directory.
    static std::vector<uint8_t> baseline();
    static bool blank(const std::vector<uint8_t>& bytes);

    // (word, value) for every transient-class 00nn entry whose word is in
    // the area-2 range, in directory order.
    static std::vector<std::pair<int, uint16_t>> transientWords(const std::vector<MicrocodeEntry>& entries);
    static uint16_t transientWord(const MicrocodeEntry& e);

    // A name for the trace: the module's ID class.
    static std::string describe(uint16_t id);
};

}  // namespace sim36::processors::controlstorage
