#include "Monitor/MediaInspection.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <tuple>

#include <fmt/format.h>

#include "Configuration/EmulatorConfig.h"
#include "Host/HostClock.h"
#include "Host/HostFile.h"
#include "Install/ImageDisk.h"
#include "Monitor/MonitorCli.h"
#include "Monitor/NumberArgument.h"
#include "Monitor/SimulatorSession.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/MicrocodeDirectory.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Storage/DiskBackend.h"
#include "Storage/DisketteBackend.h"
#include "Storage/Ebcdic.h"
#include "Storage/MicrocodeDiskette.h"
#include "Storage/TapeBackend.h"
#include "Storage/TapeBackendFactory.h"
#include "Storage/TapeManifest.h"
#include "Storage/Library.h"
#include "Storage/Vtoc.h"

namespace sim36::monitor::media {

using processors::controlstorage::MicrocodeDirectory;
using processors::controlstorage::MicrocodeEntry;
using processors::microcode::CspInstruction;
using processors::microcode::CspInstructionSet;
using processors::microcode::CspOperation;
using storage::DisketteAddress;
using storage::DisketteBackend;
using storage::DiskBackend;
using storage::MicrocodeDiskette;
using storage::MicrocodeModule;

namespace {

std::string labelText(const std::vector<uint8_t>& rec, std::size_t at, std::size_t len)
{
    if (at >= rec.size()) return {};
    std::string s = storage::Ebcdic::toAscii(rec.data() + at, std::min(len, rec.size() - at));
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) c = '.';
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

int prlBytes(char code)
{
    switch (code) {
        case '0': return 128;
        case '1': return 256;
        case '2': return 512;
        case '3': return 1024;
        case ' ': return 128;   // the 3740 default, on Diskette 1 volumes
        default: return 0;
    }
}

// CCHRR, as HDR1 writes an extent.
bool extent(const std::string& s, std::size_t at, DisketteAddress& a)
{
    if (at + 5 > s.size()) return false;
    for (std::size_t i = at; i < at + 5; ++i)
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    a.cylinder = std::stoi(s.substr(at, 2));
    a.head = s[at + 2] - '0';
    a.record = std::stoi(s.substr(at + 3, 2));
    return true;
}

struct Hdr1 {
    int record = 0;
    std::string name;
    DisketteAddress begin, end;
    std::string blockLength;
    char prl = '?';
    bool valid = false;
};

// Every label-track record from 8 on: an HDR1, or what the slot holds.
std::vector<std::pair<int, std::string>> labelSlots(DisketteBackend& d, std::vector<Hdr1>& labels)
{
    std::vector<std::pair<int, std::string>> slots;
    for (int r = 8; r <= storage::DisketteGeometry::kLabelSectorsPerTrack; ++r) {
        std::vector<uint8_t> rec;
        if (!d.readRecord(0, 0, r, rec)) break;
        const std::string s = labelText(rec, 0, 128);
        if (d.deletedMark(0, 0, r)) {
            slots.emplace_back(r, "(deleted: recorded with a deleted-data mark)");
            continue;
        }
        if (s.compare(0, 4, "HDR1") != 0) {
            const bool blank = std::all_of(rec.begin(), rec.begin() + std::min<std::size_t>(128, rec.size()),
                                           [&](uint8_t b) { return b == rec[0]; });
            slots.emplace_back(r, !s.empty() && s[0] == 'D' ? "(deleted: D)" : blank ? "(unused)" : "(not a label)");
            continue;
        }
        Hdr1 h;
        h.record = r;
        h.name = s.size() > 5 ? s.substr(5, std::min<std::size_t>(17, s.size() - 5)) : std::string();
        while (!h.name.empty() && h.name.back() == ' ') h.name.pop_back();
        h.blockLength = s.size() >= 27 ? s.substr(22, 5) : std::string();
        h.prl = s.size() > 33 ? s[33] : '?';
        h.valid = extent(s, 28, h.begin) && extent(s, 34, h.end);
        labels.push_back(h);
        slots.emplace_back(r, std::string());
    }
    return slots;
}

long long recordsBetween(DisketteBackend& d, DisketteAddress a, const DisketteAddress& b)
{
    long long n = 1;
    int c = a.cylinder, h = a.head, r = a.record;
    if (!d.geometry().isValid(c, h, r) || !d.geometry().isValid(b.cylinder, b.head, b.record)) return -1;
    while (!(DisketteAddress{c, h, r} == b)) {
        if (!d.next(c, h, r)) return -1;
        ++n;
    }
    return n;
}

std::string linkName(uint8_t t)
{
    if (t == 0xD5) return "N";
    if (t == 0xD6) return "O";
    return "-";
}

std::vector<uint8_t> readFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(const std::string& path, const std::vector<uint8_t>& bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw MonitorError("cannot write " + path);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw MonitorError("cannot write " + path);
}

struct Directory {
    MicrocodeDiskette::Identification id;
    std::vector<MicrocodeModule> modules;
};

bool readDirectory(DisketteBackend& d, Directory& out)
{
    auto id = MicrocodeDiskette::identify(d);
    if (!id) return false;
    out.id = *id;
    out.modules = MicrocodeDiskette::directory(d, *id);
    return true;
}

Directory requireDirectory(DisketteBackend& d)
{
    Directory dir;
    if (!readDirectory(d, dir))
        throw MonitorError(d.geometry().volumeId().empty()
                               ? std::string("the diskette has no microcode module directory")
                               : "diskette " + d.geometry().volumeId() +
                                     " has no microcode module directory (it is not a microcode or diagnostic diskette)");
    return dir;
}

std::optional<std::vector<MicrocodeEntry>> diskDirectory(const DiskBackend& disk)
{
    std::vector<uint8_t> bytes(static_cast<std::size_t>(MicrocodeDirectory::kBytes));
    const long long first = MicrocodeDirectory::kFirstSector - 1;
    for (int s = 0; s < MicrocodeDirectory::kSectors; ++s)
        if (!disk.readSector(first + s, bytes.data() + static_cast<std::size_t>(s) * DiskBackend::kSectorBytes))
            return std::nullopt;
    return MicrocodeDirectory::parse(bytes);
}

const MicrocodeEntry* findEntry(const std::vector<MicrocodeEntry>& entries, const std::string& key)
{
    if (key.empty() || key.size() > 4 ||
        !std::all_of(key.begin(), key.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); }))
        return nullptr;
    return MicrocodeDirectory::find(entries, static_cast<uint16_t>(std::strtoul(key.c_str(), nullptr, 16)));
}

