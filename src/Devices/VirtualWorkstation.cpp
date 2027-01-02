#include "Devices/VirtualWorkstation.h"

#include <algorithm>

#include <fmt/format.h>

#include "Host/DataStream5250.h"
#include "Monitor/CommandRegistry.h"

namespace sim36::devices {

const char* workstationOutputModeName(WorkstationOutputMode mode)
{
    switch (mode) {
        case WorkstationOutputMode::PassThrough: return "PassThrough";
        case WorkstationOutputMode::WtdText: return "WtdText";
        case WorkstationOutputMode::WriteOnlyMessage: return "WriteOnlyMessage";
    }
    return "?";
}

const char* putWithInviteReadModeName(PutWithInviteReadMode mode)
{
    switch (mode) {
        case PutWithInviteReadMode::ReadInputFields20: return "ReadInputFields20";
        case PutWithInviteReadMode::StructuredField21: return "StructuredField21";
    }
    return "?";
}

VirtualWorkstation::VirtualWorkstation(const configuration::StationConfig& cfg, host::WorkstationBackend& backend,
                                       monitor::Tracer& trace)
    : cfg_(cfg), printer_(monitor::equalsIgnoreCase(cfg.role, "printer")), backend_(&backend), trace_(trace)
{
}

VirtualWorkstation::~VirtualWorkstation() = default;

// The output adapter is runtime monitor state, not a process option.
// Pass-through is the ordinary PUT byte flow; the other modes remain
// monitor-selected experiments.
void VirtualWorkstation::setOutputMode(WorkstationOutputMode mode)
{
    outputMode_ = mode;
    trace_.ws("station {}: output mode {}", id(), workstationOutputModeName(mode));
}

void VirtualWorkstation::setInviteReadMode(PutWithInviteReadMode mode)
{
    inviteReadMode_ = mode;
    trace_.ws("station {}: PUT-with-invite read mode {}", id(), putWithInviteReadModeName(mode));
}

bool VirtualWorkstation::copyRetainedDeviceInput(std::vector<uint8_t>& copy) const
{
    if (!hasRetainedInput_) return false;
    copy = retainedDeviceInput_;
    return true;
}

bool VirtualWorkstation::attached() const { return backend_->attached(); }
bool VirtualWorkstation::ready() const { return backend_->ready(); }
bool VirtualWorkstation::takeAttentionPending() { return backend_->takeAttentionPending(); }
bool VirtualWorkstation::attentionPending() const { return backend_->attentionPending(); }
bool VirtualWorkstation::takePowerOffPending() { return backend_->takePowerOffPending(); }
bool VirtualWorkstation::powerOffPending() const { return backend_->powerOffPending(); }
bool VirtualWorkstation::powerCyclePending() const { return backend_->powerCyclePending(); }
bool VirtualWorkstation::hostEventPending() const
{
    return backend_->attentionPending() || backend_->powerOffPending() || backend_->unsolicitedRequestPending();
}

void VirtualWorkstation::powerOn()
{
    static_cast<DisplayDeviceState&>(*this) = DisplayDeviceState();
    backend_->resetForMachine();
}

void VirtualWorkstation::powerOff()
{
    inviteOutstanding_ = false;
    activeReadMode_ = 0;
    hasRetainedInput_ = false;
    retainedDeviceInput_.clear();
    retainedReadMode_ = 0;
    pendingScreenSaveStates_.clear();
    savedDisplayStates_.clear();
    const bool cycled = powerCyclePending();
    backend_->clearForPowerOff();
    trace_.ws("station {}: powered off ({}); invite, read mode and retained input discarded", id(),
              cycled ? "reset" : "client gone");
}

int VirtualWorkstation::listenPort() const { return backend_->port(); }
void VirtualWorkstation::start() { backend_->listen(); }

// Command hex 21, Output Data: the bytes are forwarded.  The System/36 has
// no RFC 1205 opcode to give, so one is chosen here (compatibility policy):
// a station with an invite outstanding gets Put/Get, which RFC 1205 section
// 3 defines as write-then-read, and one without gets Output Only.
bool VirtualWorkstation::outputData(const uint8_t* dataStream, int offset, int length)
{
    return outputOperation(dataStream, offset, length, false);
}

// PUT-with-invite: raw/rendered output and the read command form one
// display body and one RFC 1205 Put/Get record.
bool VirtualWorkstation::outputDataWithInvite(const uint8_t* dataStream, int offset, int length)
{
    return outputOperation(dataStream, offset, length, true);
}

bool VirtualWorkstation::outputOperation(const uint8_t* dataStream, int offset, int length, bool withInvite)
{
    noteOutput(dataStream + offset, length);
    selectReadMode(dataStream, offset, length);

    std::vector<uint8_t> wrapped;
    const uint8_t* wire = dataStream;
    int wireOffset = offset, wireLength = length;
    if (outputMode_ == WorkstationOutputMode::WriteOnlyMessage) {
        wrapped = wrapAsWriteOnlyMessage(dataStream, offset, length);
        wire = wrapped.data();
        wireOffset = 0;
        wireLength = static_cast<int>(wrapped.size());
        trace_.ws("station {}: write-only-message renderer: {} WSDM bytes as {} 5250 bytes",
                  id(), length, wireLength);
    } else if (outputMode_ == WorkstationOutputMode::WtdText && !looksLike5250DataStream(dataStream, offset, length)) {
        wrapped = wrapWsdmTextAs5250(dataStream, offset, length);
        wire = wrapped.data();
        wireOffset = 0;
        wireLength = static_cast<int>(wrapped.size());
        trace_.ws("station {}: WSDM text adapter wrapped {} raw bytes as a {}-byte 5250 Write To Display",
                  id(), length, wireLength);
    }

    std::vector<uint8_t> atomic;
    if (withInvite) {
        const bool structured = inviteReadMode_ == PutWithInviteReadMode::StructuredField21;
        const std::vector<uint8_t> suffix = structured
                                                ? std::vector<uint8_t>{0x04, 0xF3, 0x00, 0x08, 0xD9, 0x32, 0x00, 0x80, 0x00, 0x00}
                                                : std::vector<uint8_t>{0x04, 0x52, 0x00, 0x00};
        atomic.assign(wire + wireOffset, wire + wireOffset + wireLength);
        atomic.insert(atomic.end(), suffix.begin(), suffix.end());
        wire = atomic.data();
        wireOffset = 0;
        wireLength = static_cast<int>(atomic.size());
        inviteOutstanding_ = true;
        activeReadMode_ = structured ? static_cast<uint8_t>(0x21) : static_cast<uint8_t>(0x20);
        trace_.ws("station {}: appended operation {} read command ({} bytes)", id(),
                  structured ? "0x21" : "0x20", suffix.size());
    }

    deviceDisplay_.apply(wire, wireOffset, wireLength);

    trace_.ws("station {}: {}, {} source bytes{}", id(), withInvite ? "atomic put with invite" : "put", length,
              wireLength == length ? std::string() : fmt::format(" -> {} wire bytes", wireLength));
    return backend_->sendPut(wire, wireOffset, wireLength, withInvite);
}

void VirtualWorkstation::noteOutput(const uint8_t* data, int length)
{
    outputDataStreams_++;
    outputDataBytes_ += length;
    lastOutputDataStream_.assign(data, data + length);
    hasLastOutput_ = true;
}

void VirtualWorkstation::selectReadMode(const uint8_t* dataStream, int offset, int length)
{
    // SC30-3533: D9/34 enters WP mode. In that mode the matching input
    // operation is D9/32 READ TEXT SCREEN, not READ MDT/READ INPUT FIELDS.
    // WRITE TO DISPLAY is DP-only and therefore marks the inverse mode
    // transition. The structured fields themselves remain terminal-owned
    // and cross this seam byte-for-byte.
    if (containsTextAssistFormat(dataStream, offset, length)) {
        inviteReadMode_ = PutWithInviteReadMode::StructuredField21;
        trace_.ws("station {}: D934 DEFINE TEXT SCREEN FORMAT selected Controller Text Assist read mode D932", id());
    } else if (containsWriteToDisplay(dataStream, offset, length)) {
        inviteReadMode_ = PutWithInviteReadMode::ReadInputFields20;
        trace_.ws("station {}: DP-mode WRITE TO DISPLAY selected ordinary read mode 0x20", id());
    }

    // The 5250 display's internal put keeps the display's
    // screen size from the guest's own buffer: one that begins 04 40 (Clear
    // Unit) sets the display object's +0x110 to 0, one that begins 04 20 (Clear Unit
    // Alternate) sets it to 1.  Nothing else is looked at.  Command 22 and
    // the read status use it (DeviceSet::tryCompletePendingInput).
    if (length > 1 && dataStream[offset] == 0x04) {
        if (dataStream[offset + 1] == 0x40) deviceDisplay_.setWideScreen(false);
        else if (dataStream[offset + 1] == 0x20) deviceDisplay_.setWideScreen(true);
    }
}

// The exact construction of the display's write-only-message renderer for
// its observed ordinary-write arguments 00,04:
//   04 11 00 10 11 00 04 22 [payload] 20
// 04 11 is Write To Display, 11 is Set Buffer Address, and 22/20 are 5250
// display attribute bytes (white and green).  Selecting this mode is a
// negative control rather than a claim about the default contract.
std::vector<uint8_t> VirtualWorkstation::wrapAsWriteOnlyMessage(const uint8_t* data, int offset, int length)
{
    std::vector<uint8_t> stream(static_cast<std::size_t>(length) + 9, 0);
    const uint8_t prefix[] = {0x04, 0x11, 0x00, 0x10, 0x11, 0x00, 0x04, 0x22};
    std::copy(prefix, prefix + 8, stream.begin());
    std::copy(data + offset, data + offset + length, stream.begin() + 8);
    stream[stream.size() - 1] = 0x20;
    return stream;
}

// Conservative recognition: the guest's normal 5250 stream starts with ESC
// Clear Unit or ESC Write To Display.
bool VirtualWorkstation::looksLike5250DataStream(const uint8_t* data, int offset, int length)
{
    return length >= 2 && data[offset] == 0x04 &&
           (data[offset + 1] == 0x40 || data[offset + 1] == 0x11 || data[offset + 1] == 0xF3);
}

// Both questions are asked of the shared 5250 tokenizer, which takes every
// command and order by its own length: an SBA to row 4 (`11 04 11`), an IC
// (`13 04 11`), a Roll's operands or a structured field's payload can never
// be mistaken for an ESC command.
bool VirtualWorkstation::containsTextAssistFormat(const uint8_t* data, int offset, int length)
{
    host::ds5250::Tokenizer tokens(data, offset, offset + length);
    host::ds5250::Token t;
    while (tokens.next(t)) {
        if (t.kind != host::ds5250::Kind::Command || t.code != host::ds5250::kWriteStructuredField) continue;
        // WSF consists of consecutive LL/C/T fields; only a field's own
        // class/type bytes say D934, never a coincidence in its data.
        for (const auto& field : t.structuredFields)
            if (field.second - field.first >= 4 && data[field.first + 2] == 0xD9 && data[field.first + 3] == 0x34)
                return true;
    }
    return false;
}

bool VirtualWorkstation::containsWriteToDisplay(const uint8_t* data, int offset, int length)
{
    host::ds5250::Tokenizer tokens(data, offset, offset + length);
    host::ds5250::Token t;
    while (tokens.next(t))
        if (t.kind == host::ds5250::Kind::Command && t.code == host::ds5250::kWriteToDisplay) return true;
    return false;
}

// Standalone compatibility adapter for the raw fixed-width character
// buffers observed at the WSDM seam.  It does not invent fields,
// attributes, AID handling, or sign-on content: bytes are laid out in
// 80-column rows using SBA orders, and bytes below EBCDIC space are treated
// as blanks so raw control/NUL bytes cannot become accidental 5250 orders.
std::vector<uint8_t> VirtualWorkstation::wrapWsdmTextAs5250(const uint8_t* data, int offset, int length)
{
    constexpr int kColumns = 80, kRows = 24;
    int count = std::min(length, kColumns * kRows);
    std::vector<uint8_t> stream;
    stream.reserve(static_cast<std::size_t>(count) + 4 + kRows * 3);
    stream.push_back(0x04); stream.push_back(0x40);   // ESC, Clear Unit
    stream.push_back(0x04); stream.push_back(0x11);   // ESC, Write To Display
    stream.push_back(0x00); stream.push_back(0x00);   // CC1/CC2: no invented input mode
    for (int at = 0, row = 1; at < count && row <= kRows; row++) {
        stream.push_back(0x11);                       // Set Buffer Address
        stream.push_back(static_cast<uint8_t>(row));
        stream.push_back(0x01);
        int take = std::min(kColumns, count - at);
        for (int i = 0; i < take; i++) {
            uint8_t b = data[offset + at + i];
            stream.push_back(b < 0x40 ? static_cast<uint8_t>(0x40) : b);
        }
        at += take;
    }
    return stream;
}

// Command hex FF, Invite. SSP invites a station and waits for it to have
// something to say.  RFC 1205 Invite reverses transport flow but does not
// establish a terminal read operation; send the matching DP/WP read command
// in a Put/Get so strict clients enable the appropriate input path.
bool VirtualWorkstation::invite()
{
    inviteOutstanding_ = true;
    if (inviteReadMode_ == PutWithInviteReadMode::StructuredField21) {
        activeReadMode_ = 0x21;
        trace_.ws("station {}: invited with D932 READ TEXT SCREEN", id());
        return backend_->sendSavedReadMode(0x21);
    }
    activeReadMode_ = 0x20;
    trace_.ws("station {}: invited with READ MDT FIELDS", id());
    return backend_->sendSavedReadMode(0x20);
}

// Withdraw an invite.  RFC 1205 section 4.2: the server sends Cancel Invite
// "when it needs to reverse the normal flow direction".
bool VirtualWorkstation::messageWaiting() const { return backend_->messageWaiting(); }

bool VirtualWorkstation::setMessageWaiting(bool on)
{
    trace_.ws("{}: message-waiting indicator {}", id(), on ? "ON" : "OFF");
    return backend_->setMessageWaiting(on);
}

bool VirtualWorkstation::cancelInvite()
{
    inviteOutstanding_ = false;
    activeReadMode_ = 0;
    retainedReadMode_ = 0;
    trace_.ws("station {}: invite cancelled", id());
    return backend_->setInputEnabled(false);
}

// Take the next TN5250 body, if any: the retained device record first,
// otherwise the transport's.
bool VirtualWorkstation::tryTakeInput(std::vector<uint8_t>& stream)
{
    // The display keeps one input state.  A later terminal response whose
    // cursor/AID status has already been reported replaced it: an unread
    // record retained from an earlier invite (SSP took that AID and never
    // read its fields) is not the answer to this read.
    if (hasRetainedInput_ && backend_->pendingInput() > 0 && !backend_->inputStatusPending()) {
        trace_.ws("station {}: unread retained device input ({} bytes) superseded by a later response", id(),
                  retainedDeviceInput_.size());
        retainedDeviceInput_.clear();
        hasRetainedInput_ = false;
        retainedReadMode_ = 0;
    }
    if (hasRetainedInput_) {
        stream = std::move(retainedDeviceInput_);
        retainedDeviceInput_.clear();
        hasRetainedInput_ = false;
        retainedReadMode_ = 0;
        inputRecords_++;
        trace_.ws("station {}: retained device input consumed, {} bytes", id(), stream.size());
        return true;
    }
    if (!backend_->tryTakeInput(stream)) return false;
    deviceDisplay_.takeTextInput(stream);
    inputRecords_++;
    inviteOutstanding_ = false;
    activeReadMode_ = 0;
    trace_.ws("station {}: input, {} bytes", id(), stream.size());
    return true;
}

// Consume one retained terminal response and construct the guest-visible
// result for the SSP work station read command.
bool VirtualWorkstation::tryTakeInputFields(uint8_t command, std::vector<uint8_t>& stream)
{
    const uint8_t responseMode = hasRetainedInput_ ? retainedReadMode_ : activeReadMode_;
    // A wire record that superseded the one whose AID the guest was told
    // about is not this read's answer until its own status has been reported.
    if (!hasRetainedInput_ && backend_->inputStatusPending()) return false;
    if (!tryTakeInput(stream)) return false;
    retainedReadMode_ = 0;
    if (command == 0x22 && responseMode != 0x21) {
        // Command 22, Read modified fields: the 5250 display's
        // read-input-fields action has the display answer a 5250 Read
        // Modified Immediate Alternate (04 83, through its read-immediate operation), so the record is
        // cursor, AID and SBA + data per modified field.  The keyboard has
        // been locked since the AID this record carries, so its fields are
        // what that read returns.  The cursor/SBA conversion is the
        // controller's, in DeviceSet.
        int wireLength = static_cast<int>(stream.size());
        stream = deviceDisplay_.modifiedFieldsResponse(stream);
        trace_.ws("station {}: command 22 device record {} wire bytes -> {} cursor/AID + SBA/modified-field bytes",
                  id(), wireLength, stream.size());
    } else if (command == 0x42 && responseMode != 0x21) {
        int wireLength = static_cast<int>(stream.size());
        stream = deviceDisplay_.expandModifiedInput(stream);
        trace_.ws("station {}: command 42 device transform {} wire bytes -> {} cursor/AID + input-field bytes",
                  id(), wireLength, stream.size());
    }
    return true;
}

// Expose the real response's cursor/AID status once while retaining the
// record for Read Input Fields.
bool VirtualWorkstation::tryTakeInputStatus(uint16_t& cursor, uint8_t& aid)
{
    return backend_->tryTakeInputStatus(cursor, aid);
}

// The terminal has answered the read command appended to a PUT-with-invite.
// Move exactly one wire response into the display's retained-input slot: the
// device reports its status through the action response first and a later
// Read Input Fields extracts the modified fields.  A subsequent device
// response supersedes unread prior input, matching that single retained
// slot.
bool VirtualWorkstation::tryCompleteInviteResponse()
{
    std::vector<uint8_t> response;
    // A keystroke that arrived after the reported one replaced it on the
    // wire.  Claiming it now would pair its fields with the earlier AID and
    // strand its own attention; it completes the invite once reported.
    if (backend_->inputStatusPending()) return false;
    if (!backend_->tryTakeInput(response)) return false;
    deviceDisplay_.takeTextInput(response);
    bool superseded = hasRetainedInput_;
    retainedDeviceInput_ = std::move(response);
    hasRetainedInput_ = true;
    retainedReadMode_ = activeReadMode_;
    inviteOutstanding_ = false;
    activeReadMode_ = 0;
    trace_.ws("station {}: PUT-with-invite response claimed; invite complete, {} bytes retained{}",
              id(), retainedDeviceInput_.size(), superseded ? "; earlier input superseded" : "");
    return true;
}

bool VirtualWorkstation::pendingInputHasFields() const { return backend_->pendingInputHasFields(); }
bool VirtualWorkstation::inviteResponsePending() const { return backend_->pendingInput() != 0; }
int VirtualWorkstation::pendingWireInput() const { return backend_->pendingInput(); }
bool VirtualWorkstation::inputStatusPending() const { return backend_->inputStatusPending(); }
int VirtualWorkstation::pendingInput() const { return backend_->pendingInput() + (hasRetainedInput_ ? 1 : 0); }

bool VirtualWorkstation::beginSaveScreen()
{
    trace_.ws("station {}: Save Screen request 04/0402", id());
    pendingScreenSaveStates_.push_back(deviceDisplay_.captureState());
    if (backend_->sendSaveScreen()) return true;
    pendingScreenSaveStates_.pop_back();
    return false;
}

bool VirtualWorkstation::tryTakeSaveScreen(std::vector<uint8_t>& body)
{
    host::WorkstationBackend::TypedScreen typed;
    if (!backend_->tryTakeSaveScreen(body, &typed)) return false;
    if (!pendingScreenSaveStates_.empty()) {
        if (!typed.cells.empty() || !typed.now.empty()) {
            host::ConsoleDisplay display(0, false);
            display.restoreState(pendingScreenSaveStates_.front());
            typed.into(display);
            pendingScreenSaveStates_.front() = display.captureState();
        }
        while (static_cast<int>(savedDisplayStates_.size()) >= kSavedDisplayStateLimit) savedDisplayStates_.pop_front();
        savedDisplayStates_.push_back(SavedDisplayState{body, std::move(pendingScreenSaveStates_.front())});
        pendingScreenSaveStates_.pop_front();
    }
    return true;
}
int VirtualWorkstation::pendingSaveScreens() const { return backend_->pendingSaveScreens(); }

bool VirtualWorkstation::beginReadScreen()
{
    trace_.ws("station {}: Read Screen request 08/0462", id());
    return backend_->sendReadScreen();
}

bool VirtualWorkstation::tryTakeReadScreen(std::vector<uint8_t>& image) { return backend_->tryTakeReadScreen(image); }
int VirtualWorkstation::pendingReadScreens() const { return backend_->pendingReadScreens(); }

bool VirtualWorkstation::restoreScreen(const uint8_t* data, int offset, int length)
{
    trace_.ws("station {}: Restore Screen, {} terminal-returned bytes", id(), length);
    if (!backend_->sendRestoreScreen(data, offset, length)) return false;

    auto sameBody = [&](const SavedDisplayState& saved) {
        return static_cast<int>(saved.terminalBody.size()) == length &&
               std::equal(saved.terminalBody.begin(), saved.terminalBody.end(), data + offset);
    };
    auto found = std::find_if(savedDisplayStates_.rbegin(), savedDisplayStates_.rend(), sameBody);
    if (found != savedDisplayStates_.rend()) {
        deviceDisplay_.restoreState(found->display);
        if (backend_->console() != nullptr) backend_->console()->restoreState(found->display);
        trace_.ws("station {}: decoded screen state restored", id());
    } else {
        trace_.ws("station {}: no decoded screen state for this image", id());
    }
    return true;
}

bool VirtualWorkstation::resumeSavedReadMode(uint8_t mode)
{
    if (mode != 1 && mode != 0x20 && mode != 0x21) return false;
    bool sent = backend_->sendSavedReadMode(mode);
    if (sent) {
        inviteOutstanding_ = true;
        activeReadMode_ = mode;
    }
    return sent;
}

void VirtualWorkstation::detach()
{
    backend_->detach();
    inviteOutstanding_ = false;
    activeReadMode_ = 0;
    hasRetainedInput_ = false;
    retainedDeviceInput_.clear();
    retainedReadMode_ = 0;
    pendingScreenSaveStates_.clear();
    savedDisplayStates_.clear();
}

bool VirtualWorkstation::restoreCheckpoint(int tub, WorkstationOutputMode mode, PutWithInviteReadMode readMode,
                                           bool inviteOutstanding, uint8_t activeReadMode, long long outputStreams,
                                           long long outputBytes, long long inputRecords,
                                           const std::vector<uint8_t>* lastOutput)
{
    if (activeReadMode != 0 && activeReadMode != 1 && activeReadMode != 0x20 && activeReadMode != 0x21) return false;
    restoreCounters(tub, mode, readMode, outputStreams, outputBytes, inputRecords, lastOutput);
    inviteOutstanding_ = inviteOutstanding;
    activeReadMode_ = inviteOutstanding ? activeReadMode : static_cast<uint8_t>(0);
    hasRetainedInput_ = false;
    retainedDeviceInput_.clear();
    retainedReadMode_ = 0;
    pendingScreenSaveStates_.clear();
    savedDisplayStates_.clear();
    if (inviteOutstanding && activeReadMode_ == 0x21)
        backend_->sendSavedReadMode(0x21);
    else
        backend_->setInputEnabled(inviteOutstanding);
    return true;
}

void VirtualWorkstation::restoreCounters(int tub, WorkstationOutputMode mode, PutWithInviteReadMode readMode,
                                         long long outputStreams, long long outputBytes, long long inputRecords,
                                         const std::vector<uint8_t>* lastOutput)
{
    tubAddress = tub;
    outputMode_ = mode;
    inviteReadMode_ = readMode;
    outputDataStreams_ = outputStreams;
    outputDataBytes_ = outputBytes;
    inputRecords_ = inputRecords;
    hasLastOutput_ = lastOutput != nullptr;
    lastOutputDataStream_ = lastOutput != nullptr ? *lastOutput : std::vector<uint8_t>();
}

bool VirtualWorkstation::tryTakeRequest(host::WorkstationRecordFlags& request)
{
    return backend_->tryTakeUnsolicitedRequest(request);
}

bool VirtualWorkstation::presentNotice(const std::vector<std::string>& lines) { return backend_->presentHostNotice(lines); }
void VirtualWorkstation::endSession(const std::string& why) { backend_->endSession(why); }

}  // namespace sim36::devices
