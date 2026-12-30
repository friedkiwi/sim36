#include "Host/PrintTray.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "Host/HostClock.h"
#include "Host/PrinterPdf.h"
#include "Host/StationBackend.h"

namespace sim36::host {
namespace {

namespace fs = std::filesystem;
using State = PrintTrayJob::State;

constexpr const char* kDataName = "data.scs";
constexpr const char* kDescriptionName = "job.json";
constexpr const char* kJobPrefix = "job-";
constexpr const char* kPartSuffix = ".part";
constexpr int kFormat = 1;
constexpr std::uintmax_t kMaxDescriptionBytes = 64 * 1024;
constexpr std::uintmax_t kMaxDataBytes = 256ULL * 1024 * 1024;
constexpr int kMaxPages = 10'000'000;
constexpr int kTitleColumns = 80;
constexpr std::size_t kMaxTitleBytes = kTitleColumns * 4;

std::atomic<std::uint64_t> changeCount{0};

// Keeps this process's readers and writers of descriptions apart: Windows
// does not replace a file someone has open.
std::mutex& gate()
{
    static std::mutex m;
    return m;
}

// ---- names -------------------------------------------------------------------

std::string jobName(unsigned int sequence) { return fmt::format("{}{:06}", kJobPrefix, sequence); }

// The number in a job folder's name; 0 when the name is not one.
unsigned int sequenceOf(const std::string& name)
{
    const std::string prefix = kJobPrefix;
    if (name.compare(0, prefix.size(), prefix) != 0) return 0;
    const std::string digits = name.substr(prefix.size());
    if (digits.size() < 6 || digits.size() > 9) return 0;
    unsigned int value = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') return 0;
        value = value * 10 + static_cast<unsigned int>(c - '0');
    }
    return jobName(value) == name ? value : 0;
}

bool isType(const fs::path& path, fs::file_type type)
{
    std::error_code ec;
    return fs::symlink_status(path, ec).type() == type;
}

// Links are not followed: neither the job folder nor its data may be one.
bool isJobFolder(const fs::path& path)
{
    return isType(path, fs::file_type::directory) && isType(path / kDataName, fs::file_type::regular);
}

// ---- times -------------------------------------------------------------------

std::string timeText(std::time_t t)
{
    const std::tm tm = HostClock::utc(t);
    return fmt::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                       tm.tm_hour, tm.tm_min, tm.tm_sec);
}

// The reverse of timeText; 0 for anything else.
std::time_t parseTime(const std::string& s)
{
    const std::string shape = "0000-00-00T00:00:00Z";
    if (s.size() != shape.size()) return 0;
    for (std::size_t i = 0; i < s.size(); ++i)
        if (shape[i] == '0' ? (s[i] < '0' || s[i] > '9') : s[i] != shape[i]) return 0;
    auto number = [&](std::size_t at, std::size_t length) {
        long long value = 0;
        for (std::size_t i = at; i < at + length; ++i) value = value * 10 + (s[i] - '0');
        return value;
    };
    // Days since 1970-01-01, counting years from March.
    const long long month = number(5, 2);
    const long long year = number(0, 4) - (month <= 2 ? 1 : 0);
    const long long dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + number(8, 2) - 1;
    const long long days = year * 365 + year / 4 - year / 100 + year / 400 + dayOfYear - 719468;
    const auto t = static_cast<std::time_t>(((days * 24 + number(11, 2)) * 60 + number(14, 2)) * 60 + number(17, 2));
    return t > 0 && timeText(t) == s ? t : 0;   // refuses month 13 and the like
}

// ---- descriptions ------------------------------------------------------------

const char* stateText(State state) { return state == State::Finished ? "finished" : "printing"; }

bool validStation(const std::string& s)
{
    return s.size() == 3 && s[0] >= '0' && s[0] <= '9' && s[1] == '.' && s[2] >= '0' && s[2] <= '9';
}

bool validPaper(const std::string& s)
{
    return s == "green" || s == "blue" || s == "gray" || s == "orange" || s == "white";
}

bool writeDescription(const fs::path& folder, const PrintTrayJob& job, std::string& error)
{
    nlohmann::ordered_json o;
    o["format"] = kFormat;
    o["station"] = job.station;
    o["sequence"] = job.sequence;
    o["state"] = stateText(job.state);
    if (job.started != 0) o["started"] = timeText(job.started);
    if (job.ended != 0) o["ended"] = timeText(job.ended);
    if (!job.title.empty()) o["title"] = job.title;
    if (job.pages > 0) o["pages"] = job.pages;
    o["paper"] = job.paper;
    o["read"] = job.read;

    const fs::path target = folder / kDescriptionName;
    fs::path temporary = target;
    temporary += "." + HostFile::randomHex(8) + kPartSuffix;
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << o.dump(2) << '\n';
    out.close();
    std::error_code ec;
    if (!out) {
        error = fmt::format("cannot write {}", temporary.string());
        fs::remove(temporary, ec);
        return false;
    }
    // Another program may have the old one open for a moment.
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        HostFile::replace(temporary, target, ec);
        if (!ec) return true;
    }
    error = fmt::format("cannot write {}: {}", target.string(), ec.message());
    fs::remove(temporary, ec);
    return false;
}