std::vector<uint8_t> diskSectors(const DiskBackend& disk, int firstOneBased, int count)
{
    std::vector<uint8_t> out(static_cast<std::size_t>(count) * DiskBackend::kSectorBytes);
    for (int i = 0; i < count; ++i)
        if (!disk.readSector(firstOneBased - 1 + i, out.data() + static_cast<std::size_t>(i) * DiskBackend::kSectorBytes))
            throw MonitorError(fmt::format("sector {} is beyond the end of the disk ({} sectors)", firstOneBased + i,
                                           disk.sectorCount()));
    return out;
}

std::vector<uint16_t> toWords(const std::vector<uint8_t>& b)
{
    std::vector<uint16_t> w(b.size() / 2);
    for (std::size_t i = 0; i < w.size(); ++i) w[i] = static_cast<uint16_t>((b[2 * i] << 8) | b[2 * i + 1]);
    return w;
}

std::string describeTapeLabel(const nlohmann::ordered_json& value)
{
    if (!value.is_object()) return value.is_string() ? value.get<std::string>() : value.dump();
    std::string sb;
    for (auto it = value.begin(); it != value.end(); ++it) {
        std::string val = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
        if (val.empty()) continue;
        if (!sb.empty()) sb += "  ";
        sb += fmt::format("{}={}", it.key(), val);
    }
    return sb.empty() ? std::string("(blank)") : sb;
}

}  // namespace

std::string disketteVtoc(DisketteBackend& d)
{
    if (!d.formatted()) return "the diskette is UNFORMATTED: it has no label track to list\n";
    std::string out;
    std::vector<uint8_t> vol;
    d.readRecord(0, 0, storage::DisketteGeometry::kVolumeLabelSector, vol);
    const std::string v = labelText(vol, 0, 128);
    out += "-- diskette volume label (VOL1, label track record 7) --\n";
    if (v.compare(0, 4, "VOL1") != 0) {
        out += "  (no VOL1 label: the volume label has not been written)\n";
    } else {
        auto field = [&](std::size_t at, std::size_t len) {
            std::string f = v.size() > at ? v.substr(at, std::min(len, v.size() - at)) : std::string();
            while (!f.empty() && f.back() == ' ') f.pop_back();
            return f.empty() ? std::string("(blank)") : f;
        };
        out += fmt::format("  volume id       {}\n", field(4, 6));
        out += fmt::format("  system code     {}\n", field(24, 13));
        out += fmt::format("  owner id        {}\n", field(37, 14));
        const char code = v.size() > 75 ? v[75] : '?';
        out += fmt::format("  record length   code '{}' = {} bytes a data record\n", code, prlBytes(code));
    }
    std::vector<Hdr1> labels;
    const auto slots = labelSlots(d, labels);
    out += "-- data set labels (HDR1, label track records 8-26) --\n";
    out += "  rec  name               extent              block  prl\n";
    std::size_t next = 0;
    for (const auto& [rec, note] : slots) {
        if (!note.empty()) {
            out += fmt::format("  {:>3}  {}\n", rec, note);
            continue;
        }
        const Hdr1& h = labels[next++];
        out += fmt::format("  {:>3}  {:<17}  {:<18}  {:<5}  {}\n", rec, h.name,
                           h.valid ? h.begin.toString() + "-" + h.end.toString() : std::string("(bad extent)"),
                           h.blockLength, prlBytes(h.prl));
    }
    return out;
}

std::string disketteFiles(DisketteBackend& d)
{
    if (!d.formatted()) return "the diskette is UNFORMATTED: it has no data sets\n";
    std::vector<Hdr1> labels;
    labelSlots(d, labels);
    if (labels.empty()) return fmt::format("diskette {} has no data sets\n", d.geometry().volumeId());
    std::string out = fmt::format("-- data sets on {} ({}) --\n", d.geometry().volumeId(), labels.size());
    out += "  name               first       last        records      bytes\n";
    for (const Hdr1& h : labels) {
        if (!h.valid) {
            out += fmt::format("  {:<17}  (bad extent)\n", h.name);
            continue;
        }
        const long long n = recordsBetween(d, h.begin, h.end);
        long long bytes = 0;
        if (n > 0) {
            int c = h.begin.cylinder, hh = h.begin.head, r = h.begin.record;
            for (long long i = 0; i < n; ++i) {
                bytes += d.geometry().trackSectorBytes(c, hh);
                d.next(c, hh, r);
            }
        }
        out += fmt::format("  {:<17}  {:<10}  {:<10}  {:>7}  {:>9}\n", h.name, h.begin.toString(), h.end.toString(),
                           n < 0 ? std::string("?") : std::to_string(n), bytes);
    }
    auto id = MicrocodeDiskette::identify(d);
    if (id) out += fmt::format("  microcode identification: {}\n", id->text);
    return out;
}

