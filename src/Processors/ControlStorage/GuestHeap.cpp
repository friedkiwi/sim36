#include "Processors/ControlStorage/GuestHeap.h"

#include <algorithm>
#include <cstring>

#include <fmt/format.h>

namespace sim36::processors::controlstorage {

namespace {

std::string joinStrings(const std::vector<std::string>& items)
{
    std::string s;
    for (size_t i = 0; i < items.size(); i++) {
        if (i != 0) s += ", ";
        s += items[i];
    }
    return s;
}

// "Storage is assigned in multiples of 16 bytes" (SA21-9436 3-78).
int roundUnits(int bytes)
{
    return (bytes + GuestHeap::kGranularity - 1) & ~(GuestHeap::kGranularity - 1);
}

}  // namespace

GuestHeap::GuestHeap(machine::MachineState& m, int low, int bytes, int maximumHigh, monitor::Tracer& trace)
    : m_(m), trace_(trace)
{
    if (low < kLowestFreeableAddress || (low & (kGranularity - 1)) != 0) {
        constructionError_ = "invalid system queue space base";
        return;
    }
    if (bytes <= kHeaderBytes || (bytes & (kGranularity - 1)) != 0) {
        constructionError_ = "the system queue space is too small or not a multiple of 16 bytes";
        return;
    }
    // One 64 KB page, or exactly one page starting at its own boundary.
    if ((low & 0xFFFF) != 0 && (low >> 16) != ((low + bytes - 1) >> 16)) {
        constructionError_ = "the system queue space crosses a 64 KB boundary";
        return;
    }
    low_ = low;
    initialBytes_ = bytes;
    bytes_ = bytes;
    high_ = low + bytes;
    if (maximumHigh < high_ || ((maximumHigh - high_) & 0xFFFF) != 0) {
        constructionError_ = "the system queue extension ceiling is not a whole number of 64 KB segments";
        return;
    }
    maximumHigh_ = maximumHigh;
    valid_ = true;
    // The constructor seeds the free list with (base + 112, size - 112),
    // which decomposes into one element per power of two.
    enqueue(kHeaderBytes, bytes - kHeaderBytes);
}

void GuestHeap::clearGuest(int at, int length)
{
    if (!m_.inRange(at, length)) return;
    std::memset(m_.raw() + at, 0, static_cast<size_t>(length));
}

void GuestHeap::reset()
{
    if (!valid_) return;
    clearGuest(low_, initialBytes_);
    for (auto& list : class_) list.clear();
    free_.clear();
    allocated_.clear();
    freeSum_ = allocatedSum_ = 0;
    lastCheckClean_ = false;
    invariantFailures_.clear();
    operationSequence_ = 0;
    allocationSequence_ = 0;
    used_ = 0;
    peak_ = 0;
    bytes_ = initialBytes_;
    high_ = low_ + bytes_;
    extensionPages_ = 0;
    enqueue(kHeaderBytes, bytes_ - kHeaderBytes);
}

int GuestHeap::available() const
{
    int n = 0;
    for (const auto& e : free_) n += e.second;
    return n;
}

std::vector<GuestHeap::AllocationExtent> GuestHeap::allocatedExtents() const
{
    std::vector<AllocationExtent> answer;
    answer.reserve(allocated_.size());
    for (const auto& [off, e] : allocated_)
        answer.push_back({low_ + off, e.length, e.requested, e.allocation, e.owner});
    return answer;
}

std::vector<GuestHeap::FreeElement> GuestHeap::freeExtents() const
{
    std::vector<FreeElement> answer;
    for (const auto& e : free_) answer.push_back({low_ + e.first, e.second});
    std::sort(answer.begin(), answer.end(), [](const FreeElement& a, const FreeElement& b) { return a.address < b.address; });
    return answer;
}

bool GuestHeap::checkInvariants(std::vector<std::string>& failures) const
{
    failures.clear();
    int freeBytes = 0, allocatedBytes = 0, previousEnd = kHeaderBytes;
    for (const auto& e : free_) {
        int off = e.first, length = e.second;
        if (off < kHeaderBytes || length <= 0 || off + length > bytes_ || (off & (kGranularity - 1)) != 0 ||
            (length & (kGranularity - 1)) != 0)
            failures.push_back(fmt::format("free extent {:04X}+{:X} is outside/alignment-invalid", low_ + off, length));
        if (off < previousEnd)
            failures.push_back(fmt::format("free extent {:04X}+{:X} overlaps preceding free space ending {:04X}",
                                           low_ + off, length, low_ + previousEnd));
        previousEnd = std::max(previousEnd, off + length);
        freeBytes += length;

        int k = classIndex(length);
        if (!isPowerOfTwo(length) || k >= kClasses || (kGranularity << k) != length || class_[k].count(off) == 0)
            failures.push_back(fmt::format("free extent {:04X}+{:X} is filed in the wrong size class", low_ + off, length));
    }
    for (int k = 0; k < kClasses; k++) {
        for (int off : class_[k]) {
            auto it = free_.find(off);
            if (it == free_.end() || it->second != (kGranularity << k))
                failures.push_back(fmt::format("class {:X} entry {:04X} has no matching free extent", kGranularity << k, low_ + off));
        }
    }

    previousEnd = kHeaderBytes;
    for (const auto& [off, e] : allocated_) {
        if (off < kHeaderBytes || e.length <= 0 || off + e.length > bytes_)
            failures.push_back(fmt::format("allocation #{} {:04X}+{:X} is outside the pool", e.allocation, low_ + off, e.length));
        if (off < previousEnd)
            failures.push_back(fmt::format("allocation #{} {:04X}+{:X} overlaps preceding allocation ending {:04X}",
                                           e.allocation, low_ + off, e.length, low_ + previousEnd));
        previousEnd = std::max(previousEnd, off + e.length);
        allocatedBytes += e.length;
    }

    auto fi = free_.begin();
    auto ai = allocated_.begin();
    while (fi != free_.end() && ai != allocated_.end()) {
        int fs = fi->first, fe = fs + fi->second;
        int as = ai->first, ae = as + ai->second.length;
        if (fs < ae && as < fe)
            failures.push_back(fmt::format("free {:04X}+{:X} overlaps allocation #{} {:04X}+{:X}", low_ + fs, fi->second,
                                           ai->second.allocation, low_ + as, ai->second.length));
        if (fe <= ae) ++fi; else ++ai;
    }

    if (freeBytes != available())
        failures.push_back(fmt::format("free-list accounting says {}, Available says {}", freeBytes, available()));
    if (allocatedBytes != used_)
        failures.push_back(fmt::format("ownership accounting says {} allocated bytes, Used says {}", allocatedBytes, used_));
    if (freeBytes + allocatedBytes != capacity())
        failures.push_back(fmt::format("coverage is {} bytes, expected capacity {}", freeBytes + allocatedBytes, capacity()));
    return failures.empty();
}

namespace {

// The checkpoint's format mark, its fourth value.  Without one it is the
// oldest form: used and peak, then the free elements as pairs.  "SQS2" adds
// the committed span.  "SQS3" adds the number of free elements, and after
// them what is assigned, four values an extent, so that a later free still
// knows how far its request was rounded up.  Its length is odd, which the
// readers of the earlier forms refuse.
constexpr int kCheckpointSqs2 = 0x53515332;
constexpr int kCheckpointSqs3 = 0x53515333;
constexpr size_t kSqs3Header = 5, kSqs3Extent = 4;

}  // namespace

std::vector<int> GuestHeap::captureCheckpoint() const
{
    std::vector<int> v = {used_, peak_, bytes_, kCheckpointSqs3, static_cast<int>(free_.size())};
    v.reserve(kSqs3Header + 2 * free_.size() + kSqs3Extent * allocated_.size());
    for (const auto& e : free_) v.insert(v.end(), {e.first, e.second});
    for (const auto& [off, e] : allocated_) v.insert(v.end(), {off, e.length, e.requested, e.requestEnd});
    return v;
}

bool GuestHeap::restoreCheckpoint(const std::vector<int>& v)
{
    if (!valid_ || v.size() < 2) return false;
    const int format = v.size() >= 4 ? v[3] : 0;
    const bool journal = format == kCheckpointSqs3;
    const int restoredBytes = journal || format == kCheckpointSqs2 ? v[2] : initialBytes_;
    size_t pair = format == kCheckpointSqs2 ? 4 : 2, pairsEnd = v.size();
    if (journal) {
        if (v.size() < kSqs3Header || v[4] < 0) return false;
        pair = kSqs3Header;
        if (static_cast<size_t>(v[4]) > (v.size() - pair) / 2) return false;
        pairsEnd = pair + 2 * static_cast<size_t>(v[4]);
        if ((v.size() - pairsEnd) % kSqs3Extent != 0) return false;
    } else if ((v.size() & 1) != 0) {
        return false;
    }
    if (restoredBytes < initialBytes_ || restoredBytes > maximumHigh_ - low_ || ((restoredBytes - initialBytes_) & 0xFFFF) != 0)
        return false;

    for (auto& list : class_) list.clear();
    free_.clear();
    allocated_.clear();
    freeSum_ = allocatedSum_ = 0;
    invariantFailures_.clear();
    operationSequence_ = 0;
    allocationSequence_ = 0;
    bytes_ = restoredBytes;
    high_ = low_ + bytes_;
    extensionPages_ = (bytes_ - initialBytes_) >> 16;
    used_ = v[0];
    peak_ = v[1];
    for (; pair < pairsEnd; pair += 2) enqueue(v[pair], v[pair + 1]);
    const std::string owner = "restored checkpoint";
    if (journal) {
        for (size_t i = pairsEnd; i < v.size(); i += kSqs3Extent)
            journalAdd(v[i], {v[i + 1], v[i + 2], v[i + 3], ++allocationSequence_, owner});
    } else {
        rebuildOpaqueOwnership(owner);
    }
    std::vector<std::string> failures;
    lastCheckClean_ = checkInvariants(failures);
    for (const std::string& failure : failures) reportInvariant(operationSequence_, failure);
    touchedLo_ = 0;
    touchedHi_ = -1;
    return true;
}

long long GuestHeap::liveAllocationAt(int at, int bytes) const
{
    const int off = at - low_;
    auto it = allocated_.upper_bound(off);
    if (it == allocated_.begin()) return 0;
    --it;
    return off + bytes <= it->first + it->second.length ? it->second.allocation : 0;
}

// ---- size classes ---------------------------------------------------------

int GuestHeap::classIndex(int bytes)
{
    // Stopping at kClasses rather than doubling for ever is this emulator's,
    // and it changes nothing: every index past the last class means the same
    // thing, a refusal.
    int k = 0;
    for (int c = kGranularity; c < bytes && k < kClasses; c <<= 1) k++;
    return k;
}

int GuestHeap::roundedSize(int bytes)
{
    if (bytes <= 0) return 0;
    int c = kGranularity << classIndex(bytes);
    if (c >= bytes + 256) return (bytes + 255) & ~255;
    return c;
}

// ---- allocation -----------------------------------------------------------

int GuestHeap::allocate(int bytes, const std::string& owner)
{
    long long operation = ++operationSequence_;
    lastRefusal_.clear();
    if (!valid_ || bytes <= 0) return 0;
    int first = classIndex(bytes);
    if (first >= kClasses) {
        lastRefusal_ = fmt::format("no system queue space for {} bytes: the largest size class is {} bytes",
                                   bytes, kLargestClass);
        trace_.csp("sqs: {}", lastRefusal_);
        return 0;
    }

    int size = roundedSize(bytes);
    int answer = allocateFromLists(bytes, owner, operation, first, size);
    if (answer != 0) return answer;

    mergeFreeRuns();
    answer = allocateFromLists(bytes, owner, operation, first, size);
    if (answer != 0) return answer;

    // Still a miss: the heap grows by one segment and the search is retried
    // exactly once.
    if (extendBySegment()) {
        answer = allocateFromLists(bytes, owner, operation, first, size);
        if (answer != 0) return answer;
    }

    trace_.csp("sqs: {} bytes refused, {} of {} used, {} free", size, used_, capacity(), available());
    // Aggregate free space is actively misleading for this allocator: the
    // search starts at the request's power-of-two class and never combines
    // smaller free elements to satisfy one allocation.  Always report the
    // exact search domain when an allocation fails.
    int largest = 0;
    std::vector<std::string> classes;
    for (int k = 0; k < kClasses; k++) {
        int count = static_cast<int>(class_[k].size());
        if (count == 0) continue;
        int bytesInClass = kGranularity << k;
        largest = bytesInClass;
        classes.push_back(fmt::format("{}:{}", bytesInClass, count));
    }
    std::string classList = classes.empty() ? std::string("none") : joinStrings(classes);
    lastRefusal_ = fmt::format("no system queue space for {} bytes (carve {}): {} of {} used, largest free {}, "
                               "pool {:06X}..{:06X}, {}",
                               bytes, size, used_, capacity(), largest, low_, high_ - 1,
                               high_ >= maximumHigh_
                                   ? fmt::format("at its {:06X} limit",
                                                 maximumHigh_)
                                   : fmt::format("extendable to {:06X}", maximumHigh_));
    trace_.csp("sqs: the free-list search started at class {} for request {} (carve {}); "
               "largest free element {}; populated classes [{}]",
               kGranularity << first, bytes, size, largest, classList);
    return 0;
}

int GuestHeap::allocateFromLists(int bytes, const std::string& owner, long long operation, int first, int size)
{
    for (int k = first; k < kClasses; k++) {
        if (class_[k].empty()) continue;
        int off = head(k);
        int len = kGranularity << k;
        dequeue(k, off);
        if (len > size) enqueue(off + size, len - size);

        used_ += size;
        if (used_ > peak_) peak_ = used_;
        long long allocation = ++allocationSequence_;
        journalAdd(off, {size, bytes, off + roundUnits(bytes), allocation, owner});
        traceNewInvariantFailures(operation, "assign");
        trace_.csp("sqs: assign {} -> {} bytes at guest {:04X} from class {}; {} of {} used, peak {}, op {}, "
                   "allocation #{}{}",
                   bytes, size, low_ + off, kGranularity << k, used_, capacity(), peak_, operation, allocation,
                   owner.empty() ? std::string() : ", " + owner);
        return low_ + off;
    }
    return 0;
}

void GuestHeap::mergeFreeRuns()
{
    std::vector<std::pair<int, int>> runs;
    for (const auto& [off, length] : free_) {
        if (!runs.empty() && runs.back().first + runs.back().second == off)
            runs.back().second += length;
        else
            runs.emplace_back(off, length);
    }
    for (auto& list : class_) list.clear();
    free_.clear();
    freeSum_ = 0;
    lastCheckClean_ = false;   // every list changed; the next check is a full one
    for (const auto& [off, length] : runs) enqueue(off, length);
}

bool GuestHeap::extendBySegment()
{
    const int segmentBytes = 0x10000;
    if (high_ + segmentBytes > maximumHigh_) return false;

    int oldHigh = high_;
    clearGuest(oldHigh, segmentBytes);

    int off = bytes_ + kGranularity;
    bytes_ += segmentBytes;
    high_ += segmentBytes;
    extensionPages_++;
    lastCheckClean_ = false;   // the capacity changed; the next check is a full one
    enqueue(off, segmentBytes - kGranularity);
    trace_.csp("sqs: emulator heap extension committed {:06X}..{:06X}; {} bytes enqueued, new limit {:06X}",
               oldHigh, high_ - 1, segmentBytes - kGranularity, high_);
    return true;
}

// ---- free -----------------------------------------------------------------

void GuestHeap::free(int at, int bytes, const std::string& owner)
{
    long long operation = ++operationSequence_;
    if (!valid_) return;
    if (bytes <= 0) {
        trace_.csp("sqs: free of zero bytes at {:04X}; abend 52",
                   at);
        return;
    }
    int size = bytes;

    // The native free's own validity checks.  All abort on the real machine;
    // here they are traced, because a machine stop would hide the caller
    // that is at fault.
    if ((at & (kGranularity - 1)) != 0) {
        trace_.csp("sqs: free of {:04X} is not on a 16-byte boundary - "
                   "invalid-request abend 52",
                   at);
        return;
    }
    if (at < kLowestFreeableAddress || (at & 0xFFFF) == 0) {
        trace_.csp("sqs: free of {:04X} is below 8192 or on a 64 KB boundary - "
                   "invalid-request abend 52",
                   at);
        return;
    }
    if ((at >> 16) != ((at + size - 1) >> 16)) {
        trace_.csp("sqs: free of {} bytes at {:04X} crosses a 64 KB boundary - "
                   "invalid-request abend 52",
                   size, at);
        return;
    }
    if (!contains(at) || at + size > high_) {
        trace_.csp("sqs: free of {} bytes at {:04X} is outside the pool; heap error 512",
                   size, at);
        return;
    }

    int off = at - low_;
    if (free_.count(off) != 0) {
        // The block is still on a free list, so this is a double free.
        trace_.csp("sqs: {:04X} is already free; heap error 514", at);
        return;
    }

    int end = off + size;
    auto holder = containing(off, end);
    const bool contained = holder != allocated_.end();
    long long containingAllocation = 0;
    if (!contained) {
        std::vector<std::string> owners;
        auto it = allocated_.lower_bound(off);
        if (it != allocated_.begin()) --it;
        for (; it != allocated_.end() && it->first < end; ++it)
            if (off < it->first + it->second.length)
                owners.push_back(fmt::format("#{} {:04X}+{:X}", it->second.allocation, low_ + it->first, it->second.length));
        reportInvariant(operation, fmt::format("free {:04X}+{:X} is not contained in one live allocation; intersects {}", at, size,
                                               owners.empty() ? std::string("none") : joinStrings(owners)));
    } else {
        const int start = holder->first;
        LiveExtent e = std::move(holder->second);
        const int extentEnd = start + e.length;
        containingAllocation = e.allocation;
        allocated_.erase(holder);
        allocatedSum_ -= e.length;
        touch(start, extentEnd);
        // The rounding goes back with the last requested byte.
        if (end >= e.requestEnd) end = extentEnd;
        size = end - off;
        if (start < off) journalAdd(start, {off - start, e.requested, off, e.allocation, e.owner});
        if (end < extentEnd) journalAdd(end, {extentEnd - end, e.requested, e.requestEnd, e.allocation, e.owner});
    }

    used_ -= size;
    enqueue(off, size);
    traceNewInvariantFailures(operation, "free");
    trace_.csp("sqs: free {} -> {} bytes at guest {:04X}; {} of {} used, op {}{}{}",
               bytes, size, at, used_, capacity(), operation,
               contained ? fmt::format(", allocation #{}", containingAllocation) : std::string(),
               owner.empty() ? std::string() : ", " + owner);
}

GuestHeap::Journal::iterator GuestHeap::containing(int off, int end)
{
    auto it = allocated_.upper_bound(off);
    if (it == allocated_.begin()) return allocated_.end();
    --it;
    return end <= it->first + it->second.length ? it : allocated_.end();
}

void GuestHeap::rebuildOpaqueOwnership(const std::string& owner)
{
    allocated_.clear();
    allocatedSum_ = 0;
    const auto own = [&](int from, int to) {
        // The first 16 bytes of each dynamically committed segment belong to
        // the heap itself, not to the free lists or a guest owner.
        for (int page = 0; page < extensionPages_ && from < to; page++) {
            const int reserved = initialBytes_ + (page << 16);
            if (from > reserved || reserved >= to) continue;
            if (from < reserved) journalAdd(from, {reserved - from, reserved - from, reserved, ++allocationSequence_, owner});
            from = reserved + kGranularity;
        }
        if (from < to) journalAdd(from, {to - from, to - from, to, ++allocationSequence_, owner});
    };
    int cursor = kHeaderBytes;
    for (const auto& e : free_) {   // key order
        own(cursor, e.first);
        cursor = std::max(cursor, e.first + e.second);
    }
    own(cursor, bytes_);
}

void GuestHeap::traceNewInvariantFailures(long long operation, const std::string& action)
{
    const bool local = lastCheckClean_ && localInvariantsHold();
    touchedLo_ = 0;
    touchedHi_ = -1;
    if (local) return;
    std::vector<std::string> failures;
    lastCheckClean_ = checkInvariants(failures);
    for (const std::string& failure : failures) reportInvariant(operation, action + ": " + failure);
}

bool GuestHeap::localInvariantsHold() const
{
    // The totals: what checkInvariants compares with Used and the capacity.
    if (allocatedSum_ != used_ || freeSum_ + allocatedSum_ != capacity()) return false;
    if (touchedHi_ < touchedLo_) return true;
    const int lo = touchedLo_, hi = touchedHi_;

    // Free extents from the one before the span to the one after it.
    auto first = free_.lower_bound(lo);
    if (first != free_.begin()) --first;
    auto last = free_.upper_bound(hi);
    if (last != free_.end()) ++last;
    for (auto it = first; it != last; ++it) {
        const int off = it->first, length = it->second;
        if (off < kHeaderBytes || length <= 0 || off + length > bytes_ || (off & (kGranularity - 1)) != 0 ||
            (length & (kGranularity - 1)) != 0)
            return false;
        int previousEnd = kHeaderBytes;
        if (it != free_.begin()) previousEnd = std::max(previousEnd, std::prev(it)->first + std::prev(it)->second);
        if (off < previousEnd) return false;
        const int k = classIndex(length);
        if (!isPowerOfTwo(length) || k >= kClasses || (kGranularity << k) != length || class_[k].count(off) == 0)
            return false;
        // No allocation overlaps it.
        auto a = allocated_.lower_bound(off);
        if (a != allocated_.end() && a->first < off + length) return false;
        if (a != allocated_.begin() && std::prev(a)->first + std::prev(a)->second.length > off) return false;
    }
    // Class entries inside the span name free extents of their class.
    for (int k = 0; k < kClasses; k++)
        for (auto it = class_[k].lower_bound(lo); it != class_[k].end() && *it <= hi; ++it) {
            auto f = free_.find(*it);
            if (f == free_.end() || f->second != (kGranularity << k)) return false;
        }
    // Allocations from the one before the span to the one after it.
    auto a = allocated_.lower_bound(lo);
    if (a != allocated_.begin()) --a;
    for (int after = 0; a != allocated_.end(); ++a) {
        const int off = a->first, length = a->second.length;
        if (off > hi) {
            if (after > 0) break;   // the one allocation past the span is checked too
            after = 1;
        }
        if (off < kHeaderBytes || length <= 0 || off + length > bytes_) return false;
        if (a != allocated_.begin() && off < std::max(kHeaderBytes, std::prev(a)->first + std::prev(a)->second.length))
            return false;
        auto f = free_.upper_bound(off);
        if (f != free_.end() && f->first < off + length) return false;
        if (f != free_.begin() && std::prev(f)->first + std::prev(f)->second > off) return false;
    }
    return true;
}

void GuestHeap::reportInvariant(long long operation, const std::string& failure)
{
    std::string text = fmt::format("op {}: {}", operation, failure);
    if (std::find(invariantFailures_.begin(), invariantFailures_.end(), text) == invariantFailures_.end()) {
        if (invariantFailures_.size() == 64) invariantFailures_.erase(invariantFailures_.begin());
        invariantFailures_.push_back(text);
        trace_.csp("sqs: invariant violation: {}", text);
    }
}

// ---- the free lists -------------------------------------------------------

int GuestHeap::head(int k) const
{
    // Ascending: the lowest.
    return class_[k].empty() ? -1 : *class_[k].begin();
}

void GuestHeap::dequeue(int k, int off)
{
    class_[k].erase(off);
    auto it = free_.find(off);
    if (it != free_.end()) {
        freeSum_ -= it->second;
        touch(off, off + it->second);
        free_.erase(it);
    }
}

void GuestHeap::insert(int off, int size)
{
    class_[classIndex(size)].insert(off);
    auto it = free_.find(off);
    if (it != free_.end()) freeSum_ -= it->second;
    free_[off] = size;
    freeSum_ += size;
    touch(off, off + size);
}

void GuestHeap::touch(int lo, int hi)
{
    if (touchedHi_ < touchedLo_) {
        touchedLo_ = lo;
        touchedHi_ = hi;
        return;
    }
    touchedLo_ = std::min(touchedLo_, lo);
    touchedHi_ = std::max(touchedHi_, hi);
}

void GuestHeap::journalAdd(int off, LiveExtent e)
{
    allocatedSum_ += e.length;
    touch(off, off + e.length);
    allocated_.insert_or_assign(off, std::move(e));
}

void GuestHeap::enqueue(int off, int size)
{
    // 1. While the length is not a power of two, absorb the block above if it
    //    is free.
    while (!isPowerOfTwo(size)) {
        auto above = free_.find(off + size);
        if (above == free_.end()) break;
        int aboveLen = above->second;
        dequeue(classIndex(aboveLen), off + size);
        size += aboveLen;
    }

    if (!isPowerOfTwo(size)) {
        // 3. Hand it back as a descending run of powers of two, each filed in
        //    its own class.  This is what the constructor's seed goes through.
        while (size >= kGranularity) {
            // The chunk is the class of size / 2 + 1, which for anything that
            // is not already a power of two is the largest power of two the
            // length still holds.
            int chunk = kGranularity << classIndex(size / 2 + 1);
            if (chunk > kLargestClass) chunk = kLargestClass;
            insert(off, chunk);
            off += chunk;
            size -= chunk;
        }
        return;
    }

    // 2. The buddy loop.  A block of size S at pool offset A has its buddy at
    //    A XOR S; they merge when the buddy is free and the same length, and
    //    the pair's address is the lower of the two.
    while (size < kLargestClass) {
        int buddy = off ^ size;
        // The buddy must lie strictly inside the pool.
        if (buddy <= 0 || buddy >= bytes_) break;
        auto it = free_.find(buddy);
        if (it == free_.end() || it->second != size) break;
        dequeue(classIndex(it->second), buddy);
        if (buddy < off) off = buddy;
        size <<= 1;
    }
    insert(off, size);
}

// ---- WorkSpaceHeap --------------------------------------------------------

int WorkSpaceHeap::allocate(int bytes, bool fewestPages)
{
    int at = place(bytes, fewestPages, capacity_);
    if (at < 0 || !take(at, bytes)) return -1;
    return at;
}

int WorkSpaceHeap::place(int bytes, bool fewestPages, int limit) const
{
    if (bytes <= 0) return -1;
    int size = round(bytes);

    // The free runs, with the space past the capacity (up to the limit)
    // joined to the run that reaches the end, or as a run of its own.
    std::vector<Range> runs = free_;
    if (limit > capacity_) {
        if (!runs.empty() && runs.back().at + runs.back().length == capacity_)
            runs.back().length = limit - runs.back().at;
        else
            runs.push_back({capacity_, limit - capacity_});
    }

    int at = -1;
    int bestPages = 0;
    for (const Range& range : runs) {
        if (range.length < size) continue;

        int candidate = range.at;
        if (fewestPages) {
            // The only alignment boundary that can improve the page count
            // inside one free run is the next page start.  Compare it with
            // the run's first 64-byte element, then compare runs globally.
            int pageAligned = (range.at + machine::MachineState::kPageBytes - 1) &
                              ~(machine::MachineState::kPageBytes - 1);
            auto pagesSpanned = [size](int start) {
                return ((start + size - 1) >> machine::MachineState::kPageShift) -
                       (start >> machine::MachineState::kPageShift) + 1;
            };
            if (pageAligned + size <= range.at + range.length &&
                pagesSpanned(pageAligned) < pagesSpanned(candidate))
                candidate = pageAligned;
            int pages = pagesSpanned(candidate);
            if (at >= 0 && pages >= bestPages) continue;
            bestPages = pages;
        }
        at = candidate;
        if (!fewestPages || bestPages == (size + machine::MachineState::kPageBytes - 1) >>
                                             machine::MachineState::kPageShift)
            break;
    }
    return at;
}

bool WorkSpaceHeap::take(int at, int bytes)
{
    int size = round(bytes);
    if (at < 0 || size <= 0 || at > capacity_ - size) return false;
    for (size_t i = 0; i < free_.size(); i++) {
        Range range = free_[i];
        if (range.at > at || range.at + range.length < at + size) continue;
        free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(i));
        if (range.at < at) free_.insert(free_.begin() + static_cast<std::ptrdiff_t>(i++), {range.at, at - range.at});
        int tail = range.at + range.length - (at + size);
        if (tail > 0) free_.insert(free_.begin() + static_cast<std::ptrdiff_t>(i), {at + size, tail});
        return true;
    }
    return false;
}

