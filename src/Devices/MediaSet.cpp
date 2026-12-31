#include "Devices/MediaSet.h"

#include <utility>

namespace sim36::devices {

// ---- DisketteDrive ---------------------------------------------------------------------

void DisketteDrive::insert(std::unique_ptr<storage::DisketteBackend> medium)
{
    bool change = medium_ != nullptr;
    medium_ = std::move(medium);
    changed(change);
}

bool DisketteDrive::eject()
{
    if (!medium_) return false;
    medium_.reset();
    changed(true);
    return true;
}

void DisketteDrive::changed(bool replacedMedium)
{
    ++changes_;
    if (listener_) listener_(replacedMedium);
}

// ---- TapeDrive -------------------------------------------------------------------------

void TapeDrive::load(std::unique_ptr<storage::ITapeBackend> medium)
{
    unload();
    // Told even when the drive was empty: a load starts from nothing known.
    changed();
    medium_ = std::move(medium);
    if (medium_) medium_->load();
}

bool TapeDrive::unload()
{
    if (!medium_) return false;
    medium_->unload();
    medium_.reset();
    changed();
    return true;
}

void TapeDrive::sync()
{
    if (medium_) medium_->sync();
}

void TapeDrive::changed()
{
    if (listener_) listener_();
}

// ---- MediaSet --------------------------------------------------------------------------

MediaSet::MediaSet(std::unique_ptr<storage::DiskBackend> disk) : ownDisk_(std::move(disk)), disk_(*ownDisk_) {}

MediaSet::~MediaSet() { releaseStationBackends(); }

void MediaSet::attachDisplay(const configuration::StationConfig& cfg, host::WorkstationBackend& backend)
{
    stations_.push_back(StationAttachment{cfg, &backend, nullptr});
}

void MediaSet::attachPrinter(const configuration::StationConfig& cfg, host::PrinterBackend& backend)
{
    stations_.push_back(StationAttachment{cfg, nullptr, &backend});
}

void MediaSet::attachDisplay(const configuration::StationConfig& cfg, std::unique_ptr<host::WorkstationBackend> backend)
{
    host::WorkstationBackend& borrowed = *backend;
    ownedDisplays_.push_back(std::move(backend));
    attachDisplay(cfg, borrowed);
}

void MediaSet::attachPrinter(const configuration::StationConfig& cfg, std::unique_ptr<host::PrinterBackend> backend)
{
    host::PrinterBackend& borrowed = *backend;
    ownedPrinters_.push_back(std::move(backend));
    attachPrinter(cfg, borrowed);
}

void MediaSet::releaseStationBackends()
{
    // The attachments go first, so none is left naming a destroyed backend.
    stations_.clear();
    for (auto& b : ownedDisplays_) b.reset();
    ownedDisplays_.clear();
    for (auto& b : ownedPrinters_) b.reset();
    ownedPrinters_.clear();
}

const MediaSet::StationAttachment* MediaSet::findStation(int port, int address) const
{
    for (const auto& s : stations_)
        if (s.config.port == port && s.config.address == address) return &s;
    return nullptr;
}

}  // namespace sim36::devices