enum class Description { Good, Damaged, Newer };

// Fill in `job` from its description.  A value that is not what this class
// writes is left out; one that is needed makes the description damaged.
Description readDescription(const fs::path& folder, PrintTrayJob& job)
{
    const fs::path path = folder / kDescriptionName;
    std::error_code ec;
    if (!isType(path, fs::file_type::regular)) return Description::Damaged;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size > kMaxDescriptionBytes) return Description::Damaged;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream in(path, std::ios::binary);
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!in) return Description::Damaged;
    const nlohmann::json o = nlohmann::json::parse(bytes, nullptr, false);
    if (!o.is_object()) return Description::Damaged;

    auto text = [&](const char* key) {
        const auto it = o.find(key);
        return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    auto number = [&](const char* key) -> std::int64_t {
        const auto it = o.find(key);
        return it != o.end() && it->is_number_integer() ? it->get<std::int64_t>() : 0;
    };
    const std::int64_t format = number("format");
    if (format > kFormat) return Description::Newer;
    const std::string state = text("state");
    if (format != kFormat || (state != "printing" && state != "finished")) return Description::Damaged;

    job.state = state == "finished" ? State::Finished : State::Printing;
    if (const std::string station = text("station"); validStation(station)) job.station = station;
    if (const std::string paper = text("paper"); validPaper(paper)) job.paper = paper;
    job.started = parseTime(text("started"));
    const auto read = o.find("read");
    job.read = read != o.end() && read->is_boolean() && read->get<bool>();
    if (job.state != State::Finished) return Description::Good;
    job.ended = parseTime(text("ended"));
    if (const std::int64_t pages = number("pages"); pages > 0 && pages <= kMaxPages) job.pages = static_cast<int>(pages);
    const std::string title = text("title");
    if (title.size() <= kMaxTitleBytes &&
        std::none_of(title.begin(), title.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; }))
        job.title = title;
    return Description::Good;
}

// Does a printer have this job open?
bool beingPrinted(const fs::path& folder)
{
    const UniqueFile data(std::fopen((folder / kDataName).string().c_str(), "rb"));
    std::string why;
    return data != nullptr && HostFile::lock(data.get(), false, why) == HostFile::LockResult::Held;
}

// The job in `folder`/`name`; nothing when it is not one of the tray's.
// gate() held.
std::optional<PrintTrayJob> readJob(const fs::path& folder, const std::string& name)
{
    PrintTrayJob job;
    job.id = name;
    job.sequence = sequenceOf(name);
    const fs::path path = folder / name;
    if (job.sequence == 0 || !isJobFolder(path)) return std::nullopt;

    const PrintTrayJob blank = job;
    Description description = readDescription(path, job);
    if (description == Description::Newer) return std::nullopt;
    if (description == Description::Good && job.state == State::Finished) return job;
    if (beingPrinted(path)) {
        // Another program's job may not have its description yet.
        if (description == Description::Damaged) return std::nullopt;
        return job;
    }
    // The job may have ended since the description was read.
    job = blank;
    description = readDescription(path, job);
    if (description == Description::Newer) return std::nullopt;
    if (description == Description::Good && job.state == State::Finished) return job;
    std::error_code ec;
    if (description == Description::Damaged && (fs::file_size(path / kDataName, ec) == 0 || ec)) return std::nullopt;
    job.state = State::Incomplete;
    return job;
}

// Delete the tray's own files from a job folder, then the folder if that
// left it empty.  The description goes first: data on its own is still an
// incomplete job.  gate() held.
bool removeJobFolder(const fs::path& path, std::string& error)
{
    std::error_code ec;
    std::vector<fs::path> files{path / kDescriptionName};
    const std::string partPrefix = std::string(kDescriptionName) + ".";
    for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.compare(0, partPrefix.size(), partPrefix) == 0 && it->path().extension() == kPartSuffix)
            files.push_back(it->path());
    }
    files.push_back(path / kDataName);
    for (const fs::path& file : files) {
        fs::remove(file, ec);
        if (ec) {
            error = fmt::format("cannot delete {}: {}", file.string(), ec.message());
            return false;
        }
    }
    fs::remove(path, ec);   // fails when someone put a file of their own in it
    return true;
}