std::string disketteMap(DisketteBackend& d)
{
    const auto& g = d.geometry();
    std::string out = fmt::format("-- diskette map: {} --\n", d.path());
    out += fmt::format("  medium          {}-inch, {} cylinders x {} head(s), {} bytes\n", g.isEightInch() ? "8" : "5.25",
                       g.cylinders(), g.heads(), g.totalBytes());
    out += fmt::format("  label track     cylinder 0 head 0: {} x {} B", storage::DisketteGeometry::kLabelSectorsPerTrack,
                       g.labelSectorBytes());
    if (g.heads() > 1)
        out += fmt::format("; head 1: {} x {} B", storage::DisketteGeometry::kLabelSectorsPerTrack,
                           storage::DisketteGeometry::kBackLabelTrackSectorBytes);
    out += "\n";
    out += fmt::format("  data tracks     cylinders 1-{}: {} x {} B (sequential addressing ends at cylinder {}, sector {})\n",
                       g.cylinders() - 1, g.dataSectorsPerTrack(), g.dataSectorBytes(), g.lastSequentialCylinder(),
                       g.lastSequentialSector());
    if (!d.formatted()) {
        out += "  UNFORMATTED: no record has an ID until the diskette is formatted\n";
        return out;
    }

    if (d.heldTracks() > 0)
        out += fmt::format("  held tracks     {} (formatted in another layout, in memory only)\n", d.heldTracks());

    // Deleted-data marks: a capture brings them, a flat image has only the
    // ones written since it was inserted.
    std::vector<std::string> deleted;
    for (int c = 0; c < g.cylinders(); ++c)
        for (int h = 0; h < g.heads(); ++h)
            for (int r = 1; r <= g.trackSectors(c, h); ++r)
                if (d.deletedMark(c, h, r)) deleted.push_back(DisketteAddress{c, h, r}.toString());
    if (!d.isCapture()) {
        out += "  container       flat image: it keeps no deleted-data marks, and the guest's writes reach the file\n";
        if (!deleted.empty()) out += fmt::format("  deleted marks   {} written, kept until eject\n", deleted.size());
        return out;
    }
    out += "  container       ImageDisk capture, mounted from memory";
    out += d.readOnly() ? " (read-only)\n" : " (write-enabled: writes change only the copy in memory)\n";
    out += fmt::format("  deleted marks   {}", deleted.size());
    for (std::size_t i = 0; i < deleted.size(); ++i) out += (i % 8 == 0 ? "\n    " : "  ") + deleted[i];
    out += "\n";

    // The capture as the file holds it, to name the unreadable sectors
    // and the records the guest has changed since the mount.
    install::FlatDiskette fresh;
    try {
        fresh = install::ImageDisk::toFlat(readFile(d.path()), true);
    } catch (const std::exception& e) {
        out += fmt::format("  (the capture file cannot be read again: {})\n", e.what());
        return out;
    }
    out += fmt::format("  capture faults  {}", fresh.badSectors.size());
    for (const auto& b : fresh.badSectors) out += "\n    " + b;
    out += "\n";
    if (static_cast<long long>(fresh.image.size()) != g.totalBytes()) {
        out += "  changed records all (formatted in another layout since the capture was mounted)\n";
        return out;
    }
    std::vector<std::string> changed;
    for (int c = 0; c < g.cylinders(); ++c)
        for (int h = 0; h < g.heads(); ++h)
            for (int r = 1; r <= g.trackSectors(c, h); ++r) {
                std::vector<uint8_t> now;
                if (!d.readRecord(c, h, r, now)) continue;
                const long long at = g.recordOffset(c, h, r);
                if (at + static_cast<long long>(now.size()) > static_cast<long long>(fresh.image.size()) ||
                    !std::equal(now.begin(), now.end(), fresh.image.begin() + at))
                    changed.push_back(DisketteAddress{c, h, r}.toString());
            }
    out += fmt::format("  changed records {} (in memory, since the capture was mounted)", changed.size());
    for (std::size_t i = 0; i < changed.size(); ++i) out += (i % 8 == 0 ? "\n    " : "  ") + changed[i];
    out += "\n";
    return out;
}

std::string disketteModules(DisketteBackend& d, const std::string& key)
{
    const Directory dir = requireDirectory(d);
    std::string out;
    if (key.empty()) {
        out += fmt::format("-- microcode modules on {}: {} --\n", d.geometry().volumeId(), dir.id.text);
        out += fmt::format("  directory {}-{}, {} module(s)\n", dir.id.directoryFirst.toString(),
                           dir.id.directoryLast.toString(), dir.modules.size());
        out += "  name      id    sel  link cls  origin   text  extent               description\n";
        for (const auto& m : dir.modules) {
            // A module only the diskette's own loader reads has blanks where
            // the linker's fields would be.
            const bool blank = m.linkType == 0x40;
            out += fmt::format("  {:<8}  {}  {}   {}    {}   {:04X}  {:>6}  {}-{}  {}\n", m.name,
                               blank ? std::string("----") : fmt::format("{:04X}", m.id),
                               blank ? std::string("--") : fmt::format("{:02X}", m.selector), linkName(m.linkType),
                               blank ? std::string("--") : fmt::format("{:02X}", m.moduleClass), m.origin,
                               m.textBytes(), m.first.toString(), m.last.toString(), m.description);
        }
        return out;
    }
    const MicrocodeModule* m = MicrocodeDiskette::find(dir.modules, key);
    if (m == nullptr)
        throw MonitorError(fmt::format("no module {} in the directory of {}", key, d.geometry().volumeId()));
    out += fmt::format("-- module {} on {} (directory record {}) --\n", m->name, d.geometry().volumeId(),
                       m->directoryIndex);
    out += fmt::format("  description     {}\n", m->description);
    out += fmt::format("  module id       {:04X}\n", m->id);
    out += fmt::format("  link type       {:02X} ({})\n", m->linkType,
                       m->functional() ? "functional microcode: SSP's generation links it onto the disk"
                                       : "loaded from the diskette by the diskette's own loader");
    out += fmt::format("  selector        {:02X} (linked when the attachment map byte at this selector is FF)\n",
                       m->selector);
    out += fmt::format("  class           {:02X}{}\n", m->moduleClass,
                       (m->moduleClass & 0x08) ? " (a data area: allocated, not loaded)" : "");
    out += fmt::format("  origin          {:04X} (control storage page {:02X}{})\n", m->origin, m->origin >> 8,
                       (m->origin >> 8) == 0x4C ? ", the transient area" : m->origin == 0 ? ", placed at IPL" : "");
    out += fmt::format("  size            {} page(s); text {} bytes in {} sector(s) of 256\n", m->pages, m->textBytes(),
                       m->textSectors);
    if (m->allocation != 0) out += fmt::format("  allocation      {} sector(s)\n", m->allocation);
    out += fmt::format("  extent          {} - {}\n", m->first.toString(), m->last.toString());
    out += fmt::format("  flags           {:02X}{}{}   attribute {:04X}   +2A {:02X}\n", m->flags,
                       m->byteAddressed() ? " byte-addressed symbols" : "", (m->flags & 0x08) ? " link table" : "",
                       m->attribute, m->flag);
    const auto syms = MicrocodeDiskette::symbols(d, *m);
    int entries = 0;
    for (const auto& s : syms) entries += s.isEntry() ? 1 : 0;
    out += fmt::format("  symbols         {} ({} entr{}, {} reference(s))\n", syms.size(), entries,
                       entries == 1 ? "y" : "ies", syms.size() - static_cast<std::size_t>(entries));
    for (const auto& s : syms)
        out += fmt::format("    {:02X}  {:<8}  {:04X}  {}\n", s.flag, s.name, s.address, s.isEntry() ? "entry" : "refers");
    return out;
}

