#include "Monitor/MachineSnapshot.h"

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <stdexcept>
#include <utility>

#include <fmt/format.h>
#include <zlib.h>

#include "Host/HostFile.h"
#include "Machine/Machine.h"
#include "Processors/Microcode/MicrocodeControlProcessor.h"
#include "Storage/DiskBackend.h"

namespace sim36::monitor {

namespace fs = std::filesystem;
using configuration::EmulatorConfig;
using configuration::StationConfig;
using configuration::TapeConfig;
using processors::controlstorage::ActionControlElementQueue;
using processors::controlstorage::As36ControlStorageProcessor;

namespace {

const uint8_t kMagic[8] = {'S', '3', '6', 'C', 'K', 'P', 'T', 0};
constexpr int kCopyBufferBytes = 1024 * 1024;
constexpr long long kMaxMediaBytes = 1024LL * 1024 * 1024 * 4;
constexpr long long kMaxMicrocodeRecord = 1024LL * 1024 * 1024;

// A constructed microcode CSP machine's control processor, or null.
processors::microcode::MicrocodeControlProcessor* microcodeOf(machine::Machine& m)
{
    return dynamic_cast<processors::microcode::MicrocodeControlProcessor*>(&m.controlProcessor());
}

[[noreturn]] void invalid(const std::string& what) { throw std::runtime_error(what); }

int boundedInt(int n, int lo, int hi, const std::string& what)
{
    if (n < lo || n > hi) invalid(what + " is out of range");
    return n;
}

long long boundedLong(long long n, long long lo, long long hi, const std::string& what)
{
    if (n < lo || n > hi) invalid(what + " is out of range");
    return n;
}

}  // namespace

// A gzip output stream with the .NET BinaryWriter's encodings: little-endian
// integers, one-byte booleans, strings as UTF-8 with a 7-bit-encoded byte
// length, preceded here by a presence flag for a null string.
class MachineSnapshot::Writer {
public:
    explicit Writer(const std::string& path) : file_(gzopen(path.c_str(), "wb"))
    {
        if (file_ == nullptr) invalid("cannot create " + path);
    }
    // A writer that writes nothing and counts: how long a section will be,
    // for the index ahead of it.
    Writer() : file_(nullptr), counting_(true) {}
    long long written() const { return written_; }
    ~Writer()
    {
        if (file_ != nullptr) gzclose(file_);
    }
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    void close()
    {
        if (file_ != nullptr && gzclose(file_) != Z_OK) {
            file_ = nullptr;
            invalid("cannot finish the checkpoint stream");
        }
        file_ = nullptr;
    }

    void raw(const void* data, std::size_t length)
    {
        written_ += static_cast<long long>(length);
        if (counting_) return;
        const char* p = static_cast<const char*>(data);
        while (length > 0) {
            unsigned chunk = static_cast<unsigned>(std::min<std::size_t>(length, 1u << 30));
            if (gzwrite(file_, p, chunk) != static_cast<int>(chunk)) invalid("checkpoint write failed");
            p += chunk;
            length -= chunk;
        }
    }
    void u8(uint8_t v) { raw(&v, 1); }
    void boolean(bool v) { u8(v ? 1 : 0); }
    void u16(uint16_t v)
    {
        uint8_t b[2] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
        raw(b, 2);
    }
    void i32(int32_t v)
    {
        uint32_t u = static_cast<uint32_t>(v);
        uint8_t b[4] = {static_cast<uint8_t>(u), static_cast<uint8_t>(u >> 8), static_cast<uint8_t>(u >> 16),
                        static_cast<uint8_t>(u >> 24)};
        raw(b, 4);
    }
    void i64(int64_t v)
    {
        uint64_t u = static_cast<uint64_t>(v);
        uint8_t b[8];
        for (int i = 0; i < 8; i++) b[i] = static_cast<uint8_t>(u >> (8 * i));
        raw(b, 8);
    }
    void u64(uint64_t v) { i64(static_cast<int64_t>(v)); }
    // BinaryWriter.Write(string): 7-bit-encoded UTF-8 byte count, then the bytes.
    void dotnetString(const std::string& s)
    {
        std::size_t n = s.size();
        do {
            uint8_t b = static_cast<uint8_t>(n & 0x7F);
            n >>= 7;
            if (n != 0) b |= 0x80;
            u8(b);
        } while (n != 0);
        raw(s.data(), s.size());
    }
    // The reference writes a presence flag before every string so a null
    // string round-trips; SIM/36 has no null strings, so present is always
    // true.
    void string(const std::string& s)
    {
        boolean(true);
        dotnetString(s);
    }
    void ints(const std::vector<int>& v)
    {
        i32(static_cast<int32_t>(v.size()));
        for (int x : v) i32(x);
    }
    void strings(const std::vector<std::string>& v)
    {
        i32(static_cast<int32_t>(v.size()));
        for (const auto& s : v) string(s);
    }
    void bytes(const std::vector<uint8_t>& b, bool present = true)
    {
        boolean(present);
        if (!present) return;
        i32(static_cast<int32_t>(b.size()));
        raw(b.data(), b.size());
    }
    void file(const std::string& path)
    {
        bool present = !path.empty() && fs::exists(path) && fs::is_regular_file(path);
        boolean(present);
        if (!present) return;
        long long length = static_cast<long long>(fs::file_size(path));
        i64(length);
        if (counting_) {
            written_ += length;
            return;
        }
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (f == nullptr) invalid("cannot read " + path);
        copyFrom(f, length, path);
        std::fclose(f);
    }
    // A fixed-disk image with the sectors an overlay attach holds in memory
    // laid over the file's own, streamed: the checkpoint carries what the
    // guest sees, not what the file on the host still says.
    void overlaidFile(const std::string& path, const std::map<long long, std::vector<uint8_t>>& overlay)
    {
        constexpr long long kSector = storage::DiskBackend::kSectorBytes;
        long long length = static_cast<long long>(fs::file_size(path));
        boolean(true);
        i64(length);
        if (counting_) {
            written_ += length;
            return;
        }
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (f == nullptr) invalid("cannot read " + path);
        std::vector<char> buf(kCopyBufferBytes);   // a whole number of sectors
        long long at = 0;
        auto next = overlay.begin();
        while (at < length) {
            std::size_t want = static_cast<std::size_t>(std::min<long long>(length - at, kCopyBufferBytes));
            std::size_t n = std::fread(buf.data(), 1, want, f);
            if (n != want) {
                std::fclose(f);
                invalid("short read of " + path);
            }
            const long long end = at + static_cast<long long>(n);
            for (; next != overlay.end() && next->first * kSector < end; ++next) {
                const long long offset = next->first * kSector - at;
                if (offset < 0) continue;
                const std::size_t count =
                    std::min(next->second.size(), static_cast<std::size_t>(end - next->first * kSector));
                std::memcpy(buf.data() + offset, next->second.data(), count);
            }
            raw(buf.data(), n);
            at = end;
        }
        std::fclose(f);
    }
    void directory(const std::string& path)
    {
        bool present = !path.empty() && fs::exists(path) && fs::is_directory(path);
        boolean(present);
        if (!present) return;
        fs::path root = fs::absolute(path);
        std::vector<fs::path> files;
        for (const auto& entry : fs::recursive_directory_iterator(root))
            if (entry.is_regular_file()) files.push_back(fs::absolute(entry.path()));
        std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) { return a.string() < b.string(); });
        i32(static_cast<int32_t>(files.size()));
        for (const auto& f : files) {
            std::string rel = fs::relative(f, root).generic_string();
            string(rel);
            long long length = static_cast<long long>(fs::file_size(f));
            i64(length);
            if (counting_) {
                written_ += length;
                continue;
            }
            std::FILE* in = std::fopen(f.string().c_str(), "rb");
            if (in == nullptr) invalid("cannot read " + f.string());
            copyFrom(in, length, f.string());
            std::fclose(in);
        }
    }

