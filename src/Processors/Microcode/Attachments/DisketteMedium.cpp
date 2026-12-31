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

void DisketteMedium::noteRequest()
{
    if (!wrap_ && drive_ != nullptr) drive_->noteRequest();
}

bool DisketteMedium::writeProtected() const { return !wrap_ && present() && drive_->medium()->readOnly(); }

bool DisketteMedium::twoSided() const { return wrap_ || (present() && drive_->medium()->geometry().heads() > 1); }

const DisketteMedium::Track* DisketteMedium::formattedTrack(int cylinder, int head) const
{
    if (wrap_) {
        const auto t = wrapTracks_.find({cylinder, head});
        return t == wrapTracks_.end() ? nullptr : &t->second;
    }
    return present() ? drive_->medium()->heldTrack(cylinder, head) : nullptr;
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

bool DisketteMedium::firstId(int cylinder, int head, SectorId& id) const
{
    if (const Track* t = formattedTrack(cylinder, head)) {
        if (t->ids.empty()) return false;
        id = t->ids.front();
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
    if (const Track* t = formattedTrack(cylinder, head)) {
        index = t->find(id);
        count = static_cast<int>(t->ids.size());
        return index >= 0;
    }
    const int record = imageRecord(cylinder, head, id);
    if (record == 0) return false;
    index = record - 1;
    count = drive_->medium()->geometry().trackSectors(cylinder, head);
    return true;
}

bool DisketteMedium::read(int cylinder, int head, const SectorId& id, std::vector<uint8_t>& out, bool& deletedMark)
{
    deletedMark = false;
    if (const Track* t = formattedTrack(cylinder, head)) {
        const int at = t->find(id);
        if (at < 0) return false;
        const auto k = static_cast<std::size_t>(at);
        out = t->data[k];
        deletedMark = t->deleted[k];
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
    if (!present()) return WriteResult::NotFound;
    if (writeProtected()) return WriteResult::Protected;
    if (wrap_) {
        const auto t = wrapTracks_.find({cylinder, head});
        const int at = t == wrapTracks_.end() ? -1 : t->second.find(id);
        if (at < 0) return WriteResult::NotFound;
        const auto k = static_cast<std::size_t>(at);
        auto& field = t->second.data[k];
        std::copy(data, data + std::min(length, field.size()), field.begin());
        t->second.deleted[k] = deletedMark;
        return WriteResult::Written;
    }
    if (drive_->medium()->heldTrack(cylinder, head) != nullptr)
        return drive_->medium()->writeHeld(cylinder, head, id, data, length, deletedMark) ? WriteResult::Written
                                                                                       : WriteResult::NotFound;
    const int record = imageRecord(cylinder, head, id);
    if (record == 0) return WriteResult::NotFound;
    storage::DisketteBackend& b = *drive_->medium();
    const int size = b.geometry().trackSectorBytes(cylinder, head);
    std::string why;
    if (!b.writeRecord(cylinder, head, record, data, static_cast<int>(std::min<std::size_t>(length, size)), why, deletedMark))
        return WriteResult::Failed;
    return WriteResult::Written;
}

std::optional<bool> DisketteMedium::doubleDensity(int cylinder, int head) const
{
    if (const Track* t = formattedTrack(cylinder, head)) return t->mfm;
    if (wrap_ || !present()) return std::nullopt;
    return drive_->medium()->doubleDensity(cylinder, head);
}

DisketteMedium::WriteResult DisketteMedium::format(int cylinder, int head, const std::vector<SectorId>& ids, uint8_t fill,
                                                   bool mfm)
{
    if (!present()) return WriteResult::NotFound;
    if (writeProtected()) return WriteResult::Protected;
    Track t;
    t.mfm = mfm;
    t.ids = ids;
    for (const SectorId& id : ids) t.data.emplace_back(static_cast<std::size_t>(128) << (id.n & 7), fill);
    t.deleted.assign(ids.size(), false);
    if (wrap_) {
        wrapTracks_[{cylinder, head}] = std::move(t);
        return WriteResult::Written;
    }
    std::string why;
    return drive_->medium()->formatTrack(cylinder, head, std::move(t), why) ? WriteResult::Written : WriteResult::Failed;
}

}  // namespace sim36::processors::microcode