std::string disketteExtract(DisketteBackend& d, const std::string& key, const std::string& path, bool textOnly)
{
    const Directory dir = requireDirectory(d);
    const MicrocodeModule* m = MicrocodeDiskette::find(dir.modules, key);
    if (m == nullptr)
        throw MonitorError(fmt::format("no module {} in the directory of {}", key, d.geometry().volumeId()));
    std::vector<uint8_t> bytes = textOnly ? MicrocodeDiskette::text(d, *m) : MicrocodeDiskette::extent(d, *m);
    if (bytes.empty())
        throw MonitorError(fmt::format("module {}'s extent {}-{} is not on the medium", m->name, m->first.toString(),
                                       m->last.toString()));
    writeFile(path, bytes);
    return fmt::format("extracted {} ({:04X}) from {}: {} bytes of {} to {}\n", m->name, m->id, d.geometry().volumeId(),
                       bytes.size(), textOnly ? "text" : "records", path);
}

std::string controlStorageLibrary(const DiskBackend& disk, DisketteBackend* names, const std::string& key)
{
    auto entries = diskDirectory(disk);
    if (!entries)
        return fmt::format("{} holds no load-module directory at sector {} (blank, or other data)\n", disk.path(),
                           MicrocodeDirectory::kFirstSector);
    std::map<uint16_t, std::string> named;
    if (names != nullptr) {
        Directory dir;
        if (readDirectory(*names, dir))
            for (const auto& m : dir.modules)
                if (!named.count(m.id)) named[m.id] = m.name;
    }
    std::vector<MicrocodeEntry> shown = *entries;
    if (!key.empty()) {
        const MicrocodeEntry* e = findEntry(*entries, key);
        if (e == nullptr) throw MonitorError("no module " + key + " in the disk's load-module directory");
        shown = {*e};
    }
    std::string out = fmt::format("-- control storage library on {}: load-module directory at sector {}, {} entries --\n",
                                  disk.path(), MicrocodeDirectory::kFirstSector, entries->size());
    out += "  id    sector  len  page  link  alloc  name      kind\n";
    for (const auto& e : shown) {
        if (e.id == MicrocodeDirectory::kTerminator) {
            out += fmt::format("  FEFE  limit {}, control record at sector {}\n", e.sector, (e.length << 8) | e.page);
            continue;
        }
        const auto n = named.find(e.id);
        out += fmt::format("  {:04X}  {:>6}  {:>3}  {:02X}    {:02X}    {:>5}  {:<8}  {}\n", e.id, e.sector, e.length,
                           e.page, e.misc, e.allocated, n == named.end() ? std::string() : n->second,
                           MicrocodeDirectory::describe(e.id));
    }
    return out;
}

std::string controlStorageExtract(const DiskBackend& disk, const std::string& key, const std::string& path)
{
    auto entries = diskDirectory(disk);
    if (!entries) throw MonitorError(disk.path() + " holds no load-module directory");
    const MicrocodeEntry* e = findEntry(*entries, key);
    if (e == nullptr || e->id == MicrocodeDirectory::kTerminator)
        throw MonitorError("no module " + key + " in the disk's load-module directory");
    if (e->length == 0) throw MonitorError(fmt::format("module {:04X} has no sectors on the disk", e->id));
    const auto bytes = diskSectors(disk, e->sector, e->length);
    writeFile(path, bytes);
    return fmt::format("extracted {:04X} from {}: sectors {}-{}, {} bytes to {}\n", e->id, disk.path(), e->sector,
                       e->sector + e->length - 1, bytes.size(), path);
}

MediaModule findModule(DisketteBackend* diskette, const DiskBackend* disk, const std::string& key)
{
    std::string looked;
    if (diskette != nullptr) {
        Directory dir;
        if (readDirectory(*diskette, dir)) {
            if (const MicrocodeModule* m = MicrocodeDiskette::find(dir.modules, key)) {
                MediaModule out;
                out.label = m->linkType == 0x40
                                ? fmt::format("{} {}", diskette->geometry().volumeId(), m->name)
                                : fmt::format("{} {} ({:04X})", diskette->geometry().volumeId(), m->name, m->id);
                out.origin = m->origin;
                out.words = toWords(MicrocodeDiskette::text(*diskette, *m));
                return out;
            }
            looked = "diskette " + diskette->geometry().volumeId();
        } else {
            looked = "the diskette (no module directory)";
        }
    }
    if (disk != nullptr) {
        if (auto entries = diskDirectory(*disk)) {
            if (const MicrocodeEntry* e = findEntry(*entries, key); e != nullptr && e->length != 0 &&
                                                                     e->id != MicrocodeDirectory::kTerminator) {
                MediaModule out;
                out.label = fmt::format("disk {:04X} (sector {})", e->id, e->sector);
                // The page is the control storage page the module occupies:
                // 256 words a page.
                out.origin = static_cast<uint16_t>(e->page << 8);
                out.words = toWords(diskSectors(*disk, e->sector, e->length));
                return out;
            }
        }
        looked += std::string(looked.empty() ? "" : " and ") + "the disk's load-module directory";
    }
    if (looked.empty()) throw MonitorError("no diskette and no disk to find module " + key + " on");
    throw MonitorError("no module " + key + " on " + looked);
}