private:
    void copyFrom(std::FILE* in, long long bytes, const std::string& what)
    {
        std::vector<char> buf(kCopyBufferBytes);
        while (bytes > 0) {
            std::size_t want = static_cast<std::size_t>(std::min<long long>(bytes, kCopyBufferBytes));
            std::size_t n = std::fread(buf.data(), 1, want, in);
            if (n == 0) invalid("short read of " + what);
            raw(buf.data(), n);
            bytes -= static_cast<long long>(n);
        }
    }
    gzFile file_;
    bool counting_ = false;
    long long written_ = 0;
};

class MachineSnapshot::Reader {
public:
    explicit Reader(const std::string& path) : file_(gzopen(path.c_str(), "rb"))
    {
        if (file_ == nullptr) invalid("cannot open " + path);
    }
    ~Reader()
    {
        if (file_ != nullptr) gzclose(file_);
    }
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    void raw(void* data, std::size_t length, const std::string& what)
    {
        char* p = static_cast<char*>(data);
        while (length > 0) {
            unsigned chunk = static_cast<unsigned>(std::min<std::size_t>(length, 1u << 30));
            int n = gzread(file_, p, chunk);
            if (n <= 0) invalid("short " + what);
            position_ += n;
            p += n;
            length -= static_cast<std::size_t>(n);
        }
    }
    // Bytes of the decompressed stream read so far.
    long long position() const { return position_; }
    // Read and drop `bytes`: a section this reader does not take.
    void skip(long long bytes)
    {
        std::vector<char> buf(kCopyBufferBytes);
        while (bytes > 0) {
            const auto want = static_cast<unsigned>(std::min<long long>(bytes, kCopyBufferBytes));
            const int n = gzread(file_, buf.data(), want);
            if (n <= 0) invalid("short checkpoint section");
            position_ += n;
            bytes -= n;
        }
    }
    bool atEnd()
    {
        char c;
        return gzread(file_, &c, 1) <= 0;
    }
    uint8_t u8(const std::string& what = "checkpoint byte")
    {
        uint8_t v;
        raw(&v, 1, what);
        return v;
    }
    bool boolean() { return u8("checkpoint flag") != 0; }
    uint16_t u16()
    {
        uint8_t b[2];
        raw(b, 2, "checkpoint halfword");
        return static_cast<uint16_t>(b[0] | (b[1] << 8));
    }
    int32_t i32()
    {
        uint8_t b[4];
        raw(b, 4, "checkpoint integer");
        return static_cast<int32_t>(static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
                                    (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24));
    }
    int64_t i64()
    {
        uint8_t b[8];
        raw(b, 8, "checkpoint long");
        uint64_t u = 0;
        for (int i = 0; i < 8; i++) u |= static_cast<uint64_t>(b[i]) << (8 * i);
        return static_cast<int64_t>(u);
    }
    uint64_t u64() { return static_cast<uint64_t>(i64()); }
    std::string dotnetString()
    {
        std::size_t n = 0;
        int shift = 0;
        for (;;) {
            uint8_t b = u8("checkpoint string length");
            n |= static_cast<std::size_t>(b & 0x7F) << shift;
            if ((b & 0x80) == 0) break;
            shift += 7;
            if (shift > 35) invalid("checkpoint string length is malformed");
        }
        if (n > 1024 * 1024) invalid("checkpoint string is too large");
        std::string s(n, '\0');
        if (n != 0) raw(&s[0], n, "checkpoint string");
        return s;
    }
    std::string string()
    {
        if (!boolean()) return std::string();
        return dotnetString();
    }
    std::vector<int> ints(const std::string& what)
    {
        int n = boundedInt(i32(), 0, 1024 * 1024, what + " count");
        std::vector<int> v(static_cast<std::size_t>(n));
        for (int i = 0; i < n; i++) v[static_cast<std::size_t>(i)] = i32();
        return v;
    }
    std::vector<std::string> strings(const std::string& what)
    {
        int n = boundedInt(i32(), 0, 1024 * 1024, what + " count");
        std::vector<std::string> v(static_cast<std::size_t>(n));
        for (int i = 0; i < n; i++) v[static_cast<std::size_t>(i)] = string();
        return v;
    }
    bool bytes(std::vector<uint8_t>& out, int max, const std::string& what)
    {
        if (!boolean()) return false;
        int n = boundedInt(i32(), 0, max, what + " length");
        out.resize(static_cast<std::size_t>(n));
        if (n != 0) raw(out.data(), out.size(), what);
        return true;
    }
    std::string file(const std::string& directory, const std::string& name)
    {
        if (!boolean()) return std::string();
        long long length = boundedLong(i64(), 0, kMaxMediaBytes, name + " length");
        fs::path path = fs::path(directory) / name;
        std::FILE* f = std::fopen(path.string().c_str(), "wb");
        if (f == nullptr) invalid("cannot create " + path.string());
        copyTo(f, length);
        std::fclose(f);
        return path.string();
    }
    std::string directory(const std::string& directory, const std::string& name)
    {
        if (!boolean()) return std::string();
        fs::path root = fs::path(directory) / name;
        fs::create_directories(root);
        int count = boundedInt(i32(), 0, 100000, "tape file count");
        std::string prefix = fs::absolute(root).lexically_normal().string();
        if (prefix.empty() || prefix.back() != static_cast<char>(fs::path::preferred_separator))
            prefix += static_cast<char>(fs::path::preferred_separator);
        for (int i = 0; i < count; i++) {
            std::string rel = string();
            fs::path target = fs::absolute(root / rel).lexically_normal();
            if (target.string().compare(0, prefix.size(), prefix) != 0) invalid("unsafe tape member path");
            long long length = boundedLong(i64(), 0, kMaxMediaBytes, "tape member length");
            fs::create_directories(target.parent_path());
            std::FILE* f = std::fopen(target.string().c_str(), "wb");
            if (f == nullptr) invalid("cannot create " + target.string());
            copyTo(f, length);
            std::fclose(f);
        }
        return root.string();
    }

private:
    void copyTo(std::FILE* out, long long bytes)
    {
        std::vector<char> buf(kCopyBufferBytes);
        while (bytes > 0) {
            std::size_t want = static_cast<std::size_t>(std::min<long long>(bytes, kCopyBufferBytes));
            int n = gzread(file_, buf.data(), static_cast<unsigned>(want));
            if (n <= 0) invalid("short checkpoint media");
            position_ += n;
            if (std::fwrite(buf.data(), 1, static_cast<std::size_t>(n), out) != static_cast<std::size_t>(n))
                invalid("cannot write checkpoint media");
            bytes -= n;
        }
    }
    gzFile file_;
    long long position_ = 0;
};