std::string titleOf(const PrinterDocument& document)
{
    for (const PrinterLine& line : document.pages.front().lines) {
        if (std::none_of(line.text.begin(), line.text.end(),
                         [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }))
            continue;
        std::string title;
        for (char c : line.text) {
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
            if (c != ' ' || (!title.empty() && title.back() != ' ')) title += c;
        }
        bool cut = false;
        title = printerColumns(title, kTitleColumns, cut);
        while (!title.empty() && title.back() == ' ') title.pop_back();
        return title;
    }
    return {};
}

// The next free number in `folder`, above every one there and every one this
// process has used, so that a job deleted meanwhile does not lend its id to
// another.  gate() held.
unsigned int nextSequence(const fs::path& folder)
{
    static std::map<std::string, unsigned int> used;
    std::error_code ec;
    const fs::path full = fs::weakly_canonical(folder, ec);
    unsigned int& highest = used[(ec ? folder : full).string()];
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        highest = std::max(highest, sequenceOf(it->path().filename().string()));
    return ++highest;
}

bool noJob(const std::string& id, std::string& error)
{
    error = fmt::format("no print job '{}'", id);
    return false;
}

}  // namespace

// ---- PrintTray ---------------------------------------------------------------

std::uint64_t PrintTray::changes() { return changeCount.load(); }

std::vector<PrintTrayJob> PrintTray::list(std::string& error) const
{
    error.clear();
    std::vector<PrintTrayJob> jobs;
    std::vector<std::string> names;
    std::error_code ec;
    if (!fs::exists(folder_, ec) && !ec) return jobs;
    for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (sequenceOf(name) != 0) names.push_back(name);
    }
    if (ec) error = fmt::format("cannot read print tray {}: {}", folder_.string(), ec.message());
    for (const std::string& name : names)
        if (auto job = find(name)) jobs.push_back(std::move(*job));
    std::sort(jobs.begin(), jobs.end(),
              [](const PrintTrayJob& a, const PrintTrayJob& b) { return a.sequence < b.sequence; });
    return jobs;
}

std::optional<PrintTrayJob> PrintTray::find(const std::string& id) const
{
    // Held for one job at a time: a long list must not hold up a printer.
    std::lock_guard<std::mutex> lock(gate());
    return readJob(folder_, id);
}

bool PrintTray::setRead(const std::string& id, bool read, std::string& error)
{
    std::lock_guard<std::mutex> lock(gate());
    std::optional<PrintTrayJob> job = readJob(folder_, id);
    if (!job) return noJob(id, error);
    if (job->state == State::Printing) {
        error = fmt::format("{} is still printing", id);
        return false;
    }
    if (job->read == read) return true;
    job->read = read;
    if (!writeDescription(folder_ / id, *job, error)) return false;
    ++changeCount;
    return true;
}

bool PrintTray::remove(const std::string& id, std::string& error)
{
    std::lock_guard<std::mutex> lock(gate());
    const std::optional<PrintTrayJob> job = readJob(folder_, id);
    if (!job) return noJob(id, error);
    if (job->state == State::Printing) {
        error = fmt::format("{} is still printing", id);
        return false;
    }
    ++changeCount;
    return removeJobFolder(folder_ / id, error);
}

bool PrintTray::removeFinished(int& removed, std::string& error)
{
    removed = 0;
    const std::vector<PrintTrayJob> jobs = list(error);
    for (const PrintTrayJob& job : jobs) {
        if (job.state != State::Finished) continue;
        std::string why;
        if (remove(job.id, why)) ++removed;
        else if (error.empty()) error = why;
    }
    return error.empty();
}

bool PrintTray::data(const std::string& id, std::vector<std::uint8_t>& bytes, std::string& error) const
{
    bytes.clear();
    if (!find(id)) return noJob(id, error);
    const fs::path path = folder_ / id / kDataName;
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(path, ec);
    if (!ec && size > kMaxDataBytes) {
        error = fmt::format("{} is too large to open", id);
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!ec && in) {
        bytes.resize(static_cast<std::size_t>(size));
        in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (in) return true;
    }
    bytes.clear();
    error = fmt::format("cannot read {}", path.string());
    return false;
}

bool PrintTray::text(const std::string& id, std::string& text, std::string& error) const
{
    text.clear();
    std::vector<std::uint8_t> bytes;
    if (!data(id, bytes, error)) return false;
    static_assert(kMaxDataBytes <= INT_MAX, "the decoder counts in int");
    text = PrinterBackend::renderTextDataStream(bytes.data(), 0, static_cast<int>(bytes.size()));
    return true;
}

