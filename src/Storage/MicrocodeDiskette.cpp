#include "Storage/MicrocodeDiskette.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include <fmt/format.h>

#include "Storage/Ebcdic.h"

namespace sim36::storage {

namespace {

std::string trimmed(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    std::size_t lead = 0;
    while (lead < s.size() && s[lead] == ' ') ++lead;
    return s.substr(lead);
}

std::string ebcdicText(const uint8_t* bytes, std::size_t length)
{
    std::string s = Ebcdic::toAscii(bytes, length);
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) c = '.';
    return trimmed(s);
}

bool knownSymbolFlag(uint8_t f)
{
    switch (f) {
        case 0x40: case 0x41: case 0x81: case 0x82: case 0x84: case 0x88:
        case 0x91: case 0x92: case 0x94: case 0x98: case 0x01:
            return true;
        default:
            return false;
    }
}

bool onDataArea(const DisketteGeometry& g, const DisketteAddress& a)
{
    return a.cylinder >= 1 && g.isValid(a.cylinder, a.head, a.record);
}

}  // namespace

std::string DisketteAddress::toString() const
{
    return fmt::format("{:02}/{}/{:02}", cylinder, head, record);
}

std::optional<MicrocodeDiskette::Identification> MicrocodeDiskette::identify(DisketteBackend& d)
{
    if (!d.formatted()) return std::nullopt;
    std::vector<uint8_t> rec;
    if (!d.readRecord(1, 0, 1, rec) || rec.size() < 0x40) return std::nullopt;
    Identification id;
    id.directoryFirst = DisketteAddress::fromChr(rec[6], rec[7]);
    id.directoryLast = DisketteAddress::fromChr(rec[0x0A], rec[0x0B]);
    const auto& g = d.geometry();
    if (!onDataArea(g, id.directoryFirst) || !onDataArea(g, id.directoryLast)) return std::nullopt;
    auto order = [](const DisketteAddress& a) { return (a.cylinder * 2 + a.head) * 64 + a.record; };
    if (order(id.directoryLast) < order(id.directoryFirst)) return std::nullopt;
    // The identification text: up to the first byte that is not EBCDIC text.
    std::size_t end = 0x10;
    while (end < rec.size() && rec[end] >= 0x40) ++end;
    id.text = ebcdicText(rec.data() + 0x10, end - 0x10);
    return id;
}

MicrocodeModule MicrocodeDiskette::parseRecord(const uint8_t* r)
{
    MicrocodeModule m;
    m.name = ebcdicText(r, 8);
    m.attribute = static_cast<uint16_t>((r[0x08] << 8) | r[0x09]);
    m.description = ebcdicText(r + 0x0A, 32);
    m.flag = r[0x2A];
    m.pages = r[0x2B] + 1;
    m.linkType = r[0x2C];
    m.moduleClass = r[0x2D];
    m.selector = r[0x2E];
    m.id = static_cast<uint16_t>((r[0x2F] << 8) | r[0x30]);
    m.allocation = (r[0x31] << 16) | (r[0x32] << 8) | r[0x33];
    m.textSectors = r[0x35] + 1;
    m.first = DisketteAddress::fromChr(r[0x36], r[0x37]);
    m.symbolOffset = r[0x39];
    m.last = DisketteAddress::fromChr(r[0x3A], r[0x3B]);
    m.flags = r[0x3C];
    m.origin = static_cast<uint16_t>((r[0x3E] << 8) | r[0x3F]);
    return m;
}

std::vector<MicrocodeModule> MicrocodeDiskette::directory(DisketteBackend& d, const Identification& id)
{
    std::vector<MicrocodeModule> out;
    int c = id.directoryFirst.cylinder, h = id.directoryFirst.head, r = id.directoryFirst.record;
    for (;;) {
        std::vector<uint8_t> rec;
        if (!d.readRecord(c, h, r, rec)) break;
        for (std::size_t at = 0; at + kRecordBytes <= rec.size(); at += kRecordBytes) {
            const uint8_t* p = rec.data() + at;
            // A blank or zero name ends the directory.
            if (std::all_of(p, p + 8, [](uint8_t b) { return b == 0x00 || b == 0x40; })) return out;
            MicrocodeModule m = parseRecord(p);
            m.directoryIndex = static_cast<int>(out.size());
            out.push_back(m);
        }
        if (DisketteAddress{c, h, r} == id.directoryLast) break;
        if (!d.next(c, h, r)) break;
    }
    return out;
}

std::vector<uint8_t> MicrocodeDiskette::extent(DisketteBackend& d, const MicrocodeModule& m)
{
    std::vector<uint8_t> out;
    const auto& g = d.geometry();
    if (!onDataArea(g, m.first) || !onDataArea(g, m.last)) return out;
    int c = m.first.cylinder, h = m.first.head, r = m.first.record;
    // Bounded by the medium: a last address before the first ends at the
    // end of the volume rather than looping.
    for (long long guard = 0; guard < 100000; ++guard) {
        std::vector<uint8_t> rec;
        if (!d.readRecord(c, h, r, rec)) return {};
        out.insert(out.end(), rec.begin(), rec.end());
        if (DisketteAddress{c, h, r} == m.last) return out;
        if (!d.next(c, h, r)) return {};
    }
    return {};
}

std::vector<uint8_t> MicrocodeDiskette::text(DisketteBackend& d, const MicrocodeModule& m)
{
    std::vector<uint8_t> e = extent(d, m);
    if (e.size() > static_cast<std::size_t>(m.textBytes())) e.resize(static_cast<std::size_t>(m.textBytes()));
    return e;
}

std::vector<MicrocodeSymbol> MicrocodeDiskette::parseSymbols(const std::vector<uint8_t>& bytes, std::size_t at)
{
    std::vector<MicrocodeSymbol> out;
    for (; at + 12 <= bytes.size(); at += 12) {
        const uint8_t f = bytes[at];
        if (!knownSymbolFlag(f)) break;
        if (f == 0x01) continue;
        MicrocodeSymbol s;
        s.flag = f;
        s.name = ebcdicText(bytes.data() + at + 1, 8);
        s.address = static_cast<uint16_t>((bytes[at + 9] << 8) | bytes[at + 10]);
        out.push_back(s);
    }
    return out;
}

std::vector<MicrocodeSymbol> MicrocodeDiskette::symbols(DisketteBackend& d, const MicrocodeModule& m)
{
    std::vector<uint8_t> e = extent(d, m);
    return parseSymbols(e, static_cast<std::size_t>(m.textBytes()));
}

const MicrocodeModule* MicrocodeDiskette::find(const std::vector<MicrocodeModule>& modules, const std::string& key)
{
    auto upper = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string k = upper(key);
    for (const auto& m : modules)
        if (upper(m.name) == k) return &m;
    if (k.size() == 4 && std::all_of(k.begin(), k.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })) {
        const auto id = static_cast<uint16_t>(std::strtoul(k.c_str(), nullptr, 16));
        for (const auto& m : modules)
            if (m.id == id) return &m;
    }
    return nullptr;
}

}  // namespace sim36::storage