void MachineSnapshot::save(const std::string& path, const EmulatorConfig& definition, machine::Machine* machine,
                           uint32_t pendingTrace)
{
    std::vector<uint8_t> microcodeRecord;
    if (definition.volumePath.empty() || !fs::exists(definition.volumePath))
        throw std::runtime_error("snapshot requires the configured fixed disk");
    if (!definition.diskettePath.empty() && !fs::exists(definition.diskettePath) &&
        (machine == nullptr || !machine->media().diskette.hasMedium()))
        throw std::runtime_error("configured diskette is absent");
    if (machine != nullptr) {
        // The runtime record is the native model's own state or the microcode
        // CSP's record; any other control processor has none.  Refuse before
        // anything is written rather than fail partway through the archive.
        if (machine->controlProcessor().nativeModel() == nullptr && microcodeOf(*machine) == nullptr)
            throw std::runtime_error(fmt::format(
                "save snapshot: the {} control storage processor cannot be checkpointed",
                machine->controlProcessor().modelName()));
        if (machine->scheduler.pending() != 0)
            throw std::runtime_error("save snapshot requires an empty scheduler queue; run to a device boundary first");
        if (machine->devices().pendingScreenSaveCount() != 0)
            throw std::runtime_error("save snapshot must wait: a terminal Save Screen is outstanding");
        if (machine->devices().pendingScreenReadCount() != 0)
            throw std::runtime_error("save snapshot must wait: a terminal Read Screen is outstanding");
        // An outstanding PUT-with-invite is carried: the device set saves
        // each one's IOB, unit and unit block, the station its read mode,
        // and the console its screen and read command, so the operator's
        // answer completes it after a restore.
        for (auto& s : machine->stations()) {
            // On the microcode CSP the display itself is in the record and a
            // client only watches it, but the keys of an input record that
            // no poll has fetched yet are in neither.
            if (machine->twinaxDisplay(*s) != nullptr) {
                if (s->pendingInput() != 0 || s->backend().unsolicitedRequestPending())
                    throw std::runtime_error("save snapshot must wait: station " + s->id() +
                                             " has input waiting; run the machine until it is taken");
                continue;
            }
            // The operator console is an in-process attachment that is
            // reconstructed with every machine, not a live TN5250
            // transport.  Only external station sessions make a native
            // checkpoint non-portable.
            // The guest must have seen a display go off: restored, it would
            // believe the display is on.  One that powered off never looks.
            if (!s->isConsole() && !s->attached() && s->backend().powerOffPending() &&
                !machine->controlProcessor().powerOffRequested())
                throw std::runtime_error("save snapshot must wait: station " + s->id() +
                                         " was just switched off; run the machine until it is seen");
            if (!s->isConsole() && (s->attached() || s->pendingInput() != 0 || s->attentionPending()))
                throw std::runtime_error("save snapshot cannot capture a connected display; use 'disconnect station " +
                                         s->id() + "' first");
        }
        for (auto& a : machine->twinaxAddresses())
            if (a.printer->attached())
                throw std::runtime_error("save snapshot cannot capture a live twinax printer; unplug printer " +
                                         a.printer->name() + " first");
        // A printer writing to the console, a file or a job directory is
        // local state the checkpoint carries; only a TN5250 printer client
        // that is actually connected cannot be.
        // On the microcode CSP the printer itself is in the record, and its
        // client has all that was printed: only a job begun there would be
        // cut in two.
        for (auto& p : machine->printers())
            if (p->backend().liveSession() && machine->twinaxPrinter(*p) != nullptr) {
                if (p->backend().jobHasOutput())
                    throw std::runtime_error("save snapshot must wait: printer " + p->id() +
                                             " has a job with its client; run the machine until it ends");
            } else if (p->backend().liveSession())
                throw std::runtime_error("save snapshot cannot capture a live TN5250 printer transport; detach printer " +
                                         p->id() + " first");
        // The archive copies the tape medium from disk: what the guest wrote
        // must be there first.
        machine->media().tape.sync();
        // The microcode CSP's record is taken whole before the file is
        // opened: a machine at a point it cannot be written down at refuses
        // here, with nothing written.
        if (auto* microcode = microcodeOf(*machine)) microcodeRecord = microcode->saveCheckpoint();
    }

    fs::path full = fs::absolute(path);
    fs::path dir = full.parent_path();
    if (!dir.empty()) fs::create_directories(dir);
    std::string temp = full.string() + ".tmp-" + host::HostFile::randomHex(32);
    try {
        {
            // The sections, each written by one function: once into a
            // counting writer for the index, then into the file.
            std::vector<std::pair<std::string, std::function<void(Writer&)>>> parts;
            parts.emplace_back(kSectionDefinition, [&](Writer& w) { writeConfig(w, definition); });
            parts.emplace_back(kSectionMachine, [&](Writer& w) {
                w.boolean(machine != nullptr);
                w.i32(static_cast<int32_t>(machine == nullptr ? pendingTrace : machine->trace.flags.load()));
                w.boolean(machine == nullptr ? definition.volumeReadOnly : machine->diskBackend().readOnly());
                w.boolean(machine != nullptr && machine->media().diskette.hasMedium()
                              ? machine->media().diskette.medium()->readOnly()
                              : definition.disketteReadOnly);
                w.boolean(machine != nullptr && machine->media().tape.medium() != nullptr
                              ? machine->media().tape.medium()->readOnly()
                              : definition.tape == nullptr ? false : definition.tape->readOnly);
            });
            parts.emplace_back(kSectionDisk, [&](Writer& w) { writeVolume(w, definition, machine); });
            const std::string diskette = machine != nullptr && machine->media().diskette.hasMedium()
                                             ? machine->media().diskette.medium()->path()
                                             : definition.diskettePath;
            parts.emplace_back(kSectionDiskette, [&](Writer& w) { w.file(diskette); });
            const std::string tape = machine != nullptr && machine->media().tape.medium() != nullptr
                                         ? machine->media().tape.medium()->path()
                                     : definition.tape == nullptr ? std::string()
                                                                  : definition.tape->path;
            parts.emplace_back(kSectionTape, [&](Writer& w) { w.directory(tape); });
            // A one-file image goes in its own section with its extension,
            // which says how it is framed (AWSTAPE for .aws, SIMH else).
            if (!tape.empty() && fs::is_regular_file(tape))
                parts.emplace_back(kSectionTapeFile, [&](Writer& w) {
                    w.string(fs::path(tape).extension().string());
                    w.file(tape);
                });
            if (machine != nullptr) {
                if (microcodeOf(*machine) != nullptr) {
                    parts.emplace_back(kSectionMicrocode,
                                       [&](Writer& w) { w.raw(microcodeRecord.data(), microcodeRecord.size()); });
                    if (!machine->printers().empty())
                        parts.emplace_back(kSectionPrinters, [&](Writer& w) {
                            writePrinters(w, *machine);
                            for (auto& p : machine->printers()) w.boolean(p->backend().captureHostState().printed);
                        });
                } else
                    parts.emplace_back(kSectionNative, [&](Writer& w) { writeRuntime(w, *machine); });
            }
            std::vector<long long> lengths;
            for (auto& [name, body] : parts) {
                Writer counter;
                body(counter);
                lengths.push_back(counter.written());
            }
            Writer w(temp);
            w.raw(kMagic, sizeof kMagic);
            w.i32(kVersion);
            w.i32(static_cast<int32_t>(parts.size()));
            for (std::size_t i = 0; i < parts.size(); ++i) {
                w.string(parts[i].first);
                w.i64(lengths[i]);
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                const long long before = w.written();
                parts[i].second(w);
                if (w.written() - before != lengths[i])
                    invalid("the " + parts[i].first + " section changed while it was written");
            }
            w.close();
        }
        host::HostFile::replace(temp, full);
    } catch (...) {
        std::error_code ec;
        fs::remove(temp, ec);
        throw;
    }
}

void MachineSnapshot::keepHostBindings(configuration::EmulatorConfig& restored, const configuration::EmulatorConfig& live)
{
    restored.stationMultiplex = live.stationMultiplex;
    restored.terminalGui = live.terminalGui;
    // Where this host keeps the IPL ROS files and the autoinstall media.
    restored.firmwarePaths = live.firmwarePaths;
    restored.autoinstallCache = live.autoinstallCache;
    restored.multiplexHost = live.multiplexHost;
    restored.multiplexPort = live.multiplexPort;
    restored.twx1 = live.twx1;
    for (auto& s : restored.stations)
        for (const auto& l : live.stations)
            if (l.id() == s.id()) {
                s.listenHost = l.listenHost;
                s.listenPort = l.listenPort;
                if (!s.isPrinter()) s.access = l.access;
                break;
            }
}

