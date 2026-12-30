#include "Install/MediaCache.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "Host/HostFile.h"
#include "Install/ImageDisk.h"
#include "Install/Sha256.h"
#include "Install/ZipArchive.h"

namespace sim36::install {

namespace fs = std::filesystem;

namespace {

long long sizeOf(const fs::path& p)
{
    std::error_code ec;
    const auto n = fs::file_size(p, ec);
    return ec ? -1 : static_cast<long long>(n);
}

std::vector<uint8_t> readAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in) throw MediaError("cannot read " + p.u8string());
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeReplacing(const fs::path& target, const std::vector<uint8_t>& bytes)
{
    const fs::path temporary = fs::u8path(target.u8string() + "." + host::HostFile::randomHex(8) + ".tmp");
    {
        host::UniqueFile f(std::fopen(temporary.u8string().c_str(), "wb"));
        if (!f || (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), f.get()) != bytes.size()) ||
            std::fclose(f.release()) != 0) {
            std::error_code ignored;
            fs::remove(temporary, ignored);
            throw MediaError("cannot write " + temporary.u8string());
        }
    }
    std::error_code ec;
    host::HostFile::replace(temporary, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw MediaError("cannot rename " + temporary.u8string() + ": " + ec.message());
    }
}

}  // namespace

MediaCache::MediaCache(std::string folder, Fetcher fetcher, Progress progress, const host::CancellationToken* cancel)
    : folder_(std::move(folder)), fetcher_(std::move(fetcher)), progress_(std::move(progress)), cancel_(cancel)
{
}

bool MediaCache::holds(const std::string& folder, const MediaFile& f)
{
    return sizeOf(fs::u8path(folder) / "downloads" / fs::u8path(f.name)) == f.bytes;
}

std::string MediaCache::file(const MediaFile& f, const std::string& label)
{
    if (cancel_ != nullptr) cancel_->check();
    const fs::path downloads = fs::u8path(folder_) / "downloads";
    std::error_code ec;
    fs::create_directories(downloads, ec);
    if (ec) throw MediaError("cannot create the cache folder " + downloads.u8string() + ": " + ec.message());
    const fs::path target = downloads / fs::u8path(f.name);
    const fs::path part = fs::u8path(target.u8string() + ".part");

    if (fs::exists(target, ec)) {
        if (sizeOf(target) == f.bytes && Sha256::fileHex(target.u8string()) == f.sha256) return target.u8string();
        progress_(fmt::format("{} in the cache does not match its SHA-256 pin; fetching it again", f.name));
        fs::remove(target, ec);
    }
    if (!fetcher_)
        throw MediaError(fmt::format("{} is not in the cache {} and downloads are off; put a copy of {} there",
                                     f.name, downloads.u8string(), f.url),
                         f.name + " is not in the cache and downloads are off");
    // A partial file longer than the whole cannot be continued.
    if (sizeOf(part) > f.bytes) fs::remove(part, ec);
    const long long have = std::max(0LL, sizeOf(part));
    progress_(have > 0 ? fmt::format("continuing {} at {} of {} bytes from {}", f.name, have, f.bytes, f.url)
                       : fmt::format("downloading {} ({} bytes) from {}", f.name, f.bytes, f.url));
    host::runTask(host::TaskKind::Download, label.empty() ? f.name : label, [&] {
        host::TaskProgress progress;
        progress.done = have;
        progress.total = f.bytes;
        host::OperatorIo::current().taskAdvanced(progress);
        fetcher_(f.url, part.u8string());
        const long long got = sizeOf(part);
        if (got != f.bytes) {
            if (got > f.bytes) fs::remove(part, ec);
            const bool partial = got < f.bytes;
            throw MediaError(fmt::format("{}: received {} bytes, expected {}; {}", f.url, got, f.bytes,
                                         partial ? "run autoinstall again to continue the download"
                                                 : "the file on the server has changed"),
                             partial ? "the download is incomplete; try again to continue it"
                                     : "the file on the server has changed");
        }
        const std::string sha = Sha256::fileHex(part.u8string());
        if (sha != f.sha256) {
            fs::remove(part, ec);
            throw MediaError(fmt::format("{}: SHA-256 mismatch: got {}, expected {}; the download was discarded",
                                         f.url, sha, f.sha256),
                             "the downloaded file is damaged and was discarded; try again");
        }
        host::HostFile::replace(part, target, ec);
        if (ec) throw MediaError("cannot rename " + part.u8string() + ": " + ec.message());
        progress.done = f.bytes;
        host::OperatorIo::current().taskAdvanced(progress);
    });
    progress_(fmt::format("{} verified (SHA-256 {})", f.name, f.sha256));
    return target.u8string();
}

std::map<std::string, std::string> MediaCache::prepare(const ReleaseDefinition& d) { return convert(d, download(d)); }

std::map<std::string, std::string> MediaCache::download(const ReleaseDefinition& d)
{
    std::map<std::string, std::string> paths;
    for (const MediaFile& f : d.files) paths[f.name] = file(f);
    return paths;
}

std::map<std::string, std::string> MediaCache::convert(const ReleaseDefinition& d,
                                                       const std::map<std::string, std::string>& paths)
{
    const fs::path media = fs::u8path(folder_) / "media" / fs::u8path(d.id);
    std::error_code ec;
    fs::create_directories(media, ec);
    if (ec) throw MediaError("cannot create " + media.u8string() + ": " + ec.message());

    std::map<std::string, std::string> volumes;
    std::map<std::string, std::unique_ptr<ZipArchive>> archives;
    for (const VolumeSource& v : d.volumes) {
        if (cancel_ != nullptr) cancel_->check();
        const MediaFile* f = d.file(v.file);
        if (f == nullptr) throw MediaError(d.id + ": volume " + v.key + " names an unknown file " + v.file);
        std::vector<uint8_t> capture;
        try {
            if (v.member.empty()) {
                capture = readAll(fs::u8path(paths.at(f->name)));
            } else {
                auto& archive = archives[f->name];
                if (!archive) archive = std::make_unique<ZipArchive>(paths.at(f->name));
                capture = archive->read(ZipArchive::safeRelativePath(v.member));
            }
        } catch (const ZipError& e) {
            throw MediaError(e.what());
        }
        const std::string source = v.member.empty() ? f->name : f->name + ":" + v.member;
        FlatDiskette flat;
        try {
            flat = ImageDisk::toFlat(capture, !v.allowBadReason.empty());
        } catch (const ImageDiskError& e) {
            throw MediaError(fmt::format("volume {} ({}): {}", v.key, source, e.what()));
        }
        if (!flat.badSectors.empty())
            progress_(fmt::format("volume {}: {} damaged sectors accepted: {}", v.key, flat.badSectors.size(),
                                  v.allowBadReason));
        // A licensed-program key ("5727-WP7/FEAT-6067, 1") is no file name.
        std::string name = v.key;
        for (char& c : name)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') c = '_';
        const fs::path image = media / fs::u8path(name + ".img");
        writeReplacing(image, flat.image);
        volumes[v.key] = image.u8string();
    }
    progress_(fmt::format("{} volumes converted into {}", volumes.size(), media.u8string()));
    return volumes;
}

}  // namespace sim36::install
