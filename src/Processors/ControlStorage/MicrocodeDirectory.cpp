#include "Processors/ControlStorage/MicrocodeDirectory.h"

#include <algorithm>

#include <fmt/format.h>

namespace sim36::processors::controlstorage {

namespace {

uint16_t half(const std::vector<uint8_t>& b, std::size_t at)
{
    return static_cast<uint16_t>((b[at] << 8) | b[at + 1]);
}

void putHalf(std::vector<uint8_t>& b, std::size_t at, uint16_t v)
{
    b[at] = static_cast<uint8_t>(v >> 8);
    b[at + 1] = static_cast<uint8_t>(v & 0xFF);
}

}  // namespace

std::optional<std::vector<MicrocodeEntry>> MicrocodeDirectory::parse(const std::vector<uint8_t>& bytes)
{
    std::vector<MicrocodeEntry> entries;
    for (std::size_t at = 0; at + kEntryBytes <= bytes.size(); at += kEntryBytes) {
        MicrocodeEntry e;
        e.id = half(bytes, at);
        e.sector = half(bytes, at + 2);
        e.length = bytes[at + 4];
        e.page = bytes[at + 5];
        e.misc = bytes[at + 6];
        e.allocated = bytes[at + 7];
        // A zero ID before the terminator is not a directory: SSP's own
        // entries are compacted (FFFF ones dropped) and never zero.
        if (e.id == 0) return std::nullopt;
        entries.push_back(e);
        if (e.id == kTerminator) return entries;
    }
    return std::nullopt;
}

const MicrocodeEntry* MicrocodeDirectory::find(const std::vector<MicrocodeEntry>& entries, uint16_t id)
{
    for (const MicrocodeEntry& e : entries)
        if (e.id == id) return &e;
    return nullptr;
}

const MicrocodeEntry* MicrocodeDirectory::startingAt(const std::vector<MicrocodeEntry>& entries, int sector)
{
    for (const MicrocodeEntry& e : entries) {
        if (e.id == kTerminator || e.id == kImage) continue;
        if (e.sector == sector) return &e;
    }
    return nullptr;
}

std::vector<uint8_t> MicrocodeDirectory::baseline()
{
    std::vector<uint8_t> b(kBytes, 0);
    putHalf(b, 0, kImage);
    putHalf(b, 2, kBaselineImageBase);
    putHalf(b, 8, kUnitDefinitionTable);
    putHalf(b, 10, kBaselineUdtSector);
    b[12] = kBaselineUdtLength;
    b[15] = kBaselineUdtLength;
    putHalf(b, 16, kTerminator);
    putHalf(b, 18, kBaselineLimit);
    putHalf(b, 20, kBaselineControlRecord);
    return b;
}

bool MicrocodeDirectory::blank(const std::vector<uint8_t>& bytes)
{
    return std::all_of(bytes.begin(), bytes.end(), [](uint8_t v) { return v == 0; });
}

uint16_t MicrocodeDirectory::transientWord(const MicrocodeEntry& e)
{
    return static_cast<uint16_t>((((2 * e.length) & 0x0F) << 12) | (e.sector & 0x0FFF));
}

std::vector<std::pair<int, uint16_t>> MicrocodeDirectory::transientWords(const std::vector<MicrocodeEntry>& entries)
{
    std::vector<std::pair<int, uint16_t>> words;
    for (const MicrocodeEntry& e : entries) {
        if ((e.id & 0xFF00) != 0 || e.page != kTransientClass) continue;
        int word = kTransientWordBase + (e.id & 0xFF);
        if (word > kTransientWordLast) continue;
        words.emplace_back(word, transientWord(e));
    }
    return words;
}

std::string MicrocodeDirectory::describe(uint16_t id)
{
    if (id == kImage) return "the control storage image";
    if (id == kTerminator) return "the directory terminator";
    if (id == kUnitDefinitionTable) return "the unit definition table";
    switch (id >> 8) {
        case 0x00: return fmt::format("control storage transient {:02X}", id & 0xFF);
        case 0x80: return "a control storage module";
        case 0xC1: return "a diagnostic or IPL module";
        case 0xF0: return "a microcode table";
        case 0xFB: return "a keyboard translate table";
        case 0xFC: case 0xFD: return "a work area";
        default: return "a microcode area";
    }
}

}  // namespace sim36::processors::controlstorage