MachineSnapshot::Index MachineSnapshot::readIndex(Reader& r)
{
    uint8_t magic[sizeof kMagic];
    r.raw(magic, sizeof magic, "header");
    if (std::memcmp(magic, kMagic, sizeof kMagic) != 0) invalid("not a SIM/36 checkpoint");
    Index index;
    index.version = r.i32();
    if (index.version != kVersion) {
        if (index.version > 0 && index.version < kFirstIndexedVersion)
            invalid(fmt::format("checkpoint version {} predates the section index; this build reads version {} only",
                                index.version, kVersion));
        invalid(fmt::format("unsupported checkpoint version {}; this build reads version {} only",
                            index.version, kVersion));
    }
    const int count = boundedInt(r.i32(), 0, 1024, "checkpoint section count");
    for (int i = 0; i < count; ++i) {
        Section s;
        s.name = r.string();
        s.length = boundedLong(r.i64(), 0, 64 * kMaxMediaBytes, "checkpoint section " + s.name + " length");
        index.sections.push_back(s);
    }
    long long at = r.position();
    for (Section& s : index.sections) {
        s.offset = at;
        at += s.length;
    }
    return index;
}

MachineSnapshot::Index MachineSnapshot::readIndex(const std::string& path)
{
    Reader r(fs::absolute(path).string());
    return readIndex(r);
}

std::vector<uint8_t> MachineSnapshot::readSection(const std::string& path, const std::string& name, long long maxBytes)
{
    Reader r(fs::absolute(path).string());
    const Index index = readIndex(r);
    for (const Section& s : index.sections) {
        if (s.name != name) continue;
        if (s.length > maxBytes)
            invalid(fmt::format("checkpoint section {} holds {} bytes, more than the {} asked for", name, s.length,
                                maxBytes));
        r.skip(s.offset - r.position());
        std::vector<uint8_t> bytes(static_cast<std::size_t>(s.length));
        if (!bytes.empty()) r.raw(bytes.data(), bytes.size(), "checkpoint section " + name);
        return bytes;
    }
    invalid("the checkpoint has no " + name + " section");
}

bool MachineSnapshot::isMediaSection(const std::string& name)
{
    return name == kSectionDisk || name == kSectionDiskette || name == kSectionTape || name == kSectionTapeFile;
}

MachineSnapshot::Extracted MachineSnapshot::extractMedium(const std::string& path, const std::string& name,
                                                          const std::string& out, bool replace)
{
    if (!isMediaSection(name))
        invalid(fmt::format("{} is not a media section; extract {}, {}, {} or {}", name, kSectionDisk, kSectionDiskette,
                            kSectionTape, kSectionTapeFile));
    const fs::path target = fs::absolute(out).lexically_normal();
    std::error_code ec;
    const bool exists = fs::exists(fs::symlink_status(target, ec));
    if (exists && !replace) invalid(target.string() + " exists");
    // An image never replaces a folder; only a folder tape does.
    if (exists && name != kSectionTape && fs::is_directory(target, ec)) invalid(target.string() + " is a folder");
    const fs::path folder = target.parent_path();
    if (!fs::is_directory(folder, ec)) invalid("there is no folder " + folder.string());

    Reader r(fs::absolute(path).string());
    const Index index = readIndex(r);
    auto find = [&index](const std::string& n) -> const Section* {
        for (const Section& s : index.sections)
            if (s.name == n) return &s;
        return nullptr;
    };
    // A section holding only its "no medium" flag.
    auto holdsMedium = [&find](const std::string& n) {
        const Section* s = find(n);
        return s != nullptr && s->length > 1;
    };
    const Section* section = find(name);
    if (section == nullptr || !holdsMedium(name)) {
        if (name == kSectionDiskette) invalid("the checkpoint holds no diskette");
        if (name == kSectionTape && holdsMedium(kSectionTapeFile))
            invalid(fmt::format("the checkpoint's tape is a single-file image; extract {}", kSectionTapeFile));
        if (name == kSectionTapeFile && holdsMedium(kSectionTape))
            invalid(fmt::format("the checkpoint's tape is a folder; extract {}", kSectionTape));
        if (name == kSectionTape || name == kSectionTapeFile) invalid("the checkpoint holds no tape");
        invalid("the checkpoint has no " + name + " section");
    }
    r.skip(section->offset - r.position());

    // Written beside the target and renamed into place: a failure partway
    // leaves no half-written image under the name asked for.
    const fs::path temp = folder / (target.filename().string() + ".part-" + host::HostFile::randomHex(16));
    Extracted x;
    try {
        if (name == kSectionTape) {
            x.folder = true;
            if (r.directory(folder.string(), temp.filename().string()).empty()) invalid("the checkpoint holds no tape");
            x.files = 0;
            for (const auto& entry : fs::recursive_directory_iterator(temp))
                if (entry.is_regular_file()) {
                    ++x.files;
                    x.bytes += static_cast<long long>(entry.file_size());
                }
        } else {
            if (name == kSectionTapeFile) x.extension = r.string();
            if (r.file(folder.string(), temp.filename().string()).empty())
                invalid("the checkpoint holds no " + name + " medium");
            x.bytes = static_cast<long long>(fs::file_size(temp));
        }
        if (r.position() != section->offset + section->length)
            invalid("checkpoint section " + name + " does not fill its length");
        // A file replaces a file in one step; a folder tape's old copy (or
        // whatever stood at its name) goes first.
        if (exists && x.folder) fs::remove_all(target);
        host::HostFile::replace(temp, target);
    } catch (...) {
        fs::remove_all(temp, ec);
        throw;
    }
    return x;
}

namespace {

// Position `r` at the start of the named section.
template <typename R, typename I>
void seekSection(R& r, const I& index, const std::string& name)
{
    for (const auto& s : index.sections) {
        if (s.name != name) continue;
        r.skip(s.offset - r.position());
        return;
    }
    invalid("the checkpoint has no " + name + " section");
}

}  // namespace

EmulatorConfig MachineSnapshot::readDefinition(const std::string& path)
{
    Reader r(fs::absolute(path).string());
    const Index index = readIndex(r);
    seekSection(r, index, kSectionDefinition);
    return readConfig(r);
}

MachineSnapshot::RuntimeState MachineSnapshot::readNativeRuntime(const std::string& path)
{
    Reader r(fs::absolute(path).string());
    const Index index = readIndex(r);
    seekSection(r, index, kSectionNative);
    return readRuntime(r);
}

