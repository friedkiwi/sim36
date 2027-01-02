#include "Processors/Microcode/TwinaxDisplayStation.h"

#include <cctype>

#include <fmt/format.h>

#include "Storage/Ebcdic.h"

namespace sim36::processors::microcode {

namespace {

// The keyboard: the 122-key typewriter keyboard the station reports with
// keyboard ID 02, in the code set an IBM InfoWindow 3477 sends for it on the
// cable (observed under em34xx, docs/hardware-csp.md section 18.3).  One code
// a key position: the digit row 31-3C (1 to 9, 0, hyphen, equals), the Q row
// from 21, the A row from 11, the Z row from 01, the space bar 0F.  Letters
// go unshifted whatever their case: the controller decides their case.  The
// characters are code page 500's: a US client's cent sign and exclamation
// point are [ and ] here.
struct KeyCode {
    char ch;
    uint8_t code;
};

constexpr KeyCode kKeys[] = {
    {'1', 0x31}, {'2', 0x32}, {'3', 0x33}, {'4', 0x34}, {'5', 0x35}, {'6', 0x36}, {'7', 0x37},
    {'8', 0x38}, {'9', 0x39}, {'0', 0x3A}, {'-', 0x3B}, {'=', 0x3C},
    {'q', 0x21}, {'w', 0x22}, {'e', 0x23}, {'r', 0x24}, {'t', 0x25}, {'y', 0x26}, {'u', 0x27},
    {'i', 0x28}, {'o', 0x29}, {'p', 0x2A},
    {'a', 0x11}, {'s', 0x12}, {'d', 0x13}, {'f', 0x14}, {'g', 0x15}, {'h', 0x16}, {'j', 0x17},
    {'k', 0x18}, {'l', 0x19}, {';', 0x1A}, {'\'', 0x1B},
    {'z', 0x01}, {'x', 0x02}, {'c', 0x03}, {'v', 0x04}, {'b', 0x05}, {'n', 0x06}, {'m', 0x07},
    {',', 0x08}, {'.', 0x09}, {'/', 0x0A},
    {'<', 0x0E}, {'[', 0x2B}, {'\\', 0x2C}, {'{', 0x1C},
    {' ', 0x0F},
};

// The characters in upper shift, as IBM's controller code echoes them for
// keyboard 02 (the US keyboard); Shift goes around the key.
constexpr KeyCode kShiftedKeys[] = {
    {'!', 0x31}, {'@', 0x32}, {'#', 0x33}, {'$', 0x34}, {'%', 0x35}, {'&', 0x37}, {'*', 0x38},
    {'(', 0x39}, {')', 0x3A}, {'_', 0x3B}, {'+', 0x3C}, {':', 0x1A}, {'"', 0x1B}, {'?', 0x0A},
    {'>', 0x0E}, {']', 0x2B}, {'}', 0x1C},
};

// The named keys: what each sends, and the 5250 AID a TN5250 client reports
// for it (0: none, the client keeps the key to itself).  A key the keyboard
// reaches in upper shift is sent with Shift around it, as the terminal
// does; the command keys are CMD (6F) and a digit-row key.
struct NamedKey {
    std::string name;
    std::vector<uint8_t> codes;
    uint8_t aid;
};

const std::vector<NamedKey>& namedKeys()
{
    using S = TwinaxDisplayStation;
    static const std::vector<NamedKey> keys = [] {
        std::vector<NamedKey> k = {
            {"enter", {0x68}, 0xF1},
            {"space", {0x0F}, 0},
            {"fieldexit", {0x2D}, 0},
            {"fieldplus", {0x4D}, 0},
            {"fieldminus", {0x4E}, 0},
            {"tab", {0x20}, 0},
            {"backtab", {0x4B}, 0},
            {"backspace", {0x3D}, 0},
            {"reset", {0x7E}, 0},
            {"attn", {0x7C}, 0},
            {"sysreq", {S::kShiftMake, 0x7C, S::kShiftBreak}, 0},
            {"help", {0x7D}, 0xF3},
            {"print", {0x6E}, 0xF6},
            {"dup", {0x4C}, 0},
            {"erinp", {0x67}, 0},
            {"newline", {0x0C}, 0},
            {"insert", {0x6C}, 0},
            {"delete", {S::kShiftMake, 0x6C, S::kShiftBreak}, 0},
            {"up", {0x71}, 0},
            {"down", {0x70}, 0},
            {"left", {0x72}, 0},
            {"right", {0x73}, 0},
            {"rollup", {S::kShiftMake, 0x71, S::kShiftBreak}, 0xF5},
            {"rolldown", {S::kShiftMake, 0x70, S::kShiftBreak}, 0xF4},
            {"clear", {S::kShiftMake, S::kCommandPrefix, 0x3D, S::kShiftBreak}, 0xBD},
        };
        for (int n = 1; n <= 24; n++) {
            const uint8_t digit = static_cast<uint8_t>(0x30 + (n - 1) % 12 + 1);
            NamedKey key{fmt::format("pf{}", n), {}, static_cast<uint8_t>(n <= 12 ? 0x30 + n : 0xB0 + n - 12)};
            // Upper shift for PF13-PF24.
            if (n > 12) key.codes.push_back(S::kShiftMake);
            key.codes.push_back(S::kCommandPrefix);
            key.codes.push_back(digit);
            if (n > 12) key.codes.push_back(S::kShiftBreak);
            k.push_back(key);
        }
        return k;
    }();
    return keys;
}

// Other spellings of the named keys.
struct Alias {
    const char* alias;
    const char* name;
};

constexpr Alias kAliases[] = {
    {"fieldadvance", "tab"}, {"erase", "erinp"}, {"eraseinput", "erinp"}, {"attention", "attn"},
    {"systemrequest", "sysreq"}, {"field+", "fieldplus"}, {"field-", "fieldminus"},
};

std::string lower(const std::string& s)
{
    std::string out;
    for (char c : s) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

TwinaxDisplayStation::TwinaxDisplayStation(uint8_t address) : address_(static_cast<uint8_t>(address & 7))
{
    resetLogic();
}

void TwinaxDisplayStation::resetLogic()
{
    addressCounter_ = referenceCounter_ = cursor_ = 0;
    control_ = 0;
    indicators_ = 0;
    mode_ = 0;
    modeSet_ = false;
    busyPolls_ = 0;
    lastWrite_ = 0;
    exception_ = kExceptionPowerOn;
    responseLevel_ = false;
    alternate_ = false;
    lastKey_ = 0;
    resetPending_ = false;
    readQueue_.clear();
    {
        std::lock_guard<std::mutex> lock(keyGate_);
        keys_.clear();
    }
    touch();
}

void TwinaxDisplayStation::powerOnState()
{
    // A display switched on starts with an empty buffer.
    buffer_.fill(0x00);
    messageLine_.fill(0x00);
    wide_.fill(0x00);
    resetLogic();
    quietCount_ = -1;
    silentChecks_ = 0;
    polledSinceCheck_ = false;
    lineResetAfterAnswer_ = false;
}

void TwinaxDisplayStation::setPower(bool on)
{
    if (on && !powered_) {
        powerOnState();
        silentChecks_ = kPowerOnSilentChecks;
    }
    powered_ = on;
    touch();
}

void TwinaxDisplayStation::notePolled() { polledSinceCheck_ = true; }

void TwinaxDisplayStation::lineReset()
{
    // What the display does when its controller has gone quiet, and on a
    // Reset command: power-on status and an empty screen, and for a while
    // it answers nothing at all.
    powerOnState();
    silentChecks_ = kSilentChecks;
    quietResets_++;
    touch();
}

void TwinaxDisplayStation::lineCheck()
{
    // Every check period: while silent, count the silence down.  Otherwise
    // a poll since the last check sets the count of quiet checks allowed;
    // a check with no poll takes one off; a check with none left resets
    // the display, unless it already shows power-on status.  Before the
    // first poll there is no count, and nothing happens.
    if (silentChecks_ > 0) {
        silentChecks_--;
        polledSinceCheck_ = false;
        return;
    }
    if (polledSinceCheck_)
        quietCount_ = kQuietChecks;
    else if (quietCount_ > 0)
        quietCount_--;
    else if (quietCount_ == 0 && exception_ != kExceptionPowerOn)
        lineReset();
    polledSinceCheck_ = false;
}

void TwinaxDisplayStation::lineTime(uint64_t now)
{
    if (now > lineNow_) lineNow_ = now;
    if (observer_ != nullptr) observer_->lineTold(*this);
    if (nextCheck_ == 0) nextCheck_ = (lineNow_ / kLineCheckPeriod + 1) * kLineCheckPeriod;
    while (lineNow_ >= nextCheck_) {
        nextCheck_ += kLineCheckPeriod;
        if (powered_) lineCheck();
    }
}

uint16_t TwinaxDisplayStation::wrap(int position) const
{
    const int ps = presentationSpace();
    return static_cast<uint16_t>(((position % ps) + ps) % ps);
}

uint8_t& TwinaxDisplayStation::at(int position)
{
    if (position < kCells) return buffer_[static_cast<std::size_t>(position)];
    if (position < kPresentationSpace) return messageLine_[static_cast<std::size_t>(position - kCells)];
    return wide_[static_cast<std::size_t>(position - kPresentationSpace)];
}

uint8_t TwinaxDisplayStation::at(int position) const
{
    if (position < kCells) return buffer_[static_cast<std::size_t>(position)];
    if (position < kPresentationSpace) return messageLine_[static_cast<std::size_t>(position - kCells)];
    return wide_[static_cast<std::size_t>(position - kPresentationSpace)];
}

uint16_t TwinaxDisplayStation::operand16(const std::vector<uint8_t>& f, std::size_t at)
{
    if (f.size() < at + 2) return 0;
    return static_cast<uint16_t>((f[at] << 8) | f[at + 1]);
}

void TwinaxDisplayStation::writeAt(uint16_t& counter, uint8_t value)
{
    // A write that runs past the end of the presentation space stops there
    // with exception 0A; the counter stays one past the last position and
    // nothing wraps to the top.
    if (counter >= presentationSpace()) {
        exception_ = kExceptionOverrun;
        return;
    }
    at(counter) = value;
    counter = static_cast<uint16_t>(counter + 1);
}

void TwinaxDisplayStation::queueRead(int from, int to)
{
    for (int p = from; p <= to && p < presentationSpace(); p++) readQueue_.push_back(at(p));
}

uint8_t TwinaxDisplayStation::pollStatus() const
{
    uint8_t s = static_cast<uint8_t>((exception_ & 7) << 1);
    if (responseLevel_) s |= kStatusResponseLevel;
    if (alternate_) s |= kStatusAlternate;
    if (exception_ == 0 && pendingKeys() > 0) s |= kStatusOutstanding;
    return s;
}

std::vector<TwinaxFrame> TwinaxDisplayStation::answerPoll(bool acknowledge)
{
    polls_++;
    notePolled();
    if (observer_ != nullptr) observer_->polled(*this);
    const bool busy = busyPolls_ > 0;
    if (busy) busyPolls_--;
    // A poll with the acknowledge bit confirms the last answer, and this
    // answer is a new one: the response level changes, and it carries the
    // next key, or 00 with none.  A poll without it means the controller
    // did not take the last answer: this one repeats its key at the same
    // level, so a key is never lost to an answer the controller set aside.
    // A new key waits while the station is busy storing a Write Activate's
    // data (that answer sees busy) and while the exception status is not 0.
    if (acknowledge) {
        uint8_t key = 0;
        if (exception_ == 0 && !busy) {
            std::lock_guard<std::mutex> lock(keyGate_);
            if (!keys_.empty()) {
                key = keys_.front();
                keys_.pop_front();
            }
        }
        if (key != 0) keysDelivered_++;
        lastKey_ = key;
        responseLevel_ = !responseLevel_;
    }
    uint8_t status = pollStatus();
    if (lastKey_ != 0) status |= kStatusOutstanding;
    if (busy || resetPending_) status |= kStatusBusy;
    // Bit 20 changes with every poll answer, repeated or new.
    alternate_ = !alternate_;
    // Before Set Mode the answer is the status frame alone, with the
    // end-of-message address.  After it every poll answer has two frames:
    // the status, then a data frame with the end-of-message address that
    // carries the key, or 00 with none.
    std::vector<TwinaxFrame> answer;
    if (!modeSet_)
        answer = {TwinaxFrame{status, kTwinaxEndOfMessage}};
    else
        answer = {TwinaxFrame{status, address_}, TwinaxFrame{lastKey_, kTwinaxEndOfMessage}};
    // A Reset command is carried out once the next poll has been answered
    // (busy): the display then goes through the reset it does when its
    // controller goes quiet.
    if (resetPending_) lineResetAfterAnswer_ = true;
    return answer;
}

std::vector<TwinaxFrame> TwinaxDisplayStation::receive(const std::vector<uint8_t>& frames)
{
    // While it recovers from a reset the display takes nothing from the
    // line and answers nothing.
    if (!powered_ || frames.empty() || silentChecks_ > 0) return {};
    std::vector<TwinaxFrame> answer = carryOut(frames);
    if (log_ && (!logEnabled_ || logEnabled_())) log_(frames, answer);
    if (lineResetAfterAnswer_) lineReset();
    return answer;
}

std::string TwinaxDisplayStation::messageText(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer)
{
    return messageText(sent, answer, sent.empty() ? "" : commandName(sent[0]));
}

std::string TwinaxDisplayStation::messageText(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer,
                                              const char* name)
{
    std::string text;
    for (uint8_t b : sent) text += fmt::format("{}{:02X}", text.empty() ? "" : " ", b);
    if (!sent.empty()) text += fmt::format(" ({})", name);
    if (!answer.empty()) {
        text += " ->";
        for (const TwinaxFrame& f : answer) text += fmt::format(" {:02X}@{}", f.data, f.address);
    }
    return text;
}

namespace {

// The operand frames of the commands that can be followed by another in the
// same message (the station's command queue); -1 for the others, which take
// the rest of the message or end it.
int queuedOperands(const std::vector<uint8_t>& frames)
{
    const uint8_t command = frames[0];
    switch (command) {
    case TwinaxDisplayStation::kWriteControlData:
        // Bit 40 of the first byte says a second byte follows.
        return frames.size() > 1 && (frames[1] & 0x40) != 0 ? 2 : 1;
    case TwinaxDisplayStation::kSetMode:
    case TwinaxDisplayStation::kLoadShadowCursor:
    case TwinaxDisplayStation::kWriteControlDataIndicators:
    case TwinaxDisplayStation::kWriteDataLoadCursorIndicators:
        return 1;
    case TwinaxDisplayStation::kLoadAddressCounter:
    case TwinaxDisplayStation::kLoadReferenceCounter:
    case TwinaxDisplayStation::kLoadCursorRegister:
    case TwinaxDisplayStation::kReadFieldImmediate:
        return 2;
    case TwinaxDisplayStation::kClear:
    case TwinaxDisplayStation::kMoveData:
    case TwinaxDisplayStation::kEndOfQueue:
    case TwinaxDisplayStation::kSearchNextAttribute:
    case TwinaxDisplayStation::kSearchNextNull:
        return 0;
    default:
        return -1;
    }
}

}  // namespace

std::vector<TwinaxFrame> TwinaxDisplayStation::carryOut(const std::vector<uint8_t>& frames)
{
    const uint8_t command = frames[0];
    // A message can queue several commands: one with a fixed number of
    // operands is carried out, then the frames after them are the next.
    // A read, a write's data and the commands not listed end the message.
    const int operands = queuedOperands(frames);
    if (operands >= 0 && frames.size() > static_cast<std::size_t>(operands) + 1) {
        const auto split = frames.begin() + operands + 1;
        std::vector<TwinaxFrame> answer = carryOut(std::vector<uint8_t>(frames.begin(), split));
        std::vector<TwinaxFrame> rest = carryOut(std::vector<uint8_t>(split, frames.end()));
        answer.insert(answer.end(), rest.begin(), rest.end());
        return answer;
    }
    commandCounts_[command]++;
    auto byteAt = [&](std::size_t i) -> uint8_t { return i < frames.size() ? frames[i] : 0; };

    switch (command) {
    case kPoll:
        return answerPoll(false);
    case kPollModified:
        // Bit 40 resets a line parity error (none is modelled); otherwise it
        // is answered as a poll.
        return answerPoll(false);
    case kAcknowledge:
    case kAcknowledgeModified:
        return answerPoll(true);
    case kReadActivate: {
        std::vector<TwinaxFrame> out;
        out.reserve(readQueue_.size());
        for (uint8_t b : readQueue_) out.push_back(TwinaxFrame{b, address_});
        // With nothing queued the answer is one 00 data frame.
        if (out.empty()) out.push_back(TwinaxFrame{0x00, address_});
        out.back().address = kTwinaxEndOfMessage;
        readQueue_.clear();
        return out;
    }
    case kWriteActivate:
        // The data for the last write command: written from the address
        // counter on; after Write Data and Load Cursor the cursor follows.
        // The station is busy storing it for the next polls.
        for (std::size_t i = 1; i < frames.size(); i++) writeAt(addressCounter_, frames[i]);
        if (lastWrite_ == kWriteDataLoadCursor) cursor_ = addressCounter_;
        if (frames.size() > 1) busyPolls_ = kStoreBusyPolls;
        touch();
        return {};
    case kEndOfQueue:
    case kResetMagneticStripeReader:
    case kResetLightPen:
        return {};
    case kReset:
        resetPending_ = true;
        return {};
    case kSetMode:
        mode_ = byteAt(1);
        modeSet_ = true;
        exception_ = 0;
        readQueue_.clear();
        return {};
    case kLoadAddressCounter:
        addressCounter_ = wrap(operand16(frames, 1));
        return {};
    case kLoadReferenceCounter:
        referenceCounter_ = wrap(operand16(frames, 1));
        return {};
    case kLoadCursorRegister:
        cursor_ = wrap(operand16(frames, 1));
        touch();
        return {};
    case kClear: {
        // From the address counter to the reference counter, both included;
        // a reference counter behind the address counter clears to the end.
        const int last = referenceCounter_ >= addressCounter_ ? referenceCounter_ : presentationSpace() - 1;
        for (int p = addressCounter_; p <= last && p < presentationSpace(); p++) at(p) = 0x00;
        touch();
        return {};
    }
    case kMoveData: {
        // The byte at the address counter goes to the reference counter;
        // both step towards the cursor register, which ends the source.
        // One byte at a time, each read after the one before was written
        // (a null moved one cell along a range clears it); afterwards both
        // counters are one past the last byte moved, so the address
        // counter is one past the cursor register.  A counter or cursor
        // outside the presentation space (left there by an earlier
        // overrun) refuses the move with exception 0C.  A target range
        // that would run off either end is cut there, with exception 0A;
        // nothing wraps.
        const int ps = presentationSpace();
        if (addressCounter_ >= ps || referenceCounter_ >= ps || cursor_ >= ps) {
            exception_ = kExceptionSearchRange;
            return {};
        }
        const int step = cursor_ >= addressCounter_ ? 1 : -1;
        int count = (cursor_ - addressCounter_) * step + 1;
        const int room = step > 0 ? ps - referenceCounter_ : referenceCounter_ + 1;
        if (count > room) {
            exception_ = kExceptionOverrun;
            count = room;
        }
        for (int i = 0; i < count; i++) at(referenceCounter_ + i * step) = at(addressCounter_ + i * step);
        referenceCounter_ = static_cast<uint16_t>(referenceCounter_ + count * step);
        addressCounter_ = static_cast<uint16_t>(addressCounter_ + count * step);
        touch();
        return {};
    }
    case kWriteDataLoadCursor: {
        // One data byte, or a count (01-0E) and that many data bytes, go to
        // the address counter; the cursor follows it.  Frames after them
        // are the next command in the queue.
        std::size_t next = 1;
        if (frames.size() > 1) {
            std::size_t count = 1;
            if (frames[1] >= 0x01 && frames[1] <= 0x0E) {
                count = frames[1];
                next = 2;
            }
            for (std::size_t i = 0; i < count && next < frames.size(); i++) writeAt(addressCounter_, frames[next++]);
        }
        cursor_ = addressCounter_;
        lastWrite_ = command;
        touch();
        if (next < frames.size()) return carryOut(std::vector<uint8_t>(frames.begin() + static_cast<std::ptrdiff_t>(next), frames.end()));
        return {};
    }
    case kWriteImmediateData:
        // Its first two frames are the position the data goes to, row x 80
        // + column; the data follows, here or after a Write Activate.
        if (frames.size() >= 3) addressCounter_ = wrap(operand16(frames, 1));
        for (std::size_t i = 3; i < frames.size(); i++) writeAt(addressCounter_, frames[i]);
        lastWrite_ = command;
        touch();
        return {};
    case kWriteControlData:
        control_ = byteAt(1);
        if ((control_ & 0x40) != 0) control2_ = byteAt(2);
        if ((control_ & kControlResetException) != 0) exception_ = 0;
        touch();
        return {};
    case kWriteControlDataIndicators:
    case kWriteDataLoadCursorIndicators:
        indicators_ = byteAt(1);
        touch();
        return {};
    case kReadData:
        // The one cell at the address counter.
        queueRead(addressCounter_, addressCounter_);
        return {};
    case kReadDataModified:
        queueRead(addressCounter_, referenceCounter_ >= addressCounter_ ? referenceCounter_ : presentationSpace() - 1);
        return {};
    case kReadFieldImmediate: {
        // The field that starts at the position the operands give, up to the
        // next attribute byte or the end of the presentation space.  The
        // address counter stays.  A position on an attribute is exception
        // 02, one outside the presentation space 0C.
        const int from = operand16(frames, 1);
        if (from >= presentationSpace()) {
            exception_ = kExceptionSearchRange;
        } else if (isAttribute(at(from))) {
            exception_ = kExceptionSearchNotFound;
        } else {
            int last = from;
            while (last + 1 < presentationSpace() && !isAttribute(at(last + 1))) last++;
            queueRead(from, last);
        }
        return {};
    }
    case kReadToEndOfLine:
        queueRead(addressCounter_, (addressCounter_ / rowLength()) * rowLength() + rowLength() - 1);
        return {};
    case kLoadShadowCursor:
        return {};
    case kSearchNextNull: {
        // From the address counter to the reference counter, both
        // included, for a 00 cell: found, the reference counter stops one
        // before it; none (a full field), exception 02; a reference counter
        // before the address counter, exception 0C.  The work station
        // controller's code sends it when a field's last cell is typed, to
        // learn whether the field is now full.
        if (referenceCounter_ < addressCounter_) {
            exception_ = kExceptionSearchRange;
        } else {
            bool found = false;
            for (int p = addressCounter_; p <= referenceCounter_ && p < presentationSpace() && !found; p++)
                if (at(p) == 0x00) {
                    referenceCounter_ = static_cast<uint16_t>(p == 0 ? presentationSpace() - 1 : p - 1);
                    found = true;
                }
            if (!found) exception_ = kExceptionSearchNotFound;
        }
        touch();
        return {};
    }
    case kSearchNextAttribute: {
        // From the address counter to the presentation space's end for an attribute
        // byte (20-3F): found, the reference counter stops one before it;
        // none, exception 02.
        bool found = false;
        for (int p = addressCounter_; p < presentationSpace() && !found; p++) {
            const uint8_t b = at(p);
            if (b >= 0x20 && b <= 0x3F) {
                referenceCounter_ = static_cast<uint16_t>(p == 0 ? presentationSpace() - 1 : p - 1);
                found = true;
            }
        }
        if (!found) exception_ = kExceptionSearchNotFound;
        touch();
        return {};
    }
    default:
        if (!readIdentification(command)) unmodelled_[command]++;
        return {};
    }
}

bool TwinaxDisplayStation::readIdentification(uint8_t command)
{
    // The reads that identify the station and report its counters: each
    // queues its answer for the next Read Activate, as the other reads do.
    // Frames after the command in the same message are not looked at.
    switch (command) {
    case kReadDeviceId:
        readQueue_.push_back(kDeviceIdDisplay);
        return true;
    case kReadKeyboardId:
        readQueue_.push_back(kKeyboardIdTypewriter);
        return true;
    case kReadModelId:
        readQueue_.push_back(kModelIdMonochrome);
        return true;
    case kReadExtendedId:
        // Sixteen bytes: the model byte, two bytes all ones, thirteen zero.
        readQueue_.push_back(kModelIdMonochrome);
        readQueue_.insert(readQueue_.end(), {0xFF, 0xFF});
        readQueue_.insert(readQueue_.end(), 13, 0x00);
        return true;
    case 0x4C:
    case 0x6C:
        readQueue_.push_back(0x80);
        return true;
    case 0x9C:
    case 0xAC:
    case 0xBC:
    case 0xCC:
    case 0xDC:
    case 0xEC:
    case 0xFC:
        readQueue_.push_back(0x00);
        return true;
    case kReadRegisters:
    case 0x7C:
        // The address counter, the cursor and the reference counter, two
        // bytes each, high byte first.
        for (uint16_t v : {addressCounter_, cursor_, referenceCounter_}) {
            readQueue_.push_back(static_cast<uint8_t>(v >> 8));
            readQueue_.push_back(static_cast<uint8_t>(v & 0xFF));
        }
        return true;
    default:
        return false;
    }
}

uint8_t TwinaxDisplayStation::attributeAt(int position) const
{
    // The screen's own cells only: the message line governs nothing on it.
    const int cells = screenCells();
    for (int n = 1; n <= cells; n++) {
        const uint8_t b = at(((position - n) % cells + cells) % cells);
        if (isAttribute(b)) return b;
    }
    return 0x20;
}

std::string TwinaxDisplayStation::renderRow(int row, bool markReverse) const
{
    std::string text;
    const int cols = rowLength();
    uint8_t attr = attributeAt(row * cols);
    for (int col = 0; col < cols; col++) {
        const uint8_t b = at(row * cols + col);
        if (isAttribute(b)) {
            attr = b;
            text += ' ';
            continue;
        }
        char ch = ' ';
        if (!isNonDisplay(attr) && b >= 0x40) {
            std::string s = storage::Ebcdic::toAscii(&b, 1);
            ch = s.empty() ? ' ' : s[0];
            if (ch < ' ' || ch > '~') ch = ' ';
        }
        if (markReverse && ch == ' ' && isReverseImage(attr)) ch = '#';
        text += ch;
    }
    return text;
}

std::string TwinaxDisplayStation::renderText(bool markReverse) const
{
    std::string text;
    for (int row = 0; row < screenRows(); row++) text += renderRow(row, markReverse) + "\n";
    return text;
}

void TwinaxDisplayStation::pressKey(uint8_t scanCode)
{
    std::lock_guard<std::mutex> lock(keyGate_);
    keys_.push_back(scanCode);
}

void TwinaxDisplayStation::pressKeys(const std::vector<uint8_t>& codes)
{
    std::lock_guard<std::mutex> lock(keyGate_);
    keys_.insert(keys_.end(), codes.begin(), codes.end());
}

int TwinaxDisplayStation::pendingKeys() const
{
    std::lock_guard<std::mutex> lock(keyGate_);
    return static_cast<int>(keys_.size());
}

bool TwinaxDisplayStation::scanCodesForChar(char ch, std::vector<uint8_t>& codes)
{
    codes.clear();
    // Letters go unshifted whatever their case: the controller decides what
    // a letter key means.
    const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const KeyCode& k : kKeys)
        if (k.ch == c) {
            codes.push_back(k.code);
            return true;
        }
    for (const KeyCode& k : kShiftedKeys)
        if (k.ch == c) {
            codes = {kShiftMake, k.code, kShiftBreak};
            return true;
        }
    return false;
}

bool TwinaxDisplayStation::typeText(const std::string& text)
{
    std::vector<uint8_t> all, codes;
    for (char ch : text) {
        if (!scanCodesForChar(ch, codes)) return false;
        all.insert(all.end(), codes.begin(), codes.end());
    }
    pressKeys(all);
    return true;
}

bool TwinaxDisplayStation::keyCodes(const std::string& name, std::vector<uint8_t>& codes)
{
    codes.clear();
    std::string n = lower(name);
    for (const Alias& al : kAliases)
        if (n == al.alias) n = al.name;
    // F1-F24 as well as PF1-PF24.
    if (n.size() >= 2 && n[0] == 'f' && std::isdigit(static_cast<unsigned char>(n[1]))) n = "p" + n;
    for (const NamedKey& k : namedKeys())
        if (n == k.name) {
            codes = k.codes;
            return true;
        }
    if (name.size() == 1) return scanCodesForChar(name[0], codes);
    return false;
}

bool TwinaxDisplayStation::aidCodes(uint8_t aid, std::vector<uint8_t>& codes)
{
    codes.clear();
    for (const NamedKey& k : namedKeys())
        if (k.aid != 0 && k.aid == aid) {
            codes = k.codes;
            return true;
        }
    return false;
}

std::string TwinaxDisplayStation::keyNames()
{
    std::string out;
    for (const NamedKey& k : namedKeys()) {
        if (k.name.rfind("pf", 0) == 0) continue;
        out += (out.empty() ? "" : " ") + k.name;
    }
    return out + " PF1-PF24";
}

const char* TwinaxDisplayStation::commandName(uint8_t command)
{
    switch (command) {
    case kReadActivate: return "read activate";
    case kWriteActivate: return "write activate";
    case kReset: return "reset";
    case kInsertCharacter: return "insert character";
    case kWriteControlData: return "write control data";
    case kMoveData: return "move data";
    case kLoadReferenceCounter: return "load reference counter";
    case kSearchNextAttribute: return "search next attribute";
    case kSearchNextNull: return "search next null";
    case kLoadShadowCursor: return "load shadow cursor";
    case kReadData: return "read data";
    case kReadDataModified: return "read data (modifier 10)";
    case kReadToEndOfLine: return "read to end of line";
    case kReadDeviceId: return "read device id";
    case kReadKeyboardId: return "read keyboard id";
    case kReadModelId: return "read model id";
    case kReadExtendedId: return "read extended id";
    case 0x4C:
    case 0x6C:
    case 0x9C:
    case 0xAC:
    case 0xBC:
    case 0xCC:
    case 0xDC:
    case 0xEC:
    case 0xFC: return "read id (modified)";
    case 0x7C: return "read registers (modified)";
    case kPoll: return "poll";
    case kWriteDataLoadCursor: return "write data and load cursor";
    case kClear: return "clear";
    case kSetMode: return "set mode";
    case kLoadAddressCounter: return "load address counter";
    case kLoadCursorRegister: return "load cursor register";
    case kReadFieldImmediate: return "read field immediate";
    case kReadRegisters: return "read registers";
    case kWriteImmediateData: return "write immediate data";
    case kAcknowledge: return "acknowledge";
    case kAcknowledgeModified: return "acknowledge (modifier 40)";
    case kPollModified: return "poll (modifier 40)";
    case kWriteControlDataIndicators: return "write control data (indicators)";
    case kWriteDataLoadCursorIndicators: return "write indicators";
    case kEndOfQueue: return "end of queue";
    case kResetMagneticStripeReader: return "reset magnetic stripe reader";
    case kResetLightPen: return "reset light pen";
    default: return "unknown";
    }
}

std::string TwinaxDisplayStation::statusText() const
{
    long long unmodelled = 0;
    for (const auto& [code, n] : unmodelled_) unmodelled += n;
    long long messages = 0;
    for (const auto& [code, n] : commandCounts_) messages += n;
    return fmt::format("twinax display station {}: {} mode {:02X} exception {} cursor {},{}{} screen {}x{} "
                       "control {:02X} indicators {:02X}; {} messages, {} polls, {} keys delivered, {} queued, "
                       "{} unmodelled commands, {} quiet resets",
                       address_, powered_ ? "on" : "off", mode_, exception_, cursorRow() + 1, cursorCol() + 1,
                       cursorHidden() ? " (hidden)" : "", screenRows(), rowLength(), control_, indicators_, messages, polls_, keysDelivered_,
                       pendingKeys(), unmodelled, quietResets_);
}

}  // namespace sim36::processors::microcode