std::string disassembleModule(const MediaModule& m, long long address, int count,
                              processors::microcode::CspConvention convention)
{
    const long long end = m.origin + static_cast<long long>(m.words.size());
    if (address < m.origin || address >= end)
        throw MonitorError(fmt::format("cs {:04X} is outside {}, which is linked at {:04X}-{:04X}", address, m.label,
                                       m.origin, end - 1));
    auto word = [&](long long a) -> uint16_t {
        return a >= m.origin && a < end ? m.words[static_cast<std::size_t>(a - m.origin)] : 0;
    };
    std::string out = fmt::format("-- {}: {} words linked at cs {:04X} --\n", m.label, m.words.size(), m.origin);
    bool prefixed = false;
    for (int i = 0; i < count && address < end; ++i) {
        const auto at = static_cast<uint16_t>(address);
        const CspInstruction insn = CspInstructionSet::decode(word(address), word(address + 1), convention,
                                                              word(address - 1), prefixed);
        std::string hex = fmt::format("{:04x}", insn.word);
        if (insn.length == 2) hex += fmt::format(" {:04x}", insn.secondWord);
        out += fmt::format("{:04x}  {:<14} {}\n", at, hex, CspInstructionSet::disassemble(insn, convention));
        prefixed = insn.operation == CspOperation::Prefix;
        address += insn.length;
    }
    return out;
}

std::string tapeVtoc(storage::ITapeBackend& tape)
{
    std::string reason;
    auto m = storage::inspectTape(tape, reason);
    if (!m) return reason + "\n";
    const auto& v = m->volume;
    std::string out = "-- tape volume label (VOL1) --\n";
    out += fmt::format("  volume id       {}\n", v.volumeId.empty() ? std::string("(none)") : v.volumeId);
    const bool blankAccess = v.accessSecurity.find_first_not_of(' ') == std::string::npos;
    out += fmt::format("  access security {}\n", blankAccess ? std::string("(none)") : v.accessSecurity);
    out += fmt::format("  owner id        {}\n", v.ownerId.empty() ? std::string("(none)") : v.ownerId);
    out += fmt::format("  labeled         {}\n", v.labeled ? "True" : "False");
    bool any = false;
    for (const auto& f : m->files) {
        if (f.labels.empty()) continue;
        if (!any) {
            out += "-- label groups --\n";
            any = true;
        }
        out += fmt::format("  file {} ({}):\n", f.sequence, f.blob);
        for (auto it = f.labels.begin(); it != f.labels.end(); ++it) {
            std::string k = it.key();
            std::transform(k.begin(), k.end(), k.begin(), [](unsigned char ch) { return std::toupper(ch); });
            out += fmt::format("    {:<4} {}\n", k, describeTapeLabel(it.value()));
        }
    }
    if (!any) out += "  (no HDR/EOF label groups - a freshly initialised tape carries only VOL1)\n";
    return out;
}

std::string tapeFiles(storage::ITapeBackend& tape)
{
    std::string reason;
    auto m = storage::inspectTape(tape, reason);
    if (!m) return reason + "\n";
    if (m->files.empty()) return "the tape has no files\n";
    std::string out = fmt::format("-- tape files ({}) --\n", m->files.size());
    out += "  seq  kind       fmt  blocklen  blocks     bytes\n";
    for (const auto& f : m->files) {
        long long total = 0;
        for (int n : f.resolveBlockLengths()) total += n;
        const std::string blocklen = f.hasBlockLengths ? std::string("var") : std::to_string(f.blockLength);
        out += fmt::format("  {:>3}  {:<6}     {:<3}  {:>8}  {:>6}  {:>8}\n", f.sequence, f.kind, f.recordFormat, blocklen,
                           f.blockCount, total);
    }
    return out;
}

