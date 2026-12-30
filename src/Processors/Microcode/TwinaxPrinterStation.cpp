#include "Processors/Microcode/TwinaxPrinterStation.h"

#include <fmt/format.h>

namespace sim36::processors::microcode {

namespace {

using Line = TwinaxDisplayStation;   // the commands and status bits both kinds share

// The low five bits of Read Device ID; the top three name a feature device.
constexpr uint8_t kCommandMask = 0x1F;

bool isPoll(uint8_t command) { return (command & kCommandMask) == Line::kPoll; }

}  // namespace

TwinaxPrinterStation::TwinaxPrinterStation(uint8_t address, uint8_t deviceId, Output& output)
    : address_(static_cast<uint8_t>(address & 7)), deviceId_(deviceId), output_(output)
{
}

void TwinaxPrinterStation::powerOnState()
{
    // Switched on, and after a Reset: no mode, empty buffers.
    mode_ = 0;
    modeSet_ = false;
    exception_ = kExceptionPowerOn;
    responseLevel_ = false;
    busyNext_ = false;
    armed_ = 0;
    waiting_.clear();
}

void TwinaxPrinterStation::setPower(bool on)
{
    if (on != powered_) powerOnState();
    powered_ = on;
}

void TwinaxPrinterStation::lineTime(uint64_t now)
{
    if (now > lineNow_) lineNow_ = now;
    if (powered_ && !waiting_.empty() && lineNow_ >= nextTry_) printWaiting();
}

void TwinaxPrinterStation::printWaiting()
{
    while (!waiting_.empty() && output_.ready()) {
        if (!output_.print(waiting_.front())) {
            nextTry_ = lineNow_ + kRetryPeriod;
            return;
        }
        blocks_++;
        bytes_ += static_cast<long long>(waiting_.front().size());
        waiting_.pop_front();
    }
}

uint8_t TwinaxPrinterStation::pollStatus() const
{
    uint8_t s = static_cast<uint8_t>((exception_ & 7) << 1);
    if (busyNext_) s |= Line::kStatusBusy;
    if (!waiting_.empty() || !output_.ready()) s |= kStatusNotAvailable;
    if (responseLevel_) s |= Line::kStatusResponseLevel;
    return s;
}

uint8_t TwinaxPrinterStation::printerStatus() const
{
    if (waiting_.size() >= kBuffers) return kBuffersFull;
    return busyNext_ || !waiting_.empty() ? 0x00 : kPrintComplete;
}

std::vector<TwinaxFrame> TwinaxPrinterStation::answerPoll(bool acknowledge)
{
    polls_++;
    if (acknowledge) responseLevel_ = !responseLevel_;
    const uint8_t status = pollStatus();
    const uint8_t printer = printerStatus();
    busyNext_ = false;
    // One frame until Set Mode, two after it.
    if (!modeSet_) return {TwinaxFrame{status, kTwinaxEndOfMessage}};
    return {TwinaxFrame{status, address_}, TwinaxFrame{printer, kTwinaxEndOfMessage}};
}

std::vector<TwinaxFrame> TwinaxPrinterStation::receive(const std::vector<uint8_t>& frames)
{
    if (!powered_ || frames.empty()) return {};
    std::vector<TwinaxFrame> answer = carryOut(frames);
    if (log_ && (!logEnabled_ || logEnabled_())) log_(frames, answer);
    return answer;
}

void TwinaxPrinterStation::takeBlock(const std::vector<uint8_t>& frames, std::size_t from)
{
    // What does not fit a buffer is lost, with exception 0A.
    std::size_t size = frames.size() - from;
    if (waiting_.size() >= kBuffers) {
        exception_ = kExceptionOverrun;
        return;
    }
    if (size > kBuffer) {
        exception_ = kExceptionOverrun;
        size = kBuffer;
    }
    busyNext_ = true;
    if (size == 0) return;
    const auto first = frames.begin() + static_cast<std::ptrdiff_t>(from);
    waiting_.emplace_back(first, first + static_cast<std::ptrdiff_t>(size));
    if (waiting_.size() == 1) printWaiting();
}

std::vector<TwinaxFrame> TwinaxPrinterStation::carryOut(const std::vector<uint8_t>& frames)
{
    // A message can queue several commands.  An exception ends it: the
    // commands behind the one that raised it are dropped.
    std::vector<TwinaxFrame> answer;
    std::size_t at = 0;
    const auto operand = [&]() -> uint8_t { return at < frames.size() ? frames[at++] : uint8_t{0}; };
    while (at < frames.size()) {
        const uint8_t command = frames[at++];
        commandCounts_[command]++;
        if (isPoll(command)) return answerPoll((command & 0x20) != 0);
        if (command == Line::kReset) {
            powerOnState();
            return answer;
        }
        if (command == Line::kEndOfQueue) continue;
        // With an exception only what clears it is carried out: Set Mode for
        // power-on, Write Control Data for the others.
        if (exception_ == kExceptionPowerOn && command != Line::kSetMode) return answer;
        if (exception_ != 0 && exception_ != kExceptionPowerOn && command != Line::kWriteControlData) return answer;

        if (command == Line::kReadActivate || command == Line::kWriteActivate) {
            const uint8_t before = armed_;
            armed_ = 0;
            const bool write = command == Line::kWriteActivate;
            if (before == 0 || write != (before == kWriteData)) {
                exception_ = kExceptionInvalidActivate;
                return answer;
            }
            if (write) {
                takeBlock(frames, at);
                return answer;
            }
            // Read Status: no error is outstanding.  Read Device ID: a
            // feature device that is not there answers 00.
            const uint8_t data = before == Line::kReadDeviceId ? deviceId_ : uint8_t{0x00};
            return {TwinaxFrame{data, kTwinaxEndOfMessage}};
        }
        if (armed_ != 0) {
            armed_ = 0;
            exception_ = kExceptionInvalidCommand;
            return answer;
        }
        switch (command) {
        case Line::kSetMode:
            mode_ = operand();
            modeSet_ = true;
            exception_ = 0;
            break;
        case Line::kWriteControlData:
            if ((operand() & kResetException) != 0) exception_ = 0;
            break;
        case Line::kClear:
            waiting_.clear();
            output_.cleared();
            break;
        case kWriteData:
        case kReadStatus:
            armed_ = command;
            break;
        default:
            if ((command & kCommandMask) != Line::kReadDeviceId) {
                exception_ = kExceptionInvalidCommand;
                return answer;
            }
            armed_ = command;
            break;
        }
    }
    return answer;
}

const char* TwinaxPrinterStation::commandName(uint8_t command)
{
    if (command == kWriteData) return "write data";
    if (command == kReadStatus) return "read status";
    return Line::commandName(command);
}

std::string TwinaxPrinterStation::messageText(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer)
{
    return Line::messageText(sent, answer, sent.empty() ? "" : commandName(sent[0]));
}

std::string TwinaxPrinterStation::statusText() const
{
    long long messages = 0;
    for (const auto& [code, n] : commandCounts_) messages += n;
    return fmt::format("twinax printer station {}: {} id {:02X} {} {} exception {} status {:02X}; {} messages, {} polls, "
                       "{} blocks printed, {} bytes, {} blocks waiting",
                       address_, powered_ ? "on" : "off", deviceId_, output_.ready() && waiting_.empty() ? "ready" : "not ready",
                       modeSet_ ? "mode set" : "no mode", exception_,
                       printerStatus(), messages, polls_, blocks_, bytes_, waiting_.size());
}

}  // namespace sim36::processors::microcode