bool PrintTray::document(const std::string& id, PrinterDocument& document, std::string& error) const
{
    const std::optional<PrintTrayJob> job = find(id);
    std::string decoded;
    if (!job) return noJob(id, error);
    if (!text(id, decoded, error)) return false;
    document = layoutPrinterText(decoded, job->paper);
    return true;
}

bool PrintTray::exportJob(const std::string& id, Format format, const fs::path& target, bool overwrite,
                          std::string& error) const
{
    std::vector<std::uint8_t> bytes;
    std::string decoded;
    PrinterDocument laidOut;
    if (format == Format::Raw ? !data(id, bytes, error)
        : format == Format::Text ? !text(id, decoded, error)
                                 : !document(id, laidOut, error))
        return false;

    std::error_code ec;
    if (!overwrite) {
        // Taking the name first leaves no moment for another file to get it.
        const UniqueFile reserved(std::fopen(target.string().c_str(), "wbx"));
        if (reserved == nullptr) {
            error = errno == EEXIST ? fmt::format("{} already exists", target.string())
                                    : fmt::format("cannot create {}", target.string());
            return false;
        }
    }
    fs::path temporary = target;
    temporary += "." + HostFile::randomHex(8) + kPartSuffix;
    bool written = false;
    if (format == Format::Pdf) {
        written = writePrinterPdf(temporary.string(), laidOut, error);
    } else {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (format == Format::Raw)
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        else
            out.write(decoded.data(), static_cast<std::streamsize>(decoded.size()));
        out.close();
        written = static_cast<bool>(out);
        if (!written) error = fmt::format("cannot write {}", temporary.string());
    }
    if (written) {
        HostFile::replace(temporary, target, ec);
        if (!ec) return true;
        error = fmt::format("cannot write {}: {}", target.string(), ec.message());
    }
    fs::remove(temporary, ec);
    if (!overwrite) fs::remove(target, ec);
    return false;
}

// ---- PrintTrayWriter ---------------------------------------------------------

bool PrintTrayWriter::begin(const std::string& folder, const std::string& station, const std::string& paper,
                            std::string& error)
{
    abandon();
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
        error = fmt::format("cannot create printer output directory {}: {}", folder, ec.message());
        return false;
    }
    std::lock_guard<std::mutex> lock(gate());
    job_ = PrintTrayJob();
    do {
        job_.sequence = nextSequence(folder);
        job_.id = jobName(job_.sequence);
        path_ = fs::path(folder) / job_.id;
        // False without an error: another program just took this number.
    } while (!fs::create_directory(path_, ec) && !ec);
    if (ec) {
        error = fmt::format("cannot create {}: {}", path_.string(), ec.message());
        path_.clear();
        return false;
    }
    job_.station = station;
    job_.paper = paper;
    job_.state = State::Printing;
    job_.started = std::time(nullptr);

    const fs::path file = path_ / kDataName;
    data_.reset(std::fopen(file.string().c_str(), "wb"));
    if (data_ == nullptr) error = fmt::format("cannot create {}", file.string());
    // A file system without locks lists the job as incomplete until it ends.
    std::string why;
    if (data_ != nullptr) HostFile::lock(data_.get(), true, why);
    if (data_ == nullptr || !writeDescription(path_, job_, error)) {
        data_.reset();
        removeJobFolder(path_, why);
        path_.clear();
        return false;
    }
    ++changeCount;
    return true;
}

bool PrintTrayWriter::append(const std::uint8_t* data, std::size_t length, std::string& error)
{
    if (data_ != nullptr && std::fwrite(data, 1, length, data_.get()) == length && std::fflush(data_.get()) == 0)
        return true;
    error = fmt::format("cannot write {}", (path_ / kDataName).string());
    return false;
}

bool PrintTrayWriter::finish(const std::string& text, std::string& error)
{
    if (data_ == nullptr) {
        error = "no print job is open";
        return false;
    }
    const PrinterDocument document = layoutPrinterText(text, job_.paper);
    PrintTrayJob ended = job_;
    ended.state = State::Finished;
    ended.ended = std::time(nullptr);
    ended.pages = static_cast<int>(document.pages.size());
    ended.title = titleOf(document);
    std::lock_guard<std::mutex> lock(gate());
    if (!isJobFolder(path_)) {
        error = fmt::format("{} is gone", path_.string());
        return false;
    }
    if (!writeDescription(path_, ended, error)) return false;
    data_.reset();
    ++changeCount;
    return true;
}

void PrintTrayWriter::abandon()
{
    if (data_ == nullptr) return;
    data_.reset();
    ++changeCount;
}

void PrintTrayWriter::discard()
{
    if (path_.empty()) return;
    std::lock_guard<std::mutex> lock(gate());
    std::string ignored;
    removeJobFolder(path_, ignored);
    path_.clear();
    ++changeCount;
}

}  // namespace sim36::host
