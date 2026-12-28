#include "Processors/Microcode/Attachments/DisketteMedium.h"

#include <algorithm>
#include <string>

#include "Devices/MediaSet.h"

namespace sim36::processors::microcode {

uint8_t DisketteMedium::sizeCode(int bytes)
{
    uint8_t n = 0;
    while ((128 << n) < bytes && n < 7) ++n;
    return n;
}

bool DisketteMedium::present() const { return wrap_ || (drive_ != nullptr && drive_->hasMedium()); }

bool DisketteMedium::noteCommand(bool write, long long records)
{
    if (wrap_ || drive_ == nullptr) return false;
    devices::DisketteDrive::Traffic& t = drive_->controllerTraffic();
    if (write) {
        ++t.writesIssued;
        t.recordsWritten += records;
    } else {
        ++t.readsIssued;
        t.recordsRead += records;
    }
    return true;
}

bool DisketteMedium::writeProtected() const { return !wrap_ && present() && drive_->medium()->readOnly(); }

bool DisketteMedium::twoSided() const { return wrap_ || (present() && drive_->medium()->geometry().heads() > 1); }

void DisketteMedium::follow()
{
    if (drive_ == nullptr || drive_->changes() == seen_) return;
    seen_ = drive_->changes();
    formatted_.clear();
}

int DisketteMedium::imageRecord(int cylinder, int head, const SectorId& id) const
{
    if (wrap_ || drive_ == nullptr || !drive_->hasMedium()) return 0;
    const storage::DisketteBackend& b = *drive_->medium();
    if (!b.formatted()) return 0;
    const storage::DisketteGeometry& g = b.geometry();
    if (id.c != cylinder || id.h != head || !g.isValid(cylinder, head, id.r)) return 0;
    if (id.n != sizeCode(g.trackSectorBytes(cylinder, head))) return 0;
    return id.r;
}

bool DisketteMedium::firstId(int cylinder, int head, SectorId& id)
{
    follow();
    const auto t = tracks().find({cylinder, head});
    if (t != tracks().end()) {
        if (t->second.ids.empty()) return false;
        id = t->second.ids.front();
        return true;
    }
    SectorId first;
    first.c = static_cast<uint8_t>(cylinder);
    first.h = static_cast<uint8_t>(head);
    first.r = 1;
    if (!wrap_ && drive_ != nullptr && drive_->hasMedium()) first.n = sizeCode(drive_->medium()->geometry().trackSectorBytes(cylinder, head));
    if (imageRecord(cylinder, head, first) == 0) return false;
    id = first;
    return true;
}

bool DisketteMedium::position(int cylinder, int head, const SectorId& id, int& index, int& count)
{
    follow();
    const auto t = tracks().find({cylinder, head});
    if (t != tracks().end()) {
        const auto& ids = t->second.ids;
        const auto at = std::find(ids.begin(), ids.end(), id);
        if (at == ids.end()) return false;
        index = static_cast<int>(at - ids.begin());
        count = static_cast<int>(ids.size());
        return true;
    }
    const int record = imageRecord(cylinder, head, id);
    if (record == 0) return false;
    index = record - 1;
    count = drive_->medium()->geometry().trackSectors(cylinder, head);
    return true;
}

bool DisketteMedium::read(int cylinder, int head, const SectorId& id, std::vector<uint8_t>& out, bool& deletedMark)
{
    follow();
    deletedMark = false;
    const auto t = tracks().find({cylinder, head});
    if (t != tracks().end()) {
        const auto& ids = t->second.ids;
        const auto at = std::find(ids.begin(), ids.end(), id);
        if (at == ids.end()) return false;
        const auto k = static_cast<std::size_t>(at - ids.begin());
        out = t->second.data[k];
        deletedMark = t->second.deleted[k];
        return true;
    }
    const int record = imageRecord(cylinder, head, id);
    if (record == 0 || !drive_->medium()->readRecord(cylinder, head, record, out)) return false;
    deletedMark = drive_->medium()->deletedMark(cylinder, head, record);
    return true;
}

DisketteMedium::WriteResult DisketteMedium::write(int cylinder, int head, const SectorId& id, const uint8_t* data,
                                                  std::size_t length, bool deletedMark)
{
    follow();
    if (!present()) return WriteResult::NotFound;
    if (writeProtected()) return WriteResult::Protected;
    const auto t = tracks().find({cylinder, head});
    if (t != tracks().end()) {
        auto& ids = t->second.ids;
        const auto at = std::find(ids.begin(), ids.end(), id);
        if (at == ids.end()) return WriteResult::NotFound;
        const auto k = static_cast<std::size_t>(at - ids.begin());
        auto& field = t->second.data[k];
        std::copy(data, data + std::min(length, field.size()), field.begin());
        t->second.deleted[k] = deletedMark;
        return WriteResult::Written;
    }
    const int record = imageRecord(cylinder, head, id);
    if (record == 0) return WriteResult::NotFound;
    storage::DisketteBackend& b = *drive_->medium();
    const int size = b.geometry().trackSectorBytes(cylinder, head);
    std::string why;
    if (!b.writeRecord(cylinder, head, record, data, static_cast<int>(std::min<std::size_t>(length, size)), why, deletedMark))
        return WriteResult::Failed;
    return WriteResult::Written;
}

std::optional<bool> DisketteMedium::doubleDensity(int cylinder, int head)
{
    follow();
    const auto t = tracks().find({cylinder, head});
    if (t != tracks().end()) return t->second.mfm;
    if (wrap_ || drive_ == nullptr || !drive_->hasMedium()) return std::nullopt;
    const storage::DisketteGeometry& g = drive_->medium()->geometry();
    if (!g.isEightInch()) return std::nullopt;
    if (cylinder == 0 && head == 0) return false;
    return g.trackSectorBytes(cylinder, head) > 128;
}

void DisketteMedium::format(int cylinder, int head, const std::vector<SectorId>& ids, uint8_t fill, bool mfm)
{
    follow();
    Track t;
    t.mfm = mfm;
    t.ids = ids;
    for (const SectorId& id : ids) t.data.emplace_back(static_cast<std::size_t>(128) << (id.n & 7), fill);
    t.deleted.assign(ids.size(), false);
    tracks()[{cylinder, head}] = std::move(t);
}

}  // namespace sim36::processors::microcode
