#include "Devices/TwinaxWorkstation.h"

#include <algorithm>

#include <fmt/format.h>

#include "Devices/TextKeys.h"

namespace sim36::devices {

TwinaxWorkstation::TwinaxWorkstation(const configuration::StationConfig& cfg, bool declared,
                                     host::WorkstationBackend& backend, monitor::Tracer& trace,
                                     std::function<void()> doorbell)
    : VirtualWorkstation(cfg, backend, trace), declared_(declared), doorbell_(std::move(doorbell))
{
    editTextScreen(screen_, deviceDisplay());
}

// ---- the controller's side ------------------------------------------------------

uint64_t TwinaxWorkstation::generation() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return generation_;
}

TwinaxWorkstation::Picture TwinaxWorkstation::picture(uint64_t& generation, bool& alarm)
{
    std::lock_guard<std::mutex> lock(gate_);
    Picture p;
    p.wide = screen_.wide();
    p.cells = screen_.cells();
    if (screen_.inError())
        for (int n = 0; n < screen_.size(); n++) p.cells[static_cast<std::size_t>(n)] = screen_.shown(n);
    p.cursor = screen_.cursor();
    p.inhibited = screen_.inhibited();
    p.inserting = screen_.inserting();
    p.error = screen_.inError();
    p.messageWaiting = screen_.messageWaiting();
    alarm = screen_.takeAlarm();
    generation = generation_;
    return p;
}

void TwinaxWorkstation::found(uint8_t keyboardId)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        online_ = true;
        keyboardId_ = keyboardId;
        screen_.setKeyboard(keyboardId);
        // The console is part of the machine: SSP hears of it when it is
        // configured, not when somebody plugs in a terminal.
        if (!isConsole()) attention_ = true;
    }
    doorbell_();
}

void TwinaxWorkstation::lost()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!online_) return;
        online_ = false;
        if (isConsole()) return;
        attention_ = false;
        powerOffPending_ = true;
    }
    doorbell_();
}

void TwinaxWorkstation::key(uint8_t scanCode)
{
    bool ring;
    {
        std::lock_guard<std::mutex> lock(gate_);
        screen_.key(scanCode);
        changed();
        ring = attention_;
    }
    if (ring) doorbell_();
}

void TwinaxWorkstation::changed()
{
    generation_++;
    if (std::optional<TwinaxScreen::Input> in = screen_.takeInput()) {
        answer_ = std::move(in);
        statusTaken_ = false;
        attention_ = true;
    }
    if (screen_.requestPending()) attention_ = true;
}

std::string TwinaxWorkstation::statusText() const
{
    std::lock_guard<std::mutex> lock(gate_);
    if (!online_) return "no answer";
    return fmt::format("display, keyboard {:02X}, {}x{}{}", keyboardId_, screen_.rows(), screen_.cols(),
                       screen_.inhibited() ? ", input inhibited" : "");
}

bool TwinaxWorkstation::answering() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return online_;
}

// ---- the station -------------------------------------------------------------------

bool TwinaxWorkstation::attached() const
{
    if (isConsole()) return true;
    std::lock_guard<std::mutex> lock(gate_);
    return online_;
}

bool TwinaxWorkstation::takeAttentionPending()
{
    std::lock_guard<std::mutex> lock(gate_);
    return std::exchange(attention_, false);
}

bool TwinaxWorkstation::attentionPending() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return attention_;
}

bool TwinaxWorkstation::takePowerOffPending()
{
    std::lock_guard<std::mutex> lock(gate_);
    return std::exchange(powerOffPending_, false);
}

bool TwinaxWorkstation::powerOffPending() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return powerOffPending_;
}

bool TwinaxWorkstation::hostEventPending() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return attention_ || powerOffPending_ || screen_.requestPending();
}

void TwinaxWorkstation::forgetInput()
{
    setInvite(0);
    retained_.reset();
    retainedMode_ = 0;
    saveAnswers_.clear();
    readAnswers_.clear();
    savedImages_.clear();
    std::lock_guard<std::mutex> lock(gate_);
    answer_.reset();
    statusTaken_ = false;
    screen_.reset();
    generation_++;
}