namespace {

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::string unsavedOn(const DisketteBackend& d)
{
    std::string what;
    if (d.heldTracks() > 0) what = fmt::format("{} formatted track{}", d.heldTracks(), d.heldTracks() == 1 ? "" : "s");
    if (d.capturedWrites())
        what += what.empty() ? "changes to the ImageDisk capture" : " and changes to the ImageDisk capture";
    return what;
}

void warnUnsaved(const DisketteBackend* d)
{
    const std::string what = d == nullptr ? std::string() : unsavedOn(*d);
    if (!what.empty()) fmt::print("diskette0: {} lost; use 'export diskette0' before eject\n", what);
}

std::string disketteExport(DisketteBackend& d, const std::string& path, bool replace)
{
    const storage::DisketteGeometry& g = d.geometry();
    if (!d.formatted() && d.heldTracks() == 0) throw MonitorError("export diskette0: the diskette is not formatted");
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        if (std::filesystem::equivalent(path, d.path(), ec))
            throw MonitorError("export diskette0: " + path + " is the diskette in the drive; use another file");
        if (!replace) throw MonitorError("export diskette0: " + path + " exists; use --yes to replace it");
    }
    std::vector<install::ImageDiskTrack> tracks;
    for (int c = 0; c < g.cylinders(); ++c)
        for (int h = 0; h < g.heads(); ++h) {
            install::ImageDiskTrack t;
            t.cylinder = c;
            t.head = h;
            if (const storage::DisketteTrack* held = d.heldTrack(c, h)) {
                t.mfm = held->mfm;
                for (std::size_t k = 0; k < held->ids.size(); ++k)
                    t.sectors.push_back({held->ids[k].c, held->ids[k].h, held->ids[k].r, held->deleted[k], held->data[k]});
            } else {
                t.mfm = d.doubleDensity(c, h).value_or(true);
                for (int r = 1; d.formatted() && r <= g.trackSectors(c, h); ++r) {
                    install::ImageDiskTrack::Sector s{c, h, r, d.deletedMark(c, h, r), {}};
                    if (!d.readRecord(c, h, r, s.data))
                        throw MonitorError(fmt::format("export diskette0: cannot read cylinder {} head {} record {}", c, h, r));
                    t.sectors.push_back(std::move(s));
                }
            }
            tracks.push_back(std::move(t));
        }
    const std::tm now = host::HostClock::local(std::time(nullptr));
    const std::string comment =
        fmt::format("IMD 1.18: {:02}/{:02}/{:04} {:02}:{:02}:{:02}\r\nWritten by SIM/36\r\n", now.tm_mday, now.tm_mon + 1,
                    now.tm_year + 1900, now.tm_hour, now.tm_min, now.tm_sec);
    std::vector<uint8_t> bytes;
    try {
        bytes = install::ImageDisk::fromTracks(comment, tracks);
    } catch (const install::ImageDiskError& e) {
        throw MonitorError(std::string("export diskette0: ") + e.what());
    }
    // Written beside the file and renamed over it, so a failed write leaves
    // what was there.
    const std::string part = path + "." + host::HostFile::randomHex(8);
    try {
        writeFile(part, bytes);
        host::HostFile::replace(part, path);
    } catch (const std::exception&) {
        std::filesystem::remove(part, ec);
        throw MonitorError("export diskette0: cannot write " + path);
    }
    std::string out = fmt::format("export diskette0: {} tracks, {} bytes to {}\n", tracks.size(), bytes.size(), path);
    if (d.heldTracks() > 0) out += "export diskette0: the format is not complete; SIM/36 cannot mount this file\n";
    return out;
}

std::string disketteShowCommand(DisketteBackend& d, const std::vector<std::string>& a)
{
    const std::string what = a.size() > 2 ? lower(a[2]) : "";
    if (what == "files" && a.size() == 3) return disketteFiles(d);
    if (what == "map" && a.size() == 3) return disketteMap(d);
    if (what == "modules" && a.size() <= 4) return disketteModules(d, a.size() > 3 ? a[3] : std::string());
    throw MonitorError("show diskette0 [files|map|modules [name|id]]");
}

std::string disketteExtractCommand(DisketteBackend& d, const std::vector<std::string>& a)
{
    if (a.size() < 4 || a.size() > 5 || (a.size() == 5 && lower(a[4]) != "text"))
        throw MonitorError("extract diskette0 <name|id> <file> [text]");
    return disketteExtract(d, a[2], a[3], a.size() == 5);
}

std::string exportCommand(DisketteBackend& d, const std::vector<std::string>& a)
{
    if (a.size() < 3 || a.size() > 4 || lower(a[1]) != "diskette0" || (a.size() == 4 && lower(a[3]) != "--yes"))
        throw MonitorError("export diskette0 <file.imd> [--yes]");
    return disketteExport(d, a[2], a.size() == 4);
}

processors::microcode::CspConvention conventionForModel(const std::string& model)
{
    return lower(model) == "5360-s3" ? processors::microcode::CspConvention::S3
                                     : processors::microcode::CspConvention::P3;
}

bool isLibraryCsForm(const std::vector<std::string>& a)
{
    return a.size() > 2 && lower(a[1]) == "lib" && lower(a[2]) == "cs";
}

bool isModuleDisassembly(const std::vector<std::string>& a)
{
    return a.size() > 2 && lower(a[0]) == "dis" && lower(a[1]) == "cs" && lower(a[2]) == "module";
}

std::string vtocCommand(const DiskBackend& disk, const std::vector<std::string>& a)
{
    const std::size_t at = a.size() > 1 && lower(a[1]) == "disk0" ? 2 : 1;
    const std::string which = a.size() > at ? lower(a[at]) : "both";
    if (a.size() > at + 1 || (a.size() > at && which != "system" && which != "user"))
        throw MonitorError("vtoc [disk0] [system|user] | vtoc diskette0|tape0");
    std::string out;
    if (which == "system" || which == "both") {
        out += fmt::format("-- system-area VTOC (block {}) --\n", storage::Vtoc::systemBlockOf(&disk));
        for (const auto& e : storage::Vtoc::readSystem(disk)) out += fmt::format("  {}\n", e.toString());
    }
    if (which == "user" || which == "both") {
        std::vector<storage::VtocEntry> sorted = storage::Vtoc::readUser(disk);
        out += fmt::format("-- user VTOC (block {}), {} entries --\n",
                           storage::Vtoc::systemBlockOf(&disk) + (storage::Vtoc::kUserVtocBlock - storage::Vtoc::kSystemVtocBlock),
                           sorted.size());
        std::stable_sort(sorted.begin(), sorted.end(), [](const storage::VtocEntry& x, const storage::VtocEntry& y) {
            return x.extentSector < y.extentSector;
        });
        for (const auto& e : sorted) out += fmt::format("  {}\n", e.toString());
    }
    return out;
}