MachineSnapshot::Loaded MachineSnapshot::load(const std::string& path)
{
    fs::path full = fs::absolute(path);
    std::string media = full.string() + ".media-" + host::HostFile::randomHex(32);
    fs::create_directories(media);
    try {
        Reader r(full.string());
        const Index index = readIndex(r);
        Loaded answer;
        bool tapeReadOnly = false;
        bool haveRuntime = false;
        // Each section where its index says, and exactly as long; a section
        // this build does not know is passed over.
        std::vector<std::string> seen;
        for (const Section& section : index.sections) {
            if (r.position() != section.offset) invalid("checkpoint section " + section.name + " is misplaced");
            const std::string& n = section.name;
            if (n == kSectionDefinition) {
                answer.config = readConfig(r);
            } else if (n == kSectionMachine) {
                answer.powered = r.boolean();
                answer.trace = static_cast<uint32_t>(r.i32());
                answer.config.volumeReadOnly = r.boolean();
                answer.config.disketteReadOnly = r.boolean();
                tapeReadOnly = r.boolean();
            } else if (n == kSectionDisk) {
                answer.config.volumePath = r.file(media, "disk0.img");
            } else if (n == kSectionDiskette) {
                answer.config.diskettePath = r.file(media, "diskette0.img");
            } else if (n == kSectionTape) {
                std::string tape = r.directory(media, "tape0");
                if (answer.config.tape == nullptr && !tape.empty()) answer.config.tape = std::make_unique<TapeConfig>();
                if (answer.config.tape != nullptr) {
                    answer.config.tape->path = tape;
                    answer.config.tape->readOnly = tapeReadOnly;
                }
            } else if (n == kSectionTapeFile) {
                const std::string extension = r.string();
                if (extension.size() > 8 || (!extension.empty() && extension[0] != '.') ||
                    !std::all_of(extension.begin() + (extension.empty() ? 0 : 1), extension.end(),
                                 [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }))
                    invalid("unsafe tape image extension");
                const std::string tape = r.file(media, "tape0" + extension);
                if (!tape.empty()) {
                    if (answer.config.tape == nullptr) answer.config.tape = std::make_unique<TapeConfig>();
                    answer.config.tape->path = tape;
                    answer.config.tape->readOnly = tapeReadOnly;
                }
            } else if (n == kSectionNative) {
                answer.runtime = std::make_unique<RuntimeState>(readRuntime(r));
                haveRuntime = true;
            } else if (n == kSectionMicrocode) {
                answer.runtime = std::make_unique<RuntimeState>();
                answer.runtime->microcode = true;
                if (section.length > kMaxMicrocodeRecord) invalid("the microcode CSP record is too large");
                answer.runtime->microcodeRecord.resize(static_cast<std::size_t>(section.length));
                if (section.length != 0)
                    r.raw(answer.runtime->microcodeRecord.data(), answer.runtime->microcodeRecord.size(),
                          "microcode CSP record");
                haveRuntime = true;
            } else if (n == kSectionPrinters && answer.runtime != nullptr && answer.runtime->microcode) {
                readPrinters(r, *answer.runtime);
                for (PrinterState& p : answer.runtime->printers) p.printed = r.boolean();
            } else {
                r.skip(section.length);
            }
            if (r.position() != section.offset + section.length)
                invalid("checkpoint section " + n + " does not fill its length");
            seen.push_back(n);
        }
        for (const char* required : {kSectionDefinition, kSectionMachine, kSectionDisk, kSectionDiskette, kSectionTape})
            if (std::find(seen.begin(), seen.end(), required) == seen.end())
                invalid(std::string("the checkpoint has no ") + required + " section");
        if (answer.powered != haveRuntime)
            invalid(answer.powered ? "the checkpoint's machine is constructed but it has no runtime section"
                                   : "the checkpoint has a runtime section but no constructed machine");
        // The stream must end exactly here: the trailer is checked by the
        // decompressor before the record is accepted.
        if (!r.atEnd()) invalid("trailing checkpoint data");
        answer.mediaDirectory = media;
        return answer;
    } catch (...) {
        std::error_code ec;
        fs::remove_all(media, ec);
        throw;
    }
}

std::vector<uint8_t> MachineSnapshot::writeDiagnosticRuntime(machine::Machine& machine)
{
    // The diagnostic record is the plain (uncompressed) BinaryWriter stream:
    // write it through the same encoder into a temporary file and read it
    // back, so that one encoder serves both paths.
    std::string temp = (host::HostFile::temporaryDirectory() / ("sim36-runtime-" + host::HostFile::randomHex(16))).string();
    // The record is guest storage: the file is created owner-only and
    // exclusively before the encoder opens it, so no other user can read it
    // and a planted file or link at this name is refused.
    if (const int error = host::HostFile::createPrivate(temp); error != 0)
        invalid(fmt::format("cannot create {}: {}", temp, std::strerror(error)));
    // The temporary file goes whether the encoder finishes or throws.
    struct RemoveOnExit {
        std::string path;
        explicit RemoveOnExit(std::string p) : path(std::move(p)) {}
        RemoveOnExit(const RemoveOnExit&) = delete;
        RemoveOnExit& operator=(const RemoveOnExit&) = delete;
        ~RemoveOnExit()
        {
            std::error_code ec;
            fs::remove(path, ec);
        }
    } removeOnExit{temp};
    std::vector<uint8_t> out;
    {
        Writer w(temp);
        w.i32(kVersion);
        writeRuntime(w, machine);
        w.close();
    }
    // Inflate it back to the raw record.
    gzFile f = gzopen(temp.c_str(), "rb");
    if (f != nullptr) {
        std::vector<char> buf(kCopyBufferBytes);
        for (;;) {
            int n = gzread(f, buf.data(), static_cast<unsigned>(buf.size()));
            if (n <= 0) break;
            out.insert(out.end(), buf.begin(), buf.begin() + n);
        }
        gzclose(f);
    }
    return out;
}

void MachineSnapshot::writeVolume(Writer& w, const EmulatorConfig& definition, machine::Machine* machine)
{
    // An overlay attach holds the guest's writes in memory; the saved image
    // carries them, and the overlay mode (in the definition) is restored
    // over it, so the file on the host is still never written.
    if (machine != nullptr && machine->diskBackend().isOverlay()) {
        w.overlaidFile(machine->diskBackend().path(), machine->diskBackend().overlay());
        return;
    }
    w.file(definition.volumePath);
}

void MachineSnapshot::writeConfig(Writer& w, const EmulatorConfig& c)
{
    w.string(c.model);
    w.i32(static_cast<int32_t>(c.modelOrigin));
    w.string(c.modelEvidence);
    w.string(c.cspType);
    w.i32(c.mainStorageKb);
    w.i32(c.taskWorkAreaSectors);
    w.string(c.hostModel);
    w.i32(c.hostProcessorFeature);
    w.string(c.hostProcessorModel);
    w.string(c.iplType);
    w.string(c.iplSourceName);
    w.i32(c.iplOption);
    w.string(c.cspAttachments);
    w.boolean(c.listenerAutoSignOn);
    w.boolean(c.consoleSignOnUseRouter);
    w.boolean(c.consoleSignOnStatement);
    w.boolean(c.consoleSignOnRequest);
    w.i32(c.consoleSignOnRouterKey);
    w.boolean(c.wsInteractive);
    w.boolean(c.stationMultiplex);
    w.string(c.multiplexHost);
    w.i32(c.multiplexPort);
    w.boolean(c.volumeReadOnly);
    w.boolean(c.volumeOverlay);
    w.boolean(c.disketteReadOnly);
    w.boolean(c.tape != nullptr);
    if (c.tape != nullptr) w.boolean(c.tape->readOnly);
    w.i32(static_cast<int32_t>(c.commLines.size()));
    for (const auto& l : c.commLines) {
        w.i32(l.line);
        w.string(l.protocol);
    }
    w.i32(static_cast<int32_t>(c.stations.size()));
    for (const auto& s : c.stations) {
        w.i32(s.port);
        w.i32(s.address);
        w.string(s.role);
        w.string(s.deviceCode);
        w.boolean(s.deviceCodeGiven);
        w.string(s.listenHost);
        w.i32(s.listenPort);
        w.boolean(s.signOnAtIpl);
        w.string(s.printerOutput);
        w.string(s.printerOutputPath);
        w.string(s.printerPaper);
    }
}