void TwinaxWorkstation::powerOff()
{
    forgetInput();
    wake();
    trace().ws("station {}: powered off; invite, read mode and input discarded", id());
}

void TwinaxWorkstation::powerOn()
{
    VirtualWorkstation::powerOn();
    forgetInput();
    bool ring;
    {
        std::lock_guard<std::mutex> lock(gate_);
        powerOffPending_ = false;
        // As found() reports a display that answers.
        ring = attention_ = online_ && !isConsole();
    }
    wake();
    if (ring) doorbell_();
}

void TwinaxWorkstation::endSession(const std::string& why)
{
    forgetInput();
    const uint8_t clear[] = {0x04, 0x40};
    {
        std::lock_guard<std::mutex> lock(gate_);
        deviceDisplay().apply(clear, 0, 2);
    }
    wake();
    trace().ws("station {}: session ended ({})", id(), why);
}

bool TwinaxWorkstation::output(const uint8_t* data, int offset, int length, bool withInvite)
{
    noteOutput(data + offset, length);
    selectReadMode(data, offset, length);
    {
        // Keys change the decoded display too.
        std::lock_guard<std::mutex> lock(gate_);
        deviceDisplay().apply(data, offset, length);
        screen_.apply(data + offset, length);
        showTextScreen(screen_, deviceDisplay());
        changed();
    }
    trace().ws("station {}: {}, {} bytes", id(), withInvite ? "put with invite" : "put", length);
    if (withInvite) return invite();
    wake();
    return attached();
}

bool TwinaxWorkstation::beginRead(uint8_t mode)
{
    setInvite(mode);
    bool ring;
    {
        std::lock_guard<std::mutex> lock(gate_);
        screen_.beginRead();
        changed();
        ring = attention_;
    }
    wake();
    if (ring) doorbell_();
    return attached();
}

bool TwinaxWorkstation::invite()
{
    return beginRead(inviteReadMode() == PutWithInviteReadMode::StructuredField21 ? 0x21 : 0x20);
}

bool TwinaxWorkstation::cancelInvite()
{
    setInvite(0);
    retainedMode_ = 0;
    {
        std::lock_guard<std::mutex> lock(gate_);
        screen_.cancelRead();
        generation_++;
    }
    wake();
    trace().ws("station {}: invite cancelled", id());
    return attached();
}

bool TwinaxWorkstation::resumeSavedReadMode(uint8_t mode)
{
    if (mode != 1 && mode != 0x20 && mode != 0x21) return false;
    return beginRead(mode);
}

bool TwinaxWorkstation::messageWaiting() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return screen_.messageWaiting();
}

bool TwinaxWorkstation::setMessageWaiting(bool on)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        screen_.setMessageWaiting(on);
        generation_++;
    }
    wake();
    trace().ws("{}: message-waiting indicator {}", id(), on ? "ON" : "OFF");
    return attached();
}

// ---- input ---------------------------------------------------------------------------
//
// An AID that answers a read is known to the guest in two steps: its cursor
// and AID as status, then its fields when a read asks for them.  Between
// the two it is the display's retained input.

bool TwinaxWorkstation::copyRetainedDeviceInput(std::vector<uint8_t>& copy) const
{
    if (!retained_) return false;
    copy = retained_->modified;
    return true;
}

int TwinaxWorkstation::pendingWireInput() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return answer_ ? 1 : 0;
}

bool TwinaxWorkstation::inputStatusPending() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return answer_ && !statusTaken_;
}

bool TwinaxWorkstation::pendingInputHasFields() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return answer_ && answer_->hasFields();
}

bool TwinaxWorkstation::tryTakeInputStatus(uint16_t& cursor, uint8_t& aid)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (!answer_ || statusTaken_) return false;
    statusTaken_ = true;
    cursor = static_cast<uint16_t>((answer_->row << 8) | answer_->col);
    aid = answer_->aid;
    return true;
}

