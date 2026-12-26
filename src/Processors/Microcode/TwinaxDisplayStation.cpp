#include "Processors/Microcode/TwinaxDisplayStation.h"

#include <cctype>

#include <fmt/format.h>

#include "Storage/Ebcdic.h"

namespace sim36::processors::microcode {

namespace {

// The keyboard: scan codes of a 5250 typewriter keyboard (US layout) as the
// open-source converter's table gives them.  Shifted characters are typed
// with the left shift key's make and break codes around the key.
constexpr uint8_t kShiftMake = 0x57;
constexpr uint8_t kShiftBreak = 0xD7;

struct KeyCode {
    char unshifted;
    char shifted;
    uint8_t code;
};

constexpr KeyCode kKeys[] = {
    {'1', '|', 0x31}, {'2', '@', 0x32}, {'3', '#', 0x33}, {'4', '$', 0x34}, {'5', '%', 0x35},
    {'6', '^', 0x36}, {'7', '&', 0x37}, {'8', '*', 0x38}, {'9', '(', 0x39}, {'0', ')', 0x3A},
    {'-', '_', 0x3B}, {'=', '+', 0x3C}, {'`', '~', 0x3E},
    {'q', 'Q', 0x21}, {'w', 'W', 0x22}, {'e', 'E', 0x23}, {'r', 'R', 0x24}, {'t', 'T', 0x25},
    {'y', 'Y', 0x26}, {'u', 'U', 0x27}, {'i', 'I', 0x28}, {'o', 'O', 0x29}, {'p', 'P', 0x2A},
    {'\0', '!', 0x2B}, {'\\', '|', 0x2C},
    {'a', 'A', 0x11}, {'s', 'S', 0x12}, {'d', 'D', 0x13}, {'f', 'F', 0x14}, {'g', 'G', 0x15},
    {'h', 'H', 0x16}, {'j', 'J', 0x17}, {'k', 'K', 0x18}, {'l', 'L', 0x19}, {';', ':', 0x1A},
    {'\'', '"', 0x1B}, {'{', '}', 0x1C},
    {'<', '>', 0x0E},
    {'z', 'Z', 0x01}, {'x', 'X', 0x02}, {'c', 'C', 0x03}, {'v', 'V', 0x04}, {'b', 'B', 0x05},
    {'n', 'N', 0x06}, {'m', 'M', 0x07}, {',', '<', 0x08}, {'.', '>', 0x09}, {'/', '?', 0x0A},
    {' ', ' ', 0x0F},
};

struct NamedKey {
    const char* name;
    uint8_t code;
    uint8_t aid;   // the 5250 AID a TN5250 client reports for it; 0 = none
};

constexpr NamedKey kNamedKeys[] = {
    {"enter", 0x2D, 0xF1}, {"tab", 0x20, 0}, {"backspace", 0x3D, 0}, {"space", 0x0F, 0},
    {"dup", 0x4C, 0},      {"f1", 0x7C, 0x31}, {"f2", 0x6F, 0x32}, {"f3", 0x6C, 0x33},
    {"f4", 0x6D, 0x34},    {"f5", 0x6E, 0x35}, {"f6", 0x7D, 0x36}, {"f7", 0x71, 0x37},
    {"f8", 0x70, 0x38},    {"f9", 0x72, 0x39}, {"f10", 0x73, 0x3A},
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
    readQueue_.clear();
    {
        std::lock_guard<std::mutex> lock(keyGate_);
        keys_.clear();
    }
    touch();
}

void TwinaxDisplayStation::setPower(bool on)
{
    if (on && !powered_) {
        // A display switched on starts with an empty buffer.
        buffer_.fill(0x00);
        resetLogic();
    }
    powered_ = on;
    touch();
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
    if (observer_ != nullptr) observer_->polled(*this);
    // A key waiting goes out with this answer, once: the response level
    // changes with every key, so the controller can tell a new one.  Not
    // while the station is busy storing a Write Activate's data: that poll
    // sees busy, and the key waits for the next.
    const bool busy = busyNext_;
    busyNext_ = false;
    uint8_t key = 0;
    bool haveKey = false;
    if (exception_ == 0 && !busy) {
        std::lock_guard<std::mutex> lock(keyGate_);
        if (!keys_.empty()) {
            key = keys_.front();
            keys_.pop_front();
            haveKey = true;
        }
    }
    // The response level changes with every key and with every answer to
    // an acknowledge: an acknowledge takes the last answer, so the next one
    // is new, even when it reads the same.
    if (haveKey || acknowledge) responseLevel_ = !responseLevel_;
    uint8_t status = pollStatus();
    if (busy) status |= kStatusBusy;
    if (haveKey) {
        keysDelivered_++;
        status = static_cast<uint8_t>((exception_ & 7) << 1) | kStatusOutstanding;
        if (responseLevel_) status |= kStatusResponseLevel;
    }
    // Before Set Mode the answer is the status frame alone.  After it every
    // poll answer has two frames: the status, then a data frame with the
    // end-of-message address that carries the key, or 00 with none.
    if (!modeSet_ && !haveKey) return {TwinaxFrame{status, address_}};
    return {TwinaxFrame{status, address_}, TwinaxFrame{key, kTwinaxEndOfMessage}};
}

std::vector<TwinaxFrame> TwinaxDisplayStation::receive(const std::vector<uint8_t>& frames)
{
    if (!powered_ || frames.empty()) return {};
    std::vector<TwinaxFrame> answer = carryOut(frames);
    if (log_ && (!logEnabled_ || logEnabled_())) log_(frames, answer);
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
        resetLogic();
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
        // The first data frame is the count of the characters that follow.
        // The characters that are there are written even when it disagrees.
        for (std::size_t i = 2; i < frames.size(); i++) writeAt(addressCounter_, frames[i]);
        cursor_ = addressCounter_;
        lastWrite_ = command;
        touch();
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
    const char c = static_cast<char>(std::isalpha(static_cast<unsigned char>(ch))
                                         ? std::tolower(static_cast<unsigned char>(ch))
                                         : ch);
    for (const KeyCode& k : kKeys)
        if (k.unshifted == c && c != '\0') {
            codes.push_back(k.code);
            return true;
        }
    for (const KeyCode& k : kKeys)
        if (k.shifted == c) {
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
                       "{} unmodelled command(s)",
                       address_, powered_ ? "on" : "off", mode_, exception_, cursorRow() + 1, cursorCol() + 1,
                       cursorHidden() ? " (hidden)" : "", control_, indicators_, messages, polls_, keysDelivered_,
                       pendingKeys(), unmodelled);
}

}  // namespace sim36::processors::microcode