EmulatorConfig MachineSnapshot::readConfig(Reader& r)
{
    EmulatorConfig c;
    c.model = r.string();
    const int32_t origin = r.i32();
    if (origin < static_cast<int32_t>(configuration::ModelOrigin::Explicit) ||
        origin > static_cast<int32_t>(configuration::ModelOrigin::Default))
        invalid(fmt::format("unknown model origin {}", origin));
    c.modelOrigin = static_cast<configuration::ModelOrigin>(origin);
    c.modelEvidence = r.string();
    c.cspType = r.string();
    c.mainStorageKb = r.i32();
    c.taskWorkAreaSectors = r.i32();
    c.hostModel = r.string();
    c.hostProcessorFeature = r.i32();
    c.hostProcessorModel = r.string();
    c.iplType = r.string();
    c.iplSourceName = r.string();
    c.iplOption = boundedInt(r.i32(), 0, 0xFFFF, "IPL option");
    if (!EmulatorConfig::parseCspAttachments(r.string(), c.cspAttachments)) invalid("unknown CSP attachments setting");
    c.listenerAutoSignOn = r.boolean();
    c.consoleSignOnUseRouter = r.boolean();
    c.consoleSignOnStatement = r.boolean();
    c.consoleSignOnRequest = r.boolean();
    c.consoleSignOnRouterKey = r.i32();
    c.wsInteractive = r.boolean();
    c.stationMultiplex = r.boolean();
    c.multiplexHost = r.string();
    c.multiplexPort = boundedInt(r.i32(), 0, 65535, "multiplex port");
    c.volumeReadOnly = r.boolean();
    c.volumeOverlay = r.boolean();
    c.disketteReadOnly = r.boolean();
    if (r.boolean()) {
        c.tape = std::make_unique<TapeConfig>();
        c.tape->readOnly = r.boolean();
    }
    int lines = boundedInt(r.i32(), 0, configuration::CommLineConfig::kLastLine, "communications line count");
    c.commLines.clear();
    for (int i = 0; i < lines; i++) {
        configuration::CommLineConfig l;
        l.line = boundedInt(r.i32(), configuration::CommLineConfig::kFirstLine,
                            configuration::CommLineConfig::kLastLine, "communications line number");
        l.protocol = r.string();
        if (!configuration::CommLineConfig::isProtocol(l.protocol)) invalid("unknown communications line protocol");
        if (c.findCommLine(l.line) != nullptr) invalid("communications line defined twice");
        c.setCommLine(l);
    }
    int count = boundedInt(r.i32(), 0, 1024, "station count");
    for (int i = 0; i < count; i++) {
        StationConfig s;
        s.port = r.i32();
        s.address = r.i32();
        s.role = r.string();
        s.deviceCode = r.string();
        s.deviceCodeGiven = r.boolean();
        s.listenHost = r.string();
        s.listenPort = r.i32();
        s.signOnAtIpl = r.boolean();
        s.printerOutput = r.string();
        s.printerOutputPath = r.string();
        s.printerPaper = r.string();
        c.stations.push_back(s);
    }
    return c;
}

// A display's retained state: its 24x80 cells, format table, operator
// error line, buffer address, cursor and Insert Cursor address.
void MachineSnapshot::writeDisplay(Writer& w, const host::ConsoleDisplay::RetainedState& d)
{
    w.bytes(d.screen);
    w.i32(static_cast<int32_t>(d.fields.size()));
    for (const host::ConsoleField& f : d.fields) {
        w.i32(f.row);
        w.i32(f.col);
        w.i32(f.length);
        w.i32(f.ffw);
        w.i32(f.resequenceNext);
        w.u8(f.attribute);
        w.boolean(f.mdt);
        w.boolean(f.hasPending);
        w.string(f.pending);
    }
    w.bytes(d.operatorError);
    w.i32(d.row);
    w.i32(d.col);
    w.i32(d.cursorRow);
    w.i32(d.cursorCol);
    w.i32(d.firstInputField);
    w.boolean(d.icSet);
    w.i32(d.icRow);
    w.i32(d.icCol);
    w.boolean(d.textMode);
    w.bytes(d.textFormat);
    w.i32(d.textHomeRow);
    w.i32(d.textHomeCol);
    w.i32(static_cast<int32_t>(d.textLines.size()));
    for (const host::ConsoleTextLine& l : d.textLines) {
        w.boolean(l.defined);
        w.u8(l.f1);
        w.u8(l.f2);
        w.u8(l.f3);
        w.u16(l.page);
        w.i32(static_cast<int32_t>(l.lineId));
        w.u8(l.leftMarginOffset);
        w.u8(l.indentOffset);
        w.u8(l.scaleLineId);
    }
    w.u8(d.textBlock.operation);
    w.i32(d.textBlock.row);
    w.i32(d.textBlock.col);
    for (const uint8_t b : d.textBlock.displaced) w.u8(b);
    w.boolean(d.textBlock.held);
    w.boolean(d.wideScreen);
}

host::ConsoleDisplay::RetainedState MachineSnapshot::readDisplay(Reader& r)
{
    using host::ConsoleDisplay;
    constexpr int kCells = ConsoleDisplay::kRows * ConsoleDisplay::kCols;
    ConsoleDisplay::RetainedState d;
    if (!r.bytes(d.screen, kCells, "display screen") || static_cast<int>(d.screen.size()) != kCells)
        invalid("display screen is not 24x80");
    int fields = boundedInt(r.i32(), 0, kCells, "display field count");
    for (int i = 0; i < fields; i++) {
        host::ConsoleField f;
        f.row = boundedInt(r.i32(), 1, ConsoleDisplay::kRows, "display field row");
        f.col = boundedInt(r.i32(), 1, ConsoleDisplay::kCols, "display field column");
        f.length = boundedInt(r.i32(), 0, kCells, "display field length");
        f.ffw = boundedInt(r.i32(), -1, 0xFFFF, "display field FFW");
        f.resequenceNext = boundedInt(r.i32(), -1, 0xFFFF, "display field resequence");
        f.attribute = r.u8();
        f.mdt = r.boolean();
        f.hasPending = r.boolean();
        f.pending = r.string();
        d.fields.push_back(std::move(f));
    }
    if (!r.bytes(d.operatorError, kCells, "display error line")) invalid("display error line is absent");
    d.row = boundedInt(r.i32(), 1, ConsoleDisplay::kRows, "display row");
    d.col = boundedInt(r.i32(), 1, ConsoleDisplay::kCols, "display column");
    d.cursorRow = boundedInt(r.i32(), 1, ConsoleDisplay::kRows, "display cursor row");
    d.cursorCol = boundedInt(r.i32(), 1, ConsoleDisplay::kCols, "display cursor column");
    d.firstInputField = boundedInt(r.i32(), 0, 0xFF, "display first input field");
    d.icSet = r.boolean();
    d.icRow = boundedInt(r.i32(), 1, ConsoleDisplay::kRows, "display IC row");
    d.icCol = boundedInt(r.i32(), 1, ConsoleDisplay::kCols, "display IC column");
    d.textMode = r.boolean();
    if (!r.bytes(d.textFormat, 0xFFFF, "display text format")) invalid("display text format is absent");
    d.textHomeRow = boundedInt(r.i32(), 1, ConsoleDisplay::kRows, "display text home row");
    d.textHomeCol = boundedInt(r.i32(), 1, ConsoleDisplay::kCols, "display text home column");
    int lines = boundedInt(r.i32(), 0, ConsoleDisplay::kRows, "display text line count");
    for (int i = 0; i < lines; i++) {
        host::ConsoleTextLine l;
        l.defined = r.boolean();
        l.f1 = r.u8();
        l.f2 = r.u8();
        l.f3 = r.u8();
        l.page = r.u16();
        l.lineId = static_cast<uint32_t>(boundedInt(r.i32(), 0, 0xFFFFFF, "display text line id"));
        l.leftMarginOffset = r.u8();
        l.indentOffset = r.u8();
        l.scaleLineId = r.u8();
        d.textLines.push_back(l);
    }
    d.textBlock.operation = r.u8();
    d.textBlock.row = boundedInt(r.i32(), 0, ConsoleDisplay::kRows, "display text block row");
    d.textBlock.col = boundedInt(r.i32(), d.textBlock.row == 0 ? 0 : 1, ConsoleDisplay::kCols, "display text block column");
    for (uint8_t& b : d.textBlock.displaced) b = r.u8();
    d.textBlock.held = r.boolean();
    d.wideScreen = r.boolean();
    return d;
}

