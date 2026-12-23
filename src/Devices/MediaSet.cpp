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

void MediaSet::attachDisplay(const configuration::StationConfig& cfg, host::WorkstationBackend& backend)
{
    stations_.push_back(StationAttachment{cfg, &backend, nullptr});
}

void MediaSet::attachPrinter(const configuration::StationConfig& cfg, host::PrinterBackend& backend)
{
    stations_.push_back(StationAttachment{cfg, nullptr, &backend});
}

const MediaSet::StationAttachment* MediaSet::findStation(int port, int address) const
{
    for (const auto& s : stations_)
        if (s.config.port == port && s.config.address == address) return &s;
    return nullptr;
}

}  // namespace sim36::devices
