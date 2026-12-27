#include "Processors/Microcode/TwinaxDisplayStation.h"

#include <cctype>

#include <fmt/format.h>

#include "Storage/Ebcdic.h"

namespace sim36::processors::microcode {

namespace {

// The keyboard.  The work station controller's code on the 5362's setup
// diskette reads its console's keys in the scan code set of the 5255's
// typewriter-style keyboard block, as a public keyboard reference
// (sharktastica.co.uk's scan code diagrams, from IBM's public 5255
// maintenance manual) lays the codes out by key position: the digit row
// from 1D, the Q row from 19, the A row from 1C, the Z row from 18, the
// space bar 04 and the wide key right of it 01, which the controller takes
// as Enter.  Only the keys whose position settles their label are here:
// letters (typed unshifted, the controller decides their case), digits,
// space, hyphen, comma and period.  Other keys go by `console send <hex>`.
struct KeyCode {
    char ch;
    uint8_t code;
};

constexpr KeyCode kKeys[] = {
    {'1', 0x1D}, {'2', 0x5D}, {'3', 0x2D}, {'4', 0x3D}, {'5', 0xBD}, {'6', 0x2F}, {'7', 0x8F},
    {'8', 0x82}, {'9', 0x22}, {'0', 0xB0}, {'-', 0x30},
    {'q', 0x19}, {'w', 0x59}, {'e', 0x29}, {'r', 0x39}, {'t', 0xB9}, {'y', 0x2B}, {'u', 0x8B},
    {'i', 0x86}, {'o', 0x26}, {'p', 0xB4},
    {'a', 0x1C}, {'s', 0x5C}, {'d', 0x2C}, {'f', 0x3C}, {'g', 0xBC}, {'h', 0x2E}, {'j', 0x8E},
    {'k', 0x83}, {'l', 0x23},
    {'z', 0x18}, {'x', 0x58}, {'c', 0x28}, {'v', 0x38}, {'b', 0xB8}, {'n', 0x2A}, {'m', 0x8A},
    {',', 0x87}, {'.', 0x27},
    {' ', 0x04},
};

struct NamedKey {
    const char* name;
    uint8_t code;
    uint8_t aid;   // the 5250 AID a TN5250 client reports for it; 0 = none
};

constexpr NamedKey kNamedKeys[] = {
    {"enter", 0x01, 0xF1},
    {"space", 0x04, 0},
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
    busyNext_ = false;
    lastWrite_ = 0;
    exception_ = kExceptionPowerOn;
    responseLevel_ = false;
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
    resetLogic();
    quietCount_ = -1;
    silentChecks_ = 0;
    polledSinceCheck_ = false;
    lineResetAfterAnswer_ = false;
}

void TwinaxDisplayStation::setPower(bool on)
{
    if (on && !powered_) powerOnState();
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
    if (nextCheck_ == 0) nextCheck_ = (lineNow_ / kLineCheckPeriod + 1) * kLineCheckPeriod;
    while (lineNow_ >= nextCheck_) {
        nextCheck_ += kLineCheckPeriod;
        if (powered_) lineCheck();
    }
}

uint16_t TwinaxDisplayStation::wrap(int position) const
{
    return static_cast<uint16_t>(((position % kCells) + kCells) % kCells);
}

uint16_t TwinaxDisplayStation::operand16(const std::vector<uint8_t>& f, std::size_t at)
{
    if (f.size() < at + 2) return 0;
    return static_cast<uint16_t>((f[at] << 8) | f[at + 1]);
}

void TwinaxDisplayStation::writeAt(uint16_t& counter, uint8_t value)
{
    buffer_[counter] = value;
    counter = wrap(counter + 1);
}

void TwinaxDisplayStation::queueRead(int from, int to)
{
    for (int p = from; p <= to && p < kCells; p++) readQueue_.push_back(buffer_[static_cast<std::size_t>(p)]);
}

uint8_t TwinaxDisplayStation::pollStatus() const
{
    uint8_t s = static_cast<uint8_t>((exception_ & 7) << 1);
    if (responseLevel_) s |= kStatusResponseLevel;
    if (exception_ == 0 && pendingKeys() > 0) s |= kStatusOutstanding;
    return s;
}

std::vector<TwinaxFrame> TwinaxDisplayStation::answerPoll(bool acknowledge)
{
    polls_++;
    notePolled();
    if (observer_ != nullptr) observer_->polled(*this);
    const bool busy = busyNext_;
    busyNext_ = false;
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
    std::string text;
    for (uint8_t b : sent) text += fmt::format("{}{:02X}", text.empty() ? "" : " ", b);
    if (!sent.empty()) text += fmt::format(" ({})", commandName(sent[0]));
    if (!answer.empty()) {
        text += " ->";
        for (const TwinaxFrame& f : answer) text += fmt::format(" {:02X}@{}", f.data, f.address);
    }
    return text;
}

std::vector<TwinaxFrame> TwinaxDisplayStation::carryOut(const std::vector<uint8_t>& frames)
{
    const uint8_t command = frames[0];
    commandCounts_[command]++;
    auto byteAt = [&](std::size_t i) -> uint8_t { return i < frames.size() ? frames[i] : 0; };

    switch (command) {
    case kPoll:
        return answerPoll(false);
    case kPollModified: {
        // One frame: the poll status alone, with the end-of-message address.
        // A key waiting stays for a plain poll.
        polls_++;
        notePolled();
        if (observer_ != nullptr) observer_->polled(*this);
        uint8_t status = pollStatus();
        if (busyNext_) status |= kStatusBusy;
        busyNext_ = false;
        return {TwinaxFrame{status, kTwinaxEndOfMessage}};
    }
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
        // The station is busy storing it until the next poll has seen so.
        for (std::size_t i = 1; i < frames.size(); i++) writeAt(addressCounter_, frames[i]);
        if (lastWrite_ == kWriteDataLoadCursor) cursor_ = addressCounter_;
        if (frames.size() > 1) busyNext_ = true;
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
        const int last = referenceCounter_ >= addressCounter_ ? referenceCounter_ : kCells - 1;
        for (int p = addressCounter_; p <= last; p++) buffer_[static_cast<std::size_t>(p)] = 0x00;
        touch();
        return {};
    }
    case kMoveData: {
        // The byte at the address counter goes to the reference counter;
        // both step towards the cursor register, which ends the source.
        const int step = cursor_ >= addressCounter_ ? 1 : -1;
        const int count = (cursor_ - addressCounter_) * step + 1;
        std::array<uint8_t, kCells> before = buffer_;
        for (int i = 0; i < count; i++) {
            const int from = addressCounter_ + i * step;
            const int to = referenceCounter_ + i * step;
            if (from < 0 || from >= kCells || to < 0 || to >= kCells) break;
            buffer_[static_cast<std::size_t>(to)] = before[static_cast<std::size_t>(from)];
        }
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
        queueRead(addressCounter_, referenceCounter_ >= addressCounter_ ? referenceCounter_ : kCells - 1);
        return {};
    case kReadToEndOfLine:
        queueRead(addressCounter_, (addressCounter_ / kCols) * kCols + kCols - 1);
        return {};
    default:
        unmodelled_[command]++;
        return {};
    }
}

uint8_t TwinaxDisplayStation::attributeAt(int position) const
{
    for (int n = 1; n <= kCells; n++) {
        const uint8_t b = buffer_[wrap(position - n)];
        if (isAttribute(b)) return b;
    }
    return 0x20;
}

std::string TwinaxDisplayStation::renderRow(int row, bool markReverse) const
{
    std::string text;
    uint8_t attr = attributeAt(row * kCols);
    for (int col = 0; col < kCols; col++) {
        const uint8_t b = buffer_[static_cast<std::size_t>(row * kCols + col)];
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
    for (int row = 0; row < kRows; row++) text += renderRow(row, markReverse) + "\n";
    return text;
}

void TwinaxDisplayStation::pressKey(uint8_t scanCode)
{
    std::lock_guard<std::mutex> lock(keyGate_);
    keys_.push_back(scanCode);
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
    return false;
}

bool TwinaxDisplayStation::typeText(const std::string& text)
{
    std::vector<uint8_t> all, codes;
    for (char ch : text) {
        if (!scanCodesForChar(ch, codes)) return false;
        all.insert(all.end(), codes.begin(), codes.end());
    }
    for (uint8_t c : all) pressKey(c);
    return true;
}

bool TwinaxDisplayStation::scanCodeForKey(const std::string& name, uint8_t& scanCode)
{
    const std::string n = lower(name);
    for (const NamedKey& k : kNamedKeys)
        if (n == k.name) {
            scanCode = k.code;
            return true;
        }
    if (n.size() == 1) {
        std::vector<uint8_t> codes;
        if (scanCodesForChar(name[0], codes) && codes.size() == 1) {
            scanCode = codes[0];
            return true;
        }
    }
    return false;
}

bool TwinaxDisplayStation::scanCodeForAid(uint8_t aid, uint8_t& scanCode)
{
    for (const NamedKey& k : kNamedKeys)
        if (k.aid != 0 && k.aid == aid) {
            scanCode = k.code;
            return true;
        }
    return false;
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
    case kReadData: return "read data";
    case kReadDataModified: return "read data (modifier 10)";
    case kReadToEndOfLine: return "read to end of line";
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
    return fmt::format("twinax display station {}: {} mode {:02X} exception {} cursor {},{}{} control {:02X} "
                       "indicators {:02X}; {} message(s), {} poll(s), {} key(s) delivered, {} queued, "
                       "{} unmodelled command(s), {} quiet reset(s)",
                       address_, powered_ ? "on" : "off", mode_, exception_, cursorRow() + 1, cursorCol() + 1,
                       cursorHidden() ? " (hidden)" : "", control_, indicators_, messages, polls_, keysDelivered_,
                       pendingKeys(), unmodelled, quietResets_);
}

}  // namespace sim36::processors::microcode