void MachineSnapshot::writeRuntime(Writer& w, machine::Machine& m)
{
    auto& st = m.state;
    std::vector<uint8_t> main(st.raw(), st.raw() + st.backingBytes());
    w.bytes(main);
    w.i32(128);
    for (uint16_t v : st.atr) w.u16(v);
    w.i64(st.cycles);
    w.i32(st.m36Src());
    const auto& q = st.msp;
    w.u16(q.iar);
    w.u16(q.arr);
    w.u16(q.xr1);
    w.u16(q.xr2);
    for (uint16_t v : q.wr) w.u16(v);
    w.u8(q.psr());
    w.u8(q.pactDir);
    w.u8(q.pactXr1);
    w.u8(q.pactXr2);
    w.u8(q.pactIar);
    w.u8(q.pactReg);
    w.u8(q.pactAtr);
    w.u8(q.pactCsp);
    w.u8(q.pmr());
    w.u8(q.cmr);
    w.boolean(m.msp().stopped());
    w.string(m.msp().stopReason());
    w.i64(m.msp().instructionsExecuted());
    w.boolean(m.msp().atPreemptionPoint());
    w.i64(m.scheduler.now());
    machine::GuestClock::Checkpoint clock = st.clock.capture();
    w.i64(clock.machineNanoseconds);
    w.i64(clock.epochNanoseconds);
    auto& csp = m.nativeControlStorage();
    w.i32(csp.currentTaskBlock());
    w.i32(csp.currentRequestBlock());
    As36ControlStorageProcessor::CheckpointState s;
    std::string failure;
    if (!csp.captureCheckpoint(s, failure)) throw std::runtime_error(failure);
    w.ints(s.pendingDeviceAcePairs);
    w.ints(s.pendingAsyncChildren);
    w.ints(s.nativeTransferContinuations);
    w.boolean(s.redispatch);
    w.i32(s.phase2SvatJobTask);
    w.boolean(s.phase2SvatDispatched);
    w.i32(s.taskIdCounter);
    w.i32(s.requestBlockBeforeAttach);
    w.boolean(s.systemMeasurementEnabled);
    w.i32(s.transferredTub);
    w.i32(s.pendingTransferredTub);
    w.boolean(s.transferredAutoSignOn);
    w.boolean(s.pendingTransferAutoSignOn);
    w.boolean(s.lastTransferPostedGuestWork);
    w.i32(s.wsDeviceStatusPending);
    w.i32(s.wsDeviceStatusDelivered);
    w.ints(s.wsPresentPairs);
    w.ints(s.deferredWsInput);
    w.u64(s.actionStatusLow);
    w.u64(s.actionStatusHigh);
    w.ints(s.actionCoverage);
    w.i32(s.sessionContentPopulated);
    w.i32(s.clssMapGateSet);
    w.i32(s.wddqWriteForced);
    w.i32(s.expAutoMapped);
    w.i32(s.expGrounded);
    w.ints(s.directAreaWords);
    w.ints(s.taskWorkAreaFree);
    w.ints(s.workSpaces);
    w.ints(s.heap);
    w.ints(s.atrFiles);
    w.i32(s.moduleStorageNext);
    w.ints(s.moduleStoragePairs);
    w.ints(s.workSpaceStoragePairs);
    w.ints(s.workSpaceStoragePages);
    w.ints(s.moduleStorageSizePairs);
    w.ints(s.moduleStorageFree);
    w.ints(s.loadedMemberData);
    w.strings(s.loadedMemberNames);
    w.i32(s.aces.next);
    w.ints(s.aces.free);
    w.ints(s.aces.allocated);
    w.ints(s.aces.realEcmRecords);
    w.i32(s.currentTransientProgramBlock);
    w.ints(s.displacedTransientImages);
    w.i32(s.liveOwnerState);
    w.i32(s.liveOwnerRequestBlock);
    w.boolean(s.hostDispatchPending);
    w.ints(s.nativeTrace);

    devices::DeviceSet::PendingCheckpoint d = m.devices().capturePendingCheckpoint();
    w.ints(d.inputReadPairs);
    w.ints(d.inputStagingPairs);
    w.ints(d.inputResponseStatus);
    w.ints(d.pendingC1Pairs);
    w.ints(d.pendingPutWithInviteTriples);
    w.ints(d.controllerInvites);
    w.ints(d.printerOutputs);
    w.ints(d.pendingActivationUnits);
    w.ints(d.activatedUnits);
    w.ints(d.nativeActiveUnits);
    w.ints(d.configuredUnits);
    w.ints(d.internalRendererUnits);
    w.ints(d.transferRendererUnits);
    w.ints(d.commLines);
    w.bytes(d.diskCompression);

    bool tape = m.media().tape.medium() != nullptr;
    w.boolean(tape);
    if (tape) {
        storage::TapePosition p = m.media().tape.medium()->readPosition();
        w.i32(p.fileNumber);
        w.i32(p.blockNumber);
        w.boolean(p.atTapeMark);
        w.boolean(p.beginningOfTape);
        w.boolean(p.endOfData);
    }
    // The definition does not name every address of a TWX1 bus; the ones it
    // does not have nothing to restore into.
    w.i32(static_cast<int32_t>(std::count_if(m.stations().begin(), m.stations().end(),
                                             [](const auto& ws) { return ws->declared(); })));
    for (auto& ws : m.stations()) {
        if (!ws->declared()) continue;
        w.string(ws->id());
        w.i32(ws->tubAddress);
        w.i32(static_cast<int32_t>(ws->outputMode()));
        w.i32(static_cast<int32_t>(ws->inviteReadMode()));
        w.boolean(ws->inviteOutstanding());
        w.u8(ws->savedReadMode());
        w.i64(ws->outputDataStreams());
        w.i64(ws->outputDataBytes());
        w.i64(ws->inputRecords());
        w.bytes(ws->lastOutputDataStream(), ws->hasLastOutputDataStream());
        writeDisplay(w, ws->deviceDisplay().captureState());
        const bool console = ws->backend().isConsoleAttachment();
        w.boolean(console);
        if (console) {
            const host::WorkstationBackend::ConsoleCheckpoint state = ws->backend().captureConsoleCheckpoint();
            writeDisplay(w, state.display);
            w.bytes(state.readCommand);
        }
    }
    writePrinters(w, m);
}

// What the printers were printing: in the native record, and a section of
// its own beside the microcode CSP's.
void MachineSnapshot::writePrinters(Writer& w, machine::Machine& m)
{
    w.i32(static_cast<int32_t>(m.printers().size()));
    for (auto& p : m.printers()) {
        w.string(p->id());
        w.i32(p->pubAddress);
        w.i64(p->outputDataStreams());
        w.i64(p->outputDataBytes());
        w.bytes(p->lastOutputDataStream(), p->hasLastOutputDataStream());
        const host::PrinterBackend::HostState host = p->backend().captureHostState();
        w.strings(host.console.cells);
        w.i32(host.console.column);
        w.i32(host.console.line);
        w.boolean(host.console.ideographic);
        w.bytes(host.console.pending);
        w.bytes(host.job);
    }
}