bool TwinaxWorkstation::tryCompleteInviteResponse()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!answer_ || !statusTaken_) return false;
        retained_ = std::exchange(answer_, std::nullopt);
    }
    retainedMode_ = activeReadMode();
    setInvite(0);
    trace().ws("station {}: AID {:02X} answers the invite; input retained", id(), retained_->aid);
    return true;
}

// The input the next read is for: a newer answer the guest has been told of
// replaces one it never read.
bool TwinaxWorkstation::takeAnswer(TwinaxScreen::Input& in)
{
    std::lock_guard<std::mutex> lock(gate_);
    if (answer_ && statusTaken_) {
        in = std::move(*answer_);
        answer_.reset();
        retained_.reset();
        retainedMode_ = 0;
        setInvite(0);
    } else if (retained_) {
        in = std::move(*retained_);
        retained_.reset();
        retainedMode_ = 0;
    } else {
        return false;
    }
    countInputRecord();
    return true;
}

bool TwinaxWorkstation::tryTakeInput(std::vector<uint8_t>& stream) { return tryTakeInputFields(0x32, stream); }

bool TwinaxWorkstation::tryTakeInputFields(uint8_t command, std::vector<uint8_t>& stream)
{
    const uint8_t mode = retained_ ? retainedMode_ : activeReadMode();
    TwinaxScreen::Input in;
    if (!takeAnswer(in)) return false;
    host::ConsoleDisplay& image = deviceDisplay();
    std::lock_guard<std::mutex> lock(gate_);
    // DW/36 reads its editor with an ordinary read when Help has ended.
    if (mode == 0x21 || image.textMode()) {
        image.setCursor(in.row, in.col);
        stream = image.buildInput(in.aid);
        image.clearPending();
        return true;
    }
    if (!image.wideScreen()) (void)image.expandModifiedInput(in.modified);
    stream = command == 0x42 ? in.all : in.modified;
    trace().ws("station {}: command {:02X} takes {} bytes of input", id(), command, stream.size());
    return true;
}

bool TwinaxWorkstation::tryTakeRequest(host::WorkstationRecordFlags& request)
{
    std::lock_guard<std::mutex> lock(gate_);
    const TwinaxScreen::Request r = screen_.takeRequest();
    if (r == TwinaxScreen::Request::None) return false;
    request = r == TwinaxScreen::Request::Attention ? host::WorkstationRecordFlags::Attention
                                                    : host::WorkstationRecordFlags::SystemRequest;
    return true;
}

// ---- save, read and restore the screen ----------------------------------------------

bool TwinaxWorkstation::beginSaveScreen()
{
    if (!attached()) return false;
    SavedImage image;
    {
        std::lock_guard<std::mutex> lock(gate_);
        image.body = screen_.save();
        image.display = deviceDisplay().captureState();
    }
    saveAnswers_.push_back(image.body);
    while (savedImages_.size() >= kSavedImages) savedImages_.pop_front();
    savedImages_.push_back(std::move(image));
    doorbell_();
    return true;
}

bool TwinaxWorkstation::tryTakeSaveScreen(std::vector<uint8_t>& body)
{
    if (saveAnswers_.empty()) return false;
    body = std::move(saveAnswers_.front());
    saveAnswers_.pop_front();
    return true;
}

bool TwinaxWorkstation::beginReadScreen()
{
    if (!attached()) return false;
    std::lock_guard<std::mutex> lock(gate_);
    readAnswers_.push_back(screen_.cells());
    return true;
}

bool TwinaxWorkstation::tryTakeReadScreen(std::vector<uint8_t>& image)
{
    if (readAnswers_.empty()) return false;
    image = std::move(readAnswers_.front());
    readAnswers_.pop_front();
    return true;
}

bool TwinaxWorkstation::restoreScreen(const uint8_t* data, int offset, int length)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!screen_.restore(data + offset, length)) return false;
        generation_++;
    }
    const auto same = [&](const SavedImage& s) {
        return static_cast<int>(s.body.size()) == length && std::equal(s.body.begin(), s.body.end(), data + offset);
    };
    const auto kept = std::find_if(savedImages_.rbegin(), savedImages_.rend(), same);
    if (kept != savedImages_.rend()) {
        std::lock_guard<std::mutex> lock(gate_);
        deviceDisplay().restoreState(kept->display);
        showTextScreen(screen_, deviceDisplay());
    }
    wake();
    trace().ws("station {}: restore screen, {} bytes", id(), length);
    return attached();
}

