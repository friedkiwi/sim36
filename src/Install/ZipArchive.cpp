#include "Install/ZipArchive.h"

#include <cstdio>
#include <filesystem>
#include <memory>

#include <fmt/format.h>
#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

namespace sim36::install {

ZipArchive::ZipArchive(const std::string& path) : path_(path)
{
    handle_ = mz_zip_reader_create();
    if (handle_ == nullptr) throw ZipError("cannot create a ZIP reader");
    if (mz_zip_reader_open_file(handle_, path.c_str()) != MZ_OK) {
        mz_zip_reader_delete(&handle_);
        throw ZipError(path + " is not a readable ZIP archive");
    }
}

ZipArchive::~ZipArchive()
{
    if (handle_ != nullptr) {
        mz_zip_reader_close(handle_);
        mz_zip_reader_delete(&handle_);
    }
}

std::vector<std::string> ZipArchive::entries()
{
    std::vector<std::string> names;
    for (int32_t rc = mz_zip_reader_goto_first_entry(handle_); rc == MZ_OK; rc = mz_zip_reader_goto_next_entry(handle_)) {
        mz_zip_file* info = nullptr;
        if (mz_zip_reader_entry_get_info(handle_, &info) != MZ_OK || info == nullptr) continue;
        if (mz_zip_reader_entry_is_dir(handle_) == MZ_OK) continue;
        names.emplace_back(info->filename != nullptr ? info->filename : "");
    }
    return names;
}

std::vector<uint8_t> ZipArchive::read(const std::string& name)
{
    if (mz_zip_reader_locate_entry(handle_, name.c_str(), 0) != MZ_OK)
        throw ZipError(fmt::format("{} has no entry {}", path_, name));
    mz_zip_file* info = nullptr;
    if (mz_zip_reader_entry_get_info(handle_, &info) != MZ_OK || info == nullptr)
        throw ZipError(fmt::format("{}: cannot read the header of {}", path_, name));
    if (info->uncompressed_size < 0 || info->uncompressed_size > kMaxEntryBytes)
        throw ZipError(fmt::format("{}: entry {} is {} bytes, more than the {} allowed", path_, name,
                                   info->uncompressed_size, kMaxEntryBytes));
    const int32_t length = mz_zip_reader_entry_save_buffer_length(handle_);
    if (length < 0) throw ZipError(fmt::format("{}: cannot size entry {}", path_, name));
    std::vector<uint8_t> bytes(static_cast<std::size_t>(length));
    if (length > 0 && mz_zip_reader_entry_save_buffer(handle_, bytes.data(), length) != MZ_OK)
        throw ZipError(fmt::format("{}: entry {} does not inflate (damaged archive)", path_, name));
    return bytes;
}

std::string ZipArchive::safeRelativePath(const std::string& name)
{
    auto refuse = [&name](const char* why) -> ZipError {
        return ZipError(fmt::format("unsafe archive entry name '{}': {}", name, why));
    };
    if (name.empty()) throw refuse("it is empty");
    if (name.front() == '/') throw refuse("it is an absolute path");
    for (char ch : name) {
        const auto u = static_cast<unsigned char>(ch);
        if (ch == '\\') throw refuse("it contains a backslash");
        if (ch == ':') throw refuse("it contains a drive letter or stream name (':')");
        if (u < 0x20 || u == 0x7F) throw refuse("it contains a control character");
    }
    std::size_t start = 0;
    while (start <= name.size()) {
        const std::size_t slash = name.find('/', start);
        const std::string part = name.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty()) throw refuse("it has an empty path component");
        if (part == "." || part == "..") throw refuse("it has a '.' or '..' component");
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return name;
}

std::string ZipArchive::extract(const std::string& name, const std::string& folder)
{
    const std::filesystem::path target = std::filesystem::u8path(folder) / std::filesystem::u8path(safeRelativePath(name));
    const std::vector<uint8_t> bytes = read(name);
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) throw ZipError(fmt::format("cannot create {}: {}", target.parent_path().u8string(), ec.message()));
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(target.u8string().c_str(), "wb"), &std::fclose);
    if (!f || (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), f.get()) != bytes.size()))
        throw ZipError("cannot write " + target.u8string());
    if (std::fclose(f.release()) != 0) throw ZipError("cannot write " + target.u8string());
    return target.u8string();
}

}  // namespace sim36::install