MachineSnapshot::RuntimeState MachineSnapshot::readRuntime(Reader& r)
{
    RuntimeState s;
    if (!r.bytes(s.main, 16 * 1024 * 1024, "main storage")) invalid("main storage is out of range");
    int atrs = boundedInt(r.i32(), 128, 128, "ATR count");
    s.atr.resize(static_cast<std::size_t>(atrs));
    for (int i = 0; i < atrs; i++) s.atr[static_cast<std::size_t>(i)] = r.u16();
    s.cycles = r.i64();
    s.m36Src = r.i32();
    s.iar = r.u16();
    s.arr = r.u16();
    s.xr1 = r.u16();
    s.xr2 = r.u16();
    for (int i = 0; i < 8; i++) s.wr[i] = r.u16();
    s.psr = r.u8();
    s.pactDir = r.u8();
    s.pactXr1 = r.u8();
    s.pactXr2 = r.u8();
    s.pactIar = r.u8();
    s.pactReg = r.u8();
    s.pactAtr = r.u8();
    s.pactCsp = r.u8();
    s.pmr = r.u8();
    s.cmr = r.u8();
    s.stopped = r.boolean();
    s.stopReason = r.string();
    s.instructions = r.i64();
    s.atPreemptionPoint = r.boolean();
    s.schedulerNow = r.i64();
    s.clock.machineNanoseconds = r.i64();
    s.clock.epochNanoseconds = r.i64();
    s.currentTaskBlock = r.i32();
    s.currentRequestBlock = r.i32();

    auto& c = s.csp;
    c.pendingDeviceAcePairs = r.ints("pending device ACEs");
    c.pendingAsyncChildren = r.ints("pending asynchronous children");
    c.nativeTransferContinuations = r.ints("native transfer continuations");
    c.redispatch = r.boolean();
    c.phase2SvatJobTask = r.i32();
    c.phase2SvatDispatched = r.boolean();
    c.taskIdCounter = r.i32();
    c.requestBlockBeforeAttach = r.i32();
    c.systemMeasurementEnabled = r.boolean();
    c.transferredTub = r.i32();
    c.pendingTransferredTub = r.i32();
    c.transferredAutoSignOn = r.boolean();
    c.pendingTransferAutoSignOn = r.boolean();
    c.lastTransferPostedGuestWork = r.boolean();
    c.wsDeviceStatusPending = r.i32();
    c.wsDeviceStatusDelivered = r.i32();
    c.wsPresentPairs = r.ints("workstation-present map");
    c.deferredWsInput = r.ints("deferred workstation input");
    c.actionStatusLow = r.u64();
    c.actionStatusHigh = r.u64();
    c.actionCoverage = r.ints("SVC 0B action coverage");
    c.sessionContentPopulated = r.i32();
    c.clssMapGateSet = r.i32();
    c.wddqWriteForced = r.i32();
    c.expAutoMapped = r.i32();
    c.expGrounded = r.i32();
    c.directAreaWords = r.ints("direct area");
    c.taskWorkAreaFree = r.ints("task work area");
    c.workSpaces = r.ints("work spaces");
    c.heap = r.ints("system queue heap");
    c.atrFiles = r.ints("ATR file pool");
    c.moduleStorageNext = r.i32();
    c.moduleStoragePairs = r.ints("module storage map");
    c.workSpaceStoragePairs = r.ints("workspace storage map");
    c.workSpaceStoragePages = r.ints("workspace page storage map");
    c.moduleStorageSizePairs = r.ints("module storage sizes");
    c.moduleStorageFree = r.ints("module storage free list");
    c.loadedMemberData = r.ints("loaded member data");
    c.loadedMemberNames = r.strings("loaded member names");
    c.aces.next = r.i32();
    c.aces.free = r.ints("free ACEs");
    c.aces.allocated = r.ints("allocated ACEs");
    c.aces.realEcmRecords = r.ints("ACE/ECM provenance");
    c.currentTransientProgramBlock = r.i32();
    c.displacedTransientImages = r.ints("displaced system-transient images");
    c.liveOwnerState = boundedInt(r.i32(), 0, 2, "register owner state");
    c.liveOwnerRequestBlock = r.i32();
    c.hostDispatchPending = r.boolean();
    c.nativeTrace = r.ints("native trace state");

    auto& d = s.devices;
    d.inputReadPairs = r.ints("pending input reads");
    d.inputStagingPairs = r.ints("workstation input staging pages");
    d.inputResponseStatus = r.ints("workstation response status");
    d.pendingC1Pairs = r.ints("pending workstation C1 responses");
    d.pendingPutWithInviteTriples = r.ints("pending workstation PUT-with-invites");
    d.controllerInvites = r.ints("controller invites");
    d.printerOutputs = r.ints("retained printer outputs");
    d.pendingActivationUnits = r.ints("pending activation units");
    d.activatedUnits = r.ints("activated units");
    d.nativeActiveUnits = r.ints("native-active workstation units");
    d.configuredUnits = r.ints("configured workstation units");
    d.internalRendererUnits = r.ints("internal renderer units");
    d.transferRendererUnits = r.ints("transfer renderer units");
    d.commLines = r.ints("communications line state");
    if (!r.bytes(d.diskCompression, devices::DisketteCompression::kStateBytes, "SVC 45 compression state"))
        invalid("SVC 45 compression state is absent");

    s.hasTapePosition = r.boolean();
    if (s.hasTapePosition) {
        s.tapePosition.fileNumber = r.i32();
        s.tapePosition.blockNumber = r.i32();
        s.tapePosition.atTapeMark = r.boolean();
        s.tapePosition.beginningOfTape = r.boolean();
        s.tapePosition.endOfData = r.boolean();
    }
    int stations = boundedInt(r.i32(), 0, 1024, "station-state count");
    for (int i = 0; i < stations; i++) {
        StationState x;
        x.id = r.string();
        x.tubAddress = r.i32();
        x.outputMode = r.i32();
        x.inviteReadMode = r.i32();
        x.inviteOutstanding = r.boolean();
        x.activeReadMode = r.u8();
        x.outputStreams = r.i64();
        x.outputBytes = r.i64();
        x.inputRecords = r.i64();
        x.hasLastOutput = r.bytes(x.lastOutput, 16 * 1024 * 1024, "last station output");
        x.deviceDisplay = readDisplay(r);
        x.hasConsole = r.boolean();
        if (x.hasConsole) {
            x.console.display = readDisplay(r);
            if (!r.bytes(x.console.readCommand, 1024, "console read command")) invalid("console read command is absent");
        }
        s.stations.push_back(std::move(x));
    }
    readPrinters(r, s);
    return s;
}

void MachineSnapshot::readPrinters(Reader& r, RuntimeState& s)
{
    int printers = boundedInt(r.i32(), 0, 1024, "printer-state count");
    for (int i = 0; i < printers; i++) {
        PrinterState x;
        x.id = r.string();
        x.pubAddress = r.i32();
        x.outputStreams = r.i64();
        x.outputBytes = r.i64();
        x.hasLastOutput = r.bytes(x.lastOutput, 16 * 1024 * 1024, "last printer output");
        x.carriageCells = r.strings("printer carriage cells");
        x.carriageColumn = boundedInt(r.i32(), 0, 1024 * 1024, "printer carriage column");
        x.carriageLine = boundedInt(r.i32(), 0, 1024 * 1024, "printer carriage line");
        x.carriageIdeographic = r.boolean();
        if (!r.bytes(x.carriagePending, 1024, "printer carriage pending control"))
            invalid("printer carriage pending control is absent");
        if (!r.bytes(x.job, 256 * 1024 * 1024, "printer job")) invalid("printer job is absent");
        s.printers.push_back(std::move(x));
    }
}

}  // namespace sim36::monitor