void WorkSpaceHeap::grow(int bytes)
{
    if (bytes <= capacity_) return;
    if (!free_.empty() && free_.back().at + free_.back().length == capacity_)
        free_.back().length = bytes - free_.back().at;
    else
        free_.push_back({capacity_, bytes - capacity_});
    capacity_ = bytes;
}

bool WorkSpaceHeap::free(int at, int bytes)
{
    int size = round(bytes);
    if (at < 0 || size <= 0 || at > capacity_ - size) return false;
    size_t i = 0;
    while (i < free_.size() && free_[i].at < at) i++;
    // The element release requires every element of the range to be
    // assigned; it turns back on what it has already turned off and raises
    // an error,
    // so the free changes nothing.
    if (i > 0 && free_[i - 1].at + free_[i - 1].length > at) return false;
    if (i < free_.size() && free_[i].at < at + size) return false;
    free_.insert(free_.begin() + static_cast<std::ptrdiff_t>(i), Range{at, size});
    for (size_t n = 0; n + 1 < free_.size();) {
        if (free_[n].at + free_[n].length == free_[n + 1].at) {
            free_[n] = {free_[n].at, free_[n].length + free_[n + 1].length};
            free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(n + 1));
        } else n++;
    }
    return true;
}

int WorkSpaceHeap::available() const
{
    int n = 0;
    for (const Range& r : free_) n += r.length;
    return n;
}

std::vector<int> WorkSpaceHeap::captureCheckpoint() const
{
    std::vector<int> v;
    for (const Range& r : free_) {
        v.push_back(r.at);
        v.push_back(r.length);
    }
    return v;
}

bool WorkSpaceHeap::restoreCheckpoint(const std::vector<int>& v)
{
    if ((v.size() & 1) != 0) return false;
    std::vector<Range> restored;
    int end = 0;
    for (size_t i = 0; i < v.size(); i += 2) {
        int at = v[i], length = v[i + 1];
        if (at < end || length < 0 || at > capacity_ || length > capacity_ - at) return false;
        restored.push_back({at, length});
        end = at + length;
    }
    free_ = std::move(restored);
    return true;
}

}  // namespace sim36::processors::controlstorage