namespace {

using processors::microcode::FixedDiskCapacity;
using processors::microcode::FixedDiskDrive;

constexpr long long kTrackSectors = FixedDiskDrive::kSectorsPerTrack;
constexpr long long kCylinderSectors = FixedDiskDrive::kHeads * FixedDiskDrive::kSectorsPerTrack;

// The drive a store belongs to: the 30 MB drive on the first card, 60 MB
// drives on the second, each unit from its own part of the volume
// (MicrocodeControlProcessor's wiring).
const FixedDiskCapacity& capacityOf(const std::pair<uint8_t, int>& where)
{
    return where.first == 0xA0 ? FixedDiskCapacity::kSixtyMegabytes : FixedDiskCapacity::kThirtyMegabytes;
}

long long firstSectorOf(const std::pair<uint8_t, int>& where)
{
    return where.first == 0xA0 ? (where.second - 1) * processors::controlstorage::GuestLowStorage::kSixtyMegabyteSectors
                               : 0;
}

std::string chs(long long linear)
{
    return fmt::format("{}/{}/{}", linear / kCylinderSectors, (linear / kTrackSectors) % FixedDiskDrive::kHeads,
                       linear % kTrackSectors);
}

std::string regionOf(const FixedDiskCapacity& c, long long linear)
{
    const long long cylinder = linear / kCylinderSectors;
    if (cylinder < c.typeCylinder) return "data";
    if (cylinder == c.typeCylinder) return "type cylinder";
    if (cylinder == c.ceCylinder()) return "CE cylinder";
    return "beyond the CE cylinder";
}

}  // namespace

std::string fixedDiskWrites(const FixedDiskStores& stores)
{
    std::string out;
    bool any = false;
    for (const auto& [where, store] : stores) {
        if (store.written.empty()) continue;
        any = true;
        const FixedDiskCapacity& c = capacityOf(where);
        const long long first = firstSectorOf(where);
        out += fmt::format("-- 21ED {} MB drive, card {:02X} device {}: {} sector(s) written, {} held outside the "
                           "volume, {} with a bad check field --\n",
                           c.megabytes, where.first, where.second, store.written.size(), store.sectors.size(),
                           store.badCheck.size());
        out += "  cyl/head/sec range          sectors  region          volume sectors       held  bad\n";
        // Runs of consecutive sectors in one region.
        for (auto it = store.written.begin(); it != store.written.end();) {
            const long long from = *it;
            const std::string region = regionOf(c, from);
            long long to = from;
            for (++it; it != store.written.end() && *it == to + 1 && regionOf(c, *it) == region; ++it) to = *it;
            int held = 0, bad = 0;
            for (long long l = from; l <= to; ++l) {
                held += store.sectors.count(l) ? 1 : 0;
                bad += store.badCheck.count(l) ? 1 : 0;
            }
            const std::string range = from == to ? chs(from) : chs(from) + " - " + chs(to);
            const std::string volume = region == "data"
                                           ? (from == to ? fmt::format("{}", first + from)
                                                         : fmt::format("{}-{}", first + from, first + to))
                                           : std::string("-");
            out += fmt::format("  {:<27} {:>7}  {:<15} {:<20} {:>4} {:>4}\n", range, to - from + 1, region, volume,
                               held, bad);
        }
    }
    if (!any) return "no 21ED drive has written a sector since power-on\n";
    out += "Data-area writes go to the volume when it takes them (a read-write file or an overlay); the type and\n"
           "CE cylinders, and what a read-only volume refuses, stay with the drive: `show disk0 sector <n>` shows them.\n";
    return out;
}

std::string sectorCommand(const DiskBackend& disk, const std::vector<std::string>& a, const FixedDiskStores* stores)
{
    const std::string what = a.size() > 2 ? lower(a[2]) : "";
    if (what == "map" && a.size() == 3) {
        if (stores == nullptr) throw MonitorError("show disk0 map: needs a constructed microcode CSP machine");
        return fixedDiskWrites(*stores);
    }
    if (what != "sector" || a.size() < 4 || a.size() > 5)
        throw MonitorError("show disk0 [sector <n> [count]|map]");
    const long long s = parseDecimalArgument(a[3], "sector", 0);
    const int n = a.size() > 4 ? intArgument(a[4], "sector count", 0) : 1;
    std::string out;
    for (long long i = 0; i < n; ++i) {
        const long long at = s + i;
        // A sector a drive holds outside the volume (its own cylinders, or a
        // write the volume refused) is the drive's copy.
        const std::vector<uint8_t>* held = nullptr;
        std::string whose;
        if (stores != nullptr) {
            for (const auto& [where, store] : *stores) {
                const long long linear = at - firstSectorOf(where);
                const auto w = store.sectors.find(linear);
                if (linear < 0 || w == store.sectors.end()) continue;
                held = &w->second;
                whose = fmt::format("held by the 21ED drive on card {:02X} device {} ({}, {}), not the volume",
                                    where.first, where.second, chs(linear), regionOf(capacityOf(where), linear));
                break;
            }
        }
        if (held != nullptr) {
            out += fmt::format("-- sector {}: {} --\n", at, whose);
            out += MonitorCli::hexDump(held->data(), static_cast<int>(held->size()), 0);
            continue;
        }
        uint8_t b[DiskBackend::kSectorBytes];
        if (!disk.readSector(at, b)) {
            const long long sectors = disk.sectorCount();
            if (at >= sectors)
                throw MonitorError(fmt::format("sector {} is outside the volume: sectors run from 0 to {}", at, sectors - 1));
            throw MonitorError(fmt::format("sector {} could not be read from the volume image", at));
        }
        out += fmt::format("-- sector {} --\n", at);
        out += MonitorCli::hexDump(b, DiskBackend::kSectorBytes, 0);
    }
    return out;
}

