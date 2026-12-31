#include "Devices/VirtualPrinter.h"

#include <algorithm>

#include <fmt/format.h>

namespace sim36::devices {

VirtualPrinter::VirtualPrinter(const configuration::StationConfig& cfg, host::PrinterBackend& backend,
                               monitor::Tracer& trace)
    : cfg_(cfg), backend_(&backend), trace_(trace)
{
    // The startup response's object name is this device's name on the wire.
    // Nothing on the volume names a printer, so it is derived from the
    // station's address, which is the one identity that is not invented.
    backend_->objectName = fmt::format("PRT{}{}", cfg.port, cfg.address);
    backend_->stationId = cfg.id();
}

VirtualPrinter::~VirtualPrinter() = default;

bool VirtualPrinter::attached() const { return backend_->attached(); }
bool VirtualPrinter::ready() const { return backend_->ready(); }
int VirtualPrinter::listenPort() const { return backend_->port(); }
void VirtualPrinter::start() { backend_->listen(); }

bool VirtualPrinter::writerQueueEmpty(const std::vector<uint8_t>& previous, bool hasPrevious, const uint8_t* stream,
                                     int length)
{
    // SCS AVPP (absolute move vertical print position, 34 C4 nn) to line 1,
    // and an SCS FF (0C) as the last byte of the stream before.
    static constexpr uint8_t kAvppLine1[] = {0x34, 0xC4, 0x01};
    static constexpr uint8_t kFormFeed = 0x0C;
    return hasPrevious && !previous.empty() && previous.back() == kFormFeed && length == 3 &&
           std::equal(stream, stream + 3, kAvppLine1);
}

bool VirtualPrinter::outputData(const uint8_t* dataStream, int offset, int length)
{
    const bool queueEmpty = writerQueueEmpty(lastOutputDataStream_, hasLastOutput_, dataStream + offset, length);
    trace_.ws("printer {}: output data, {} bytes", id(), length);
    // A stream that did not print can come again: it is not the previous one.
    if (!backend_->sendDataStream(dataStream, offset, length)) return false;
    outputDataStreams_++;
    outputDataBytes_ += length;
    lastOutputDataStream_.assign(dataStream + offset, dataStream + offset + length);
    hasLastOutput_ = true;
    // The positioning is part of the job it follows: the form feed left the
    // paper at line 1 already, so it prints nothing, and the job is over
    // the moment the writer has nothing more for this printer.  The guest's
    // Output Data printed whatever ending the job does: a job that cannot
    // be written is the backend's to report (txtout keeps it as .failed).
    if (queueEmpty) endJob("spool writer's end of queue, AVPP to line 1");
    return true;
}

bool VirtualPrinter::endJob(const char* reason)
{
    trace_.ws("printer {}: end of job ({})",
              id(), reason);
    return backend_->endJob();
}

void VirtualPrinter::powerOn()
{
    backend_->endMachineJob();
    static_cast<PrinterDeviceState&>(*this) = PrinterDeviceState();
    backend_->resetForMachine();
}

void VirtualPrinter::detach() { backend_->detach(); }

void VirtualPrinter::restoreCheckpoint(int pub, long long outputStreams, long long outputBytes,
                                       const std::vector<uint8_t>* lastOutput)
{
    pubAddress = pub;
    outputDataStreams_ = outputStreams;
    outputDataBytes_ = outputBytes;
    hasLastOutput_ = lastOutput != nullptr;
    lastOutputDataStream_ = lastOutput != nullptr ? *lastOutput : std::vector<uint8_t>();
}

}  // namespace sim36::devices