bool TwinaxWorkstation::presentNotice(const std::vector<std::string>& lines)
{
    if (isConsole() || !attached()) return false;
    {
        std::lock_guard<std::mutex> lock(gate_);
        screen_.showLines(lines);
        generation_++;
    }
    wake();
    return true;
}

bool TwinaxWorkstation::restoreCheckpoint(int tub, WorkstationOutputMode mode, PutWithInviteReadMode readMode,
                                          bool inviteOutstanding, uint8_t activeReadMode, long long outputStreams,
                                          long long outputBytes, long long inputRecords,
                                          const std::vector<uint8_t>* lastOutput)
{
    if (activeReadMode != 0 && activeReadMode != 1 && activeReadMode != 0x20 && activeReadMode != 0x21) return false;
    forgetInput();
    restoreCounters(tub, mode, readMode, outputStreams, outputBytes, inputRecords, lastOutput);
    if (inviteOutstanding) setInvite(activeReadMode == 0 ? 0x20 : activeReadMode);
    return true;
}

void TwinaxWorkstation::repaintFromImage()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        const std::vector<uint8_t> image = deviceDisplay().screenImage(inviteOutstanding());
        screen_.apply(image.data(), static_cast<int>(image.size()));
        showTextScreen(screen_, deviceDisplay());
        if (inviteOutstanding()) screen_.beginRead();
        generation_++;
    }
    wake();
}

// ---- the printer ---------------------------------------------------------------------

void TwinaxPrinter::found(uint8_t deviceId)
{
    std::lock_guard<std::mutex> lock(gate_);
    online_ = true;
    deviceId_ = deviceId;
    status_ = 0;
}

void TwinaxPrinter::lost()
{
    std::size_t dropped;
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!online_) return;
        online_ = false;
        dropped = blocks_.size();
        blocks_.clear();
    }
    if (dropped != 0) trace_.ws("printer {}: {} blocks not printed", name_, dropped);
}

void TwinaxPrinter::setStatus(uint8_t status)
{
    std::lock_guard<std::mutex> lock(gate_);
    status_ = status;
}

bool TwinaxPrinter::nextBlock(std::vector<uint8_t>& block) const
{
    std::lock_guard<std::mutex> lock(gate_);
    if (blocks_.empty()) return false;
    block = blocks_.front();
    return true;
}

void TwinaxPrinter::blockSent()
{
    std::lock_guard<std::mutex> lock(gate_);
    if (blocks_.empty()) return;
    bytesSent_ += static_cast<long long>(blocks_.front().size());
    blocks_.pop_front();
}

std::string TwinaxPrinter::statusText() const
{
    std::lock_guard<std::mutex> lock(gate_);
    if (!online_) return "no answer";
    return fmt::format("printer, identification {:02X}, status {:02X}, {} bytes sent, {} blocks waiting", deviceId_,
                       status_, bytesSent_, blocks_.size());
}

std::string TwinaxPrinter::deviceCode() const
{
    std::lock_guard<std::mutex> lock(gate_);
    if (!online_) return {};
    switch (deviceId_ & 0x0F) {
    case 0x0C: return "PG";   // 4214 Model 2
    case 0x0D: return "PD";   // 5219, 3812
    default: return "PB";     // 5256
    }
}

bool TwinaxPrinter::attached() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return online_;
}

bool TwinaxPrinter::sendDataStream(const uint8_t* data, int offset, int length)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!online_) return false;
        const uint8_t* at = data + offset;
        const uint8_t* end = at + length;
        while (at < end) {
            const std::ptrdiff_t n = std::min<std::ptrdiff_t>(end - at, static_cast<std::ptrdiff_t>(kBlock));
            blocks_.emplace_back(at, at + n);
            at += n;
        }
    }
    trace_.ws("printer {}: output data, {} bytes", name_, length);
    if (wake_) wake_();
    return true;
}

}  // namespace sim36::devices