std::string libraryCommand(const DiskBackend& disk, DisketteBackend* names, const std::vector<std::string>& a)
{
    if (!isLibraryCsForm(a)) {
        if (a.size() < 3) return "show lib <name> [count] | show lib cs [id]\n";
        auto bare = [](std::string n) {
            while (!n.empty() && n[0] == '#') n.erase(n.begin());
            for (char& c : n) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return n;
        };
        std::vector<storage::VtocEntry> all = storage::Vtoc::readSystem(disk);
        const auto user = storage::Vtoc::readUser(disk);
        all.insert(all.end(), user.begin(), user.end());
        const storage::VtocEntry* lib = nullptr;
        for (const auto& e : all)
            if (bare(e.name) == bare(a[2])) { lib = &e; break; }
        if (lib == nullptr) return "no such entry\n";
        if (lib->type != storage::VtocEntryType::Library)
            return fmt::format("{} is a {}\n", lib->name, storage::vtocEntryTypeName(lib->type));
        const int count = a.size() > 3 ? intArgument(a[3], "member count", 0) : 20;
        auto members = storage::LibraryDirectory::read(disk, *lib, 64);
        std::string out = fmt::format("{}: extent {}, {} sectors, {} members found in the first 64 directory sectors\n",
                                      lib->name, lib->extentSector, lib->allocatedSectors, members.size());
        int shown = 0;
        for (const auto& mm : members) {
            if (shown++ >= count) break;
            out += fmt::format("  {} {:<9} sector {:<7} {:>3} sectors  link {:04X}  attr {:02X}\n", mm.kind, mm.name,
                               mm.relativeSector, mm.sectors, mm.linkAddress, mm.attributes);
        }
        return out;
    }
    if (a.size() > 4) throw MonitorError("show lib cs [id]");
    return controlStorageLibrary(disk, names, a.size() > 3 ? a[3] : std::string());
}

std::string libraryExtractCommand(const DiskBackend& disk, const std::vector<std::string>& a)
{
    if (!isLibraryCsForm(a) || a.size() != 5) throw MonitorError("extract lib cs <id> <file>");
    return controlStorageExtract(disk, a[3], a[4]);
}

std::string disassembleCommand(DisketteBackend* diskette, const DiskBackend* disk, const std::vector<std::string>& a,
                               processors::microcode::CspConvention convention)
{
    if (a.size() < 4 || a.size() > 6) throw MonitorError("dis cs module <name|id> [address] [count]");
    const MediaModule m = findModule(diskette, disk, a[3]);
    const long long address = a.size() > 4 ? parseHexArgument(a[4], "disassembly address", 0xFFFF) : m.origin;
    const int count = a.size() > 5 ? intArgument(a[5], "instruction count", 1) : 16;
    return disassembleModule(m, address, count, convention);
}

namespace {

std::unique_ptr<DisketteBackend> openAttachedDiskette(const configuration::EmulatorConfig& config, bool required)
{
    if (config.diskettePath.empty()) {
        if (required) throw MonitorError("no diskette is attached; use 'attach diskette0 <image>'");
        return nullptr;
    }
    std::string why;
    auto d = DisketteBackend::open(config.diskettePath, true, why);
    if (!d) throw MonitorError("diskette: " + config.diskettePath + ": " + why);
    return d;
}

std::unique_ptr<DiskBackend> openAttachedDisk(const configuration::EmulatorConfig& config, bool required)
{
    if (config.volumePath.empty()) {
        if (required) throw MonitorError("no disk is attached; use 'attach disk0 <image>'");
        return nullptr;
    }
    try {
        return std::make_unique<DiskBackend>(config.volumePath, storage::VolumeMode::ReadOnly);
    } catch (const std::exception& e) {
        throw MonitorError(e.what());
    }
}

}  // namespace

bool inspectAttached(const configuration::EmulatorConfig& config, const std::vector<std::string>& a)
{
    if (a.empty()) return false;
    const std::string verb = lower(a[0]);
    const std::string what = a.size() > 1 ? lower(a[1]) : "";
    const std::string view = a.size() > 2 ? lower(a[2]) : "";
    if (what == "diskette0" && (verb == "vtoc" || verb == "extract" || (verb == "show" && !view.empty()))) {
        auto d = openAttachedDiskette(config, true);
        fmt::print("{}", verb == "vtoc"   ? disketteVtoc(*d)
                         : verb == "show" ? disketteShowCommand(*d, a)
                                          : disketteExtractCommand(*d, a));
        return true;
    }
    if (verb == "export" && what == "diskette0") {
        auto d = openAttachedDiskette(config, true);
        fmt::print("{}", exportCommand(*d, a));
        return true;
    }
    if (what == "tape0" && (verb == "vtoc" || (verb == "show" && view == "files"))) {
        if (!config.tape || config.tape->path.empty())
            throw MonitorError("no tape is attached; use 'attach tape0 <path>'");
        std::string why;
        auto t = storage::openTapeBackend(config.tape->path, true, why);
        if (!t) throw MonitorError("tape: " + config.tape->path + ": " + why);
        fmt::print("{}", verb == "vtoc" ? tapeVtoc(*t) : tapeFiles(*t));
        return true;
    }
    if (verb == "vtoc") {
        fmt::print("{}", vtocCommand(*openAttachedDisk(config, true), a));
        return true;
    }
    if (verb == "show" && what == "disk0" && !view.empty()) {
        fmt::print("{}", sectorCommand(*openAttachedDisk(config, true), a));
        return true;
    }
    if (verb == "extract" && what == "lib") {
        fmt::print("{}", libraryExtractCommand(*openAttachedDisk(config, true), a));
        return true;
    }
    if (verb == "show" && what == "lib") {
        auto disk = openAttachedDisk(config, true);
        std::unique_ptr<DisketteBackend> names;
        if (isLibraryCsForm(a)) {
            try {
                names = openAttachedDiskette(config, false);
            } catch (const MonitorError&) {
                names.reset();   // the names are a courtesy; a bad diskette does not stop the listing
            }
        }
        fmt::print("{}", libraryCommand(*disk, names.get(), a));
        return true;
    }
    if (isModuleDisassembly(a)) {
        auto d = openAttachedDiskette(config, false);
        auto disk = openAttachedDisk(config, false);
        fmt::print("{}", disassembleCommand(d.get(), disk.get(), a, conventionForModel(config.model)));
        return true;
    }
    return false;
}

}  // namespace sim36::monitor::media
