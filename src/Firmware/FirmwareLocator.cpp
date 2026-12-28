#include "Firmware/FirmwareLocator.h"

#include <filesystem>
#include <fstream>
#include <utility>

#include <fmt/format.h>

#include "Host/HostFile.h"
#include "Install/Sha256.h"

namespace sim36::firmware {

namespace {
// The name the commands take; an entry built without one goes by its model.
std::string itemName(const RosImage& image) { return image.item.empty() ? image.model : image.item; }
}  // namespace

namespace fs = std::filesystem;

namespace {

std::string shaOf(const std::vector<uint8_t>& bytes)
{
    install::Sha256 h;
    h.update(bytes.data(), bytes.size());
    return h.finishHex();
}

void quiet(const std::string&) {}

}  // namespace

const char* rosSourceName(RosSource s)
{
    switch (s) {
    case RosSource::Configured: return "configured";
    case RosSource::Folder: return "current folder";
    case RosSource::Missing: break;
    }
    return "missing";
}

std::string RosLookup::describe() const
{
    if (!problem.empty()) return problem;
    if (source == RosSource::Missing) return fmt::format("missing (would be {})", path);
    const std::string hash = hashMatches()
                                 ? "SHA-256 matches the bitsavers copy"
                                 : fmt::format("SHA-256 {} differs from the bitsavers copy's {}; used as supplied",
                                               sha256, image != nullptr ? image->fileSha256 : std::string());
    return fmt::format("{} ({}, {} bytes, {})", path, rosSourceName(source), bytes, hash);
}

FirmwareLocator::FirmwareLocator(std::string folder) : folder_(std::move(folder)) {}

RosLookup FirmwareLocator::locate(const RosImage& image, const std::string& configuredPath) const
{
    RosLookup r;
    r.image = &image;
    const bool configured = !configuredPath.empty();
    const fs::path path = configured ? fs::u8path(configuredPath) : fs::u8path(folder_) / fs::u8path(image.fileName);
    r.path = path.u8string();
    std::error_code ec;
    const bool exists = fs::is_regular_file(path, ec);
    if (!exists) {
        if (configured)
            r.problem = fmt::format("the {} configured at {} is not there (it should be {}, {} bytes); fix the "
                                    "path, or 'set firmware {} default' to look in the current folder",
                                    firmwareNoun(image), r.path, image.fileName, image.fileBytes, itemName(image));
        r.source = configured ? RosSource::Configured : RosSource::Missing;
        return r;
    }
    r.source = configured ? RosSource::Configured : RosSource::Folder;
    r.bytes = static_cast<long long>(fs::file_size(path, ec));
    if (ec) {
        r.problem = fmt::format("cannot read {}: {}", r.path, ec.message());
        return r;
    }
    if (r.bytes != image.fileBytes) {
        r.problem = fmt::format("{} holds {} bytes; the {} file {} is {} bytes, so it is not used", r.path,
                                r.bytes, firmwareNoun(image), image.fileName, image.fileBytes);
        return r;
    }
    try {
        r.sha256 = install::Sha256::fileHex(r.path);
    } catch (const std::exception& e) {
        r.problem = e.what();
    }
    return r;
}

RosLoad FirmwareLocator::load(const RosLookup& lookup)
{
    if (lookup.image == nullptr) throw FirmwareError("no ROS entry");
    if (!lookup.found())
        throw FirmwareError(lookup.problem.empty() ? "the " + firmwareNoun(*lookup.image) + " is missing"
                                                   : lookup.problem);
    const RosImage& image = *lookup.image;
    std::ifstream in(fs::u8path(lookup.path), std::ios::binary);
    std::vector<uint8_t> bytes(image.rosBytes);
    in.seekg(static_cast<std::streamoff>(image.rosOffset));
    if (!in || !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw FirmwareError("cannot read the ROS bytes of " + lookup.path);
    RosLoad out;
    out.loadAddress = image.loadAddress;
    out.lookup = lookup;
    out.words.reserve(image.rosWords());
    for (std::size_t i = 0; i + 1 < bytes.size(); i += 2)
        out.words.push_back(static_cast<uint16_t>(bytes[i] << 8 | bytes[i + 1]));
    return out;
}

std::string FirmwareLocator::missingMessage(const RosImage& image) const
{
    const std::string where = (fs::u8path(folder_) / fs::u8path(image.fileName)).u8string();
    std::string from = image.zipMember.empty()
                           ? image.download.url
                           : fmt::format("{} (the file {} on the diskette {} inside it)", image.download.url,
                                         image.disketteFile, image.zipMember);
    return fmt::format("the {} needs its {}, {} ({} bytes, {}), and it is not there. Put the file at {} (or "
                       "configure its path: set firmware {} <path>). SIM/36 ships no IBM code; bitsavers has it at "
                       "{}. 'firmware fetch {}' downloads it there; 'firmware extract {} <file>' takes it from a copy "
                       "you hold",
                       image.model, image.role == FirmwareRole::CspRos ? "IPL ROS" : "panel program", image.fileName,
                       image.fileBytes, image.description, where, itemName(image), from, itemName(image), itemName(image));
}

std::string FirmwareLocator::place(const RosImage& image, const std::vector<uint8_t>& intact,
                                   const std::string& source, const Progress& progress) const
{
    const Progress& say = progress ? progress : Progress(quiet);
    if (static_cast<long long>(intact.size()) != image.fileBytes)
        throw FirmwareError(fmt::format("{}: {} holds {} bytes, expected {}", source, image.fileName, intact.size(),
                                        image.fileBytes));
    const std::string sha = shaOf(intact);
    if (sha != image.fileSha256)
        throw FirmwareError(fmt::format("{}: {} has SHA-256 {}, expected {}; nothing was written", source,
                                        image.fileName, sha, image.fileSha256));
    const fs::path target = fs::u8path(folder_) / fs::u8path(image.fileName);
    std::error_code ec;
    if (fs::exists(target, ec)) {
        if (fs::file_size(target, ec) == intact.size() && install::Sha256::fileHex(target.u8string()) == sha) {
            say(fmt::format("{} is already in place", target.u8string()));
            return target.u8string();
        }
        throw FirmwareError(fmt::format("{} exists and is not the bitsavers copy; it is left alone. Move it away "
                                        "first to replace it",
                                        target.u8string()));
    }
    fs::create_directories(fs::u8path(folder_), ec);
    const fs::path temporary = fs::u8path(target.u8string() + "." + host::HostFile::randomHex(8) + ".tmp");
    {
        std::ofstream out(temporary, std::ios::binary);
        out.write(reinterpret_cast<const char*>(intact.data()), static_cast<std::streamsize>(intact.size()));
        out.close();
        if (!out) {
            fs::remove(temporary, ec);
            throw FirmwareError("cannot write " + temporary.u8string());
        }
    }
    host::HostFile::replace(temporary, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw FirmwareError("cannot rename " + temporary.u8string() + ": " + ec.message());
    }
    say(fmt::format("{} written from {} (SHA-256 {})", target.u8string(), source, sha));
    return target.u8string();
}

std::string FirmwareLocator::fetch(const RosImage& image, install::MediaCache& cache, const Progress& progress) const
{
    std::string download;
    try {
        download = cache.file(image.download);
    } catch (const install::MediaError& e) {
        throw FirmwareError(e.what());
    }
    const std::string source =
        image.zipMember.empty() ? download : download + ":" + image.zipMember + ":" + image.disketteFile;
    return place(image, extractIntact(image, download), source, progress);
}

std::string FirmwareLocator::installFrom(const RosImage& image, const std::string& source,
                                         const Progress& progress) const
{
    return place(image, extractFromLocal(image, source), source, progress);
}

RosLoad FirmwareLocator::require(const RosImage& image, const std::string& configuredPath, const Ask& ask,
                                 install::MediaCache& cache, const Progress& progress) const
{
    RosLookup found = locate(image, configuredPath);
    if (!found.found() && !found.problem.empty()) throw FirmwareError(found.problem);
    if (found.source == RosSource::Missing) {
        const std::string question =
            fmt::format("The {} {} is not in {}. Download {} ({} bytes) from bitsavers and put {} there?",
                        firmwareNoun(image), image.fileName, folder_, image.download.url, image.download.bytes,
                        image.fileName);
        if (!ask || !ask(question)) throw FirmwareError(missingMessage(image));
        fetch(image, cache, progress);
        found = locate(image, configuredPath);
    }
    return load(found);
}

}  // namespace sim36::firmware
