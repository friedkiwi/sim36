#include "Devices/TwinaxScreen.h"

#include <algorithm>
#include <cstring>

#include <fmt/format.h>

#include "Host/DataStream5250.h"
#include "Storage/Ebcdic.h"

namespace sim36::devices {

namespace ds = host::ds5250;

namespace {

constexpr uint8_t kBlank = 0x40, kMinus = 0x60, kDup = 0x1C, kZero = 0xF0;
constexpr uint8_t kNormalAttribute = 0x20, kHighIntensity = 0x22;

uint8_t ebcdic(char c)
{
    const std::vector<uint8_t> b = storage::Ebcdic::fromAscii(std::string(1, c));
    return b.empty() ? kBlank : b[0];
}

bool isLetter(uint8_t b)
{
    const uint8_t low = b & 0x0F, zone = b & 0xB0;
    return (b & 0x80) != 0 && ((zone <= 0x90 && low >= 1 && low <= 9) || (zone == 0xA0 && low >= 2 && low <= 9));
}

bool isDigit(uint8_t b) { return b >= 0xF0 && b <= 0xF9; }

// PF1-12 are AID 31-3C, PF13-24 B1-BC; 0 when the AID is no PF key's.
int functionKey(uint8_t aid)
{
    if (aid >= 0x31 && aid <= 0x3C) return aid - 0x30;
    if (aid >= 0xB1 && aid <= 0xBC) return aid - 0xB0 + 12;
    return 0;
}

}  // namespace

// ---- the data stream --------------------------------------------------------

int TwinaxScreen::at(int row, int col) const
{
    const int p = (row - 1) * cols() + col - 1;
    return ((p % size()) + size()) % size();
}

void TwinaxScreen::dropAid()
{
    aid_ = 0;
    input_.reset();
}

void TwinaxScreen::lock()
{
    locked_ = true;
    inserting_ = false;
    command_ = false;
}

void TwinaxScreen::clearUnit(bool wide)
{
    wide_ = wide;
    cells_.assign(static_cast<std::size_t>(size()), 0x00);
    fields_.clear();
    address_ = cursor_ = 0;
    fieldEnd_ = insertCursor_ = -1;
    first_ = errorRow_ = 0;
    silentKeys_ = 0;
    text_ = false;
    exitRequired_ = adjustPending_ = false;
    clearError();
    dropAid();
    lock();
}

void TwinaxScreen::reset()
{
    clearUnit(false);
    reading_ = false;
    request_ = Request::None;
    alarm_ = false;
    keepsKeys_ = false;
    kept_.clear();
}

void TwinaxScreen::put(uint8_t b)
{
    cells_[static_cast<std::size_t>(address_)] = b;
    address_ = (address_ + 1) % size();
}

// Table 29's first control character: which modified data tags are reset and
// which fields are nulled before the orders.  Any value but 0 locks the
// keyboard and drops an AID not yet read.
void TwinaxScreen::writeControl1(uint8_t cc1)
{
    const int action = cc1 >> 5;
    if (action == 0) return;
    lock();
    dropAid();
    exitRequired_ = adjustPending_ = false;
    for (Field& f : fields_) {
        const bool null = !f.bypass() && (action == 5 || action == 7 || ((action == 4 || action == 6) && f.modified()));
        if (null)
            for (int n = 0; n < f.length; n++) cells_[static_cast<std::size_t>((f.start + n) % size())] = 0x00;
        if (action == 3 || action == 7 || (!f.bypass() && (action == 2 || action == 5 || action == 6)))
            f.ffw = static_cast<uint16_t>(f.ffw & ~Field::kModified);
    }
}

void TwinaxScreen::writeControl2(uint8_t cc2)
{
    if ((cc2 & 0x04) != 0) alarm_ = true;
    if ((cc2 & 0x02) != 0) messageWaiting_ = false;
    if ((cc2 & 0x01) != 0) messageWaiting_ = true;
    if ((cc2 & 0x08) != 0) {
        clearError();
        dropAid();
        unlock();
    }
}

int TwinaxScreen::homePosition() const
{
    if (insertCursor_ >= 0) return insertCursor_;
    for (const Field& f : fields_)
        if (!f.bypass()) return f.start;
    return 0;
}

void TwinaxScreen::homeCursor()
{
    cursor_ = homePosition();
    exitRequired_ = adjustPending_ = false;
}

void TwinaxScreen::startField(int ffw, int next, uint8_t attribute, int length)
{
    if (fieldEnd_ >= 0) address_ = fieldEnd_;
    const int start = (address_ + 1) % size();
    cells_[static_cast<std::size_t>(address_)] = attribute;
    address_ = start;
    Field* known = nullptr;
    for (Field& f : fields_)
        if (f.start == start) known = &f;
    if (ffw >= 0) {
        lock();
        dropAid();
        exitRequired_ = adjustPending_ = false;
        if (known != nullptr) {
            known->ffw = static_cast<uint16_t>(ffw);
            if (next >= 0) known->next = next;
            length = known->length;
        } else if (length > 0) {
            Field f;
            f.start = start;
            f.length = std::min(length, size() - start);
            f.ffw = static_cast<uint16_t>(ffw);
            f.next = next;
            const auto after = std::find_if(fields_.begin(), fields_.end(),
                                            [&](const Field& other) { return other.start > start; });
            fields_.insert(after, f);
        }
    }
    const int end = start + length;
    if (known == nullptr && end < size()) cells_[static_cast<std::size_t>(end)] = kNormalAttribute;
    fieldEnd_ = end % size();
}

// SC30-3533 15.25.  Vacated lines keep what they had, and a request whose
// lines do not fit changes nothing.
void TwinaxScreen::roll(uint8_t direction, int top, int bottom)
{
    const int count = direction & 0x1F;
    if (count == 0 || top == 0 || bottom > rows() || top >= bottom || count > bottom - top) return;
    const auto line = [&](int row) { return cells_.begin() + (row - 1) * cols(); };
    if ((direction & 0x80) == 0)
        for (int row = top; row + count <= bottom; row++) std::copy(line(row + count), line(row + count) + cols(), line(row));
    else
        for (int row = bottom; row - count >= top; row--) std::copy(line(row - count), line(row - count) + cols(), line(row));
}

void TwinaxScreen::apply(const uint8_t* data, int length)
{
    ds::Tokenizer tokens(data, 0, length);
    ds::Token t;
    bool writing = false, cursorSet = false, error = false;
    uint8_t cc2 = 0;
    std::vector<uint8_t> message;
    int errorCursor = -1;
    // What a command does when its data is all in.
    const auto finish = [&] {
        if (writing) {
            writeControl2(cc2);
            // The cursor stays where the operator has it when this write
            // neither placed it nor changed what the keyboard may do.
            if (!cursorSet && ((cc2 & 0x48) == 0x08 || ((cc2 & 0x40) == 0 && locked_))) homeCursor();
        }
        if (error) {
            message.resize(static_cast<std::size_t>(std::min(static_cast<int>(message.size()), cols())));
            errorText_ = message.empty() ? std::vector<uint8_t>{kNormalAttribute} : message;
            inserting_ = command_ = false;
            // Error Reset gives the keyboard back.
            dropAid();
            unlock();
            if (errorCursor >= 0) cursor_ = errorCursor;
        }
        writing = error = cursorSet = false;
        errorCursor = -1;
        message.clear();
    };
    while (tokens.next(t)) {
        switch (t.kind) {
        case ds::Kind::Command:
            finish();
            fieldEnd_ = -1;
            switch (t.code) {
            case ds::kClearUnit: clearUnit(false); break;
            case ds::kClearUnitAlternate: clearUnit(true); break;
            case ds::kClearFormatTable:
                fields_.clear();
                insertCursor_ = -1;
                first_ = errorRow_ = 0;
                silentKeys_ = 0;
                dropAid();
                lock();
                break;
            case ds::kWriteToDisplay:
                text_ = false;
                writing = true;
                if (t.paramLength() >= 1) writeControl1(data[t.paramStart]);
                cc2 = t.paramLength() >= 2 ? data[t.paramStart + 1] : 0;
                break;
            case ds::kWriteErrorCode:
            case ds::kWriteErrorCodeWindow:
                clearError();
                error = true;
                break;
            case ds::kRoll:
                if (t.paramLength() == 3) roll(data[t.paramStart], data[t.paramStart + 1], data[t.paramStart + 2]);
                break;
            default: break;
            }
            break;
        case ds::Kind::ErrorText: message.push_back(t.code); break;
        case ds::Kind::InsertCursor:
            if (error) {
                errorCursor = at(t.row, t.col);
            } else {
                insertCursor_ = cursor_ = at(t.row, t.col);
                exitRequired_ = adjustPending_ = false;
                cursorSet = true;
            }
            break;
        case ds::Kind::MoveCursor:
            cursor_ = at(t.row, t.col);
            exitRequired_ = adjustPending_ = false;
            cursorSet = true;
            break;
        case ds::Kind::SetAddress:
            address_ = at(t.row, t.col);
            fieldEnd_ = -1;
            break;
        case ds::Kind::Header:
            fields_.clear();
            insertCursor_ = fieldEnd_ = -1;
            exitRequired_ = adjustPending_ = false;
            first_ = t.paramLength() >= 3 ? data[t.paramStart + 2] : 0;
            errorRow_ = t.paramLength() >= 4 ? data[t.paramStart + 3] : 0;
            silentKeys_ = 0;
            for (int n = 4; n < 7 && n < t.paramLength(); n++)
                silentKeys_ |= static_cast<uint32_t>(data[t.paramStart + n]) << (8 * (6 - n));
            dropAid();
            lock();
            break;
        case ds::Kind::Field: startField(t.ffw, t.resequenceNext, t.attribute, t.fieldLength); break;
        case ds::Kind::Repeat: {
            const int to = at(t.row, t.col);
            for (int p = address_;; p = (p + 1) % size()) {
                cells_[static_cast<std::size_t>(p)] = t.fill;
                if (p == to) break;
            }
            address_ = (to + 1) % size();
            break;
        }
        case ds::Kind::Erase: {
            // Of the attribute types only FF, everything, concerns a cell.
            const int to = at(t.row, t.col);
            const bool everything = std::find(data + t.paramStart, data + t.paramEnd, 0xFF) != data + t.paramEnd;
            for (int p = address_; everything && p <= to; p++) cells_[static_cast<std::size_t>(p)] = 0x00;
            address_ = (to + 1) % size();
            break;
        }
        case ds::Kind::Transparent:
            for (int p = t.paramStart; p < t.paramEnd; p++) put(data[p]);
            break;
        case ds::Kind::Data: put(t.code); break;
        case ds::Kind::Outside:
        case ds::Kind::ExtendedAttribute:
        case ds::Kind::DisplayStructuredField:
        case ds::Kind::Truncated: break;
        }
    }
    finish();
    // A read still outstanding was locked by this write, not answered.
    if (reading_ && aid_ == 0) unlock();
}

void TwinaxScreen::showText(const std::vector<uint8_t>& cells, int row, int col, bool inserting)
{
    if (wide_ || static_cast<int>(cells.size()) != size()) return;
    cells_ = cells;
    fields_.clear();
    text_ = true;
    inserting_ = inserting;
    cursor_ = at(row, col);
    exitRequired_ = adjustPending_ = false;
}

void TwinaxScreen::showLines(const std::vector<std::string>& lines)
{
    clearUnit(false);
    for (std::size_t row = 0; row < lines.size() && static_cast<int>(row) < rows(); row++) {
        const std::vector<uint8_t> text = storage::Ebcdic::fromAscii(lines[row]);
        for (std::size_t n = 0; n < text.size() && static_cast<int>(n) + 1 < cols(); n++)
            cells_[row * static_cast<std::size_t>(cols()) + n + 1] = text[n];
    }
}

// ---- reads --------------------------------------------------------------------

void TwinaxScreen::beginRead()
{
    reading_ = true;
    if (aid_ != 0) deliver();
    else unlock();
    keepsKeys_ = keepsKeys_ && locked_;
    if (!text_) kept_.clear();
    while (!kept_.empty() && !inhibited()) {
        const KeyMeaning k = kept_.front();
        kept_.pop_front();
        press(k);
    }
    if (inError()) kept_.clear();
}

void TwinaxScreen::cancelRead()
{
    reading_ = false;
    lock();
}

std::optional<TwinaxScreen::Input> TwinaxScreen::takeInput()
{
    std::optional<Input> taken = std::move(input_);
    input_.reset();
    return taken;
}

TwinaxScreen::Request TwinaxScreen::takeRequest()
{
    const Request r = request_;
    request_ = Request::None;
    return r;
}

// The order a read returns the fields in: as they are on the screen, or from
// SOH's first field along the x'80nn' control words.
std::vector<const TwinaxScreen::Field*> TwinaxScreen::inSequence() const
{
    std::vector<const Field*> order;
    const int count = static_cast<int>(fields_.size());
    if (first_ == 0) {
        for (const Field& f : fields_) order.push_back(&f);
        return order;
    }
    std::vector<bool> seen(fields_.size(), false);
    for (int n = first_; n >= 1 && n <= count && !seen[static_cast<std::size_t>(n - 1)];) {
        const Field& f = fields_[static_cast<std::size_t>(n - 1)];
        seen[static_cast<std::size_t>(n - 1)] = true;
        order.push_back(&f);
        if (f.next == 0xFF) break;
        n = f.next >= 0 ? f.next : n + 1;
    }
    return order;
}

// A field's cells with nulls as blanks.  A signed field's sign goes into the
// digit before it, and the sign's own cell is not data.  `full` keeps the
// field's length; otherwise the nulls at its end are left out.
std::vector<uint8_t> TwinaxScreen::content(const Field& f, bool full) const
{
    std::vector<uint8_t> b;
    for (int n = 0; n < f.typable(); n++) b.push_back(cells_[static_cast<std::size_t>((f.start + n) % size())]);
    if (f.signCell() && cells_[static_cast<std::size_t>((f.start + f.typable()) % size())] == kMinus)
        b.back() = static_cast<uint8_t>((b.back() & 0x0F) | 0xD0);
    if (full) b.resize(static_cast<std::size_t>(f.length), 0x00);
    else
        while (!b.empty() && b.back() == 0x00) b.pop_back();
    std::replace(b.begin(), b.end(), static_cast<uint8_t>(0x00), kBlank);
    return b;
}

TwinaxScreen::Input TwinaxScreen::answer(uint8_t aid) const
{
    Input in;
    in.row = static_cast<uint8_t>(cursor_ / cols() + 1);
    in.col = static_cast<uint8_t>(cursor_ % cols() + 1);
    in.aid = aid;
    in.modified = in.all = {in.row, in.col, in.aid};
    const int pf = functionKey(aid);
    const bool returnsData = aid == 0 || aid == kAidEnter || aid == kAidRollUp || aid == kAidRollDown || aid == kAidAutoEnter ||
                             (pf != 0 && (silentKeys_ & (1u << (pf - 1))) == 0);
    for (const Field* f : inSequence()) {
        const std::vector<uint8_t> whole = content(*f, true);
        in.all.insert(in.all.end(), whole.begin(), whole.end());
        if (!returnsData || !f->modified()) continue;
        in.modified.insert(in.modified.end(), {ds::kSetBufferAddress, static_cast<uint8_t>(f->start / cols() + 1),
                                               static_cast<uint8_t>(f->start % cols() + 1)});
        const std::vector<uint8_t> part = content(*f, false);
        in.modified.insert(in.modified.end(), part.begin(), part.end());
    }
    return in;
}

// The AID answers the read outstanding.
void TwinaxScreen::deliver()
{
    input_ = answer(aid_);
    aid_ = 0;
    reading_ = false;
}

// ---- save and restore ----------------------------------------------------------

namespace {

constexpr uint8_t kSaved[] = {0x04, 0x12, 0xE3, 0xE7, 0x01};   // the prefix, "TX", the form's version

void putHalf(std::vector<uint8_t>& out, int v)
{
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

// Runs: 80 + n (1-127) and a byte stand for n of it, n and n bytes for
// themselves.
void pack(std::vector<uint8_t>& out, const std::vector<uint8_t>& in)
{
    std::size_t literal = 0;
    for (std::size_t i = 0; i < in.size();) {
        std::size_t run = 1;
        while (run < 127 && i + run < in.size() && in[i + run] == in[i]) run++;
        if (run >= 3) {
            out.push_back(static_cast<uint8_t>(0x80 + run));
            out.push_back(in[i]);
            literal = 0;
            i += run;
            continue;
        }
        if (literal == 0 || out[literal] == 127) {
            literal = out.size();
            out.push_back(0);
        }
        out[literal]++;
        out.push_back(in[i++]);
    }
}

struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool good = true;
    uint8_t byte()
    {
        if (p == end) {
            good = false;
            return 0;
        }
        return *p++;
    }
    int half()
    {
        const int high = byte();
        return (high << 8) | byte();
    }
};

}  // namespace

std::vector<uint8_t> TwinaxScreen::save() const
{
    std::vector<uint8_t> out(std::begin(kSaved), std::end(kSaved));
    out.push_back(static_cast<uint8_t>((wide_ ? 1 : 0) | (text_ ? 2 : 0) | (locked_ ? 4 : 0) | (insertCursor_ >= 0 ? 8 : 0)));
    out.push_back(static_cast<uint8_t>(first_));
    out.push_back(static_cast<uint8_t>(errorRow_));
    putHalf(out, static_cast<int>(silentKeys_ >> 16));
    putHalf(out, static_cast<int>(silentKeys_ & 0xFFFF));
    putHalf(out, cursor_);
    putHalf(out, std::max(insertCursor_, 0));
    putHalf(out, address_);
    putHalf(out, static_cast<int>(fields_.size()));
    for (const Field& f : fields_) {
        putHalf(out, f.start);
        putHalf(out, f.length);
        putHalf(out, f.ffw);
        putHalf(out, f.next + 1);
    }
    pack(out, cells_);
    return out;
}

bool TwinaxScreen::restore(const uint8_t* data, int length)
{
    if (length < static_cast<int>(sizeof kSaved) || std::memcmp(data, kSaved, sizeof kSaved) != 0) return false;
    Reader r{data + sizeof kSaved, data + length};
    TwinaxScreen s;
    const uint8_t flags = r.byte();
    s.clearUnit((flags & 1) != 0);
    s.text_ = (flags & 2) != 0;
    s.locked_ = (flags & 4) != 0;
    s.first_ = r.byte();
    s.errorRow_ = r.byte();
    s.silentKeys_ = static_cast<uint32_t>(r.half()) << 16;
    s.silentKeys_ |= static_cast<uint32_t>(r.half());
    s.cursor_ = r.half();
    s.insertCursor_ = r.half();
    if ((flags & 8) == 0) s.insertCursor_ = -1;
    s.address_ = r.half();
    if (s.cursor_ >= s.size() || s.insertCursor_ >= s.size() || s.address_ >= s.size()) return false;
    for (int n = r.half(); n > 0 && r.good; n--) {
        Field f;
        f.start = r.half();
        f.length = r.half();
        f.ffw = static_cast<uint16_t>(r.half());
        f.next = r.half() - 1;
        if (f.length < 1 || f.start + f.length > s.size()) return false;
        s.fields_.push_back(f);
    }
    std::vector<uint8_t> cells;
    while (r.good && static_cast<int>(cells.size()) < s.size()) {
        const uint8_t n = r.byte();
        if (n > 0x80) cells.insert(cells.end(), n - 0x80, r.byte());
        else
            for (int k = 0; k < n; k++) cells.push_back(r.byte());
    }
    if (!r.good || static_cast<int>(cells.size()) != s.size()) return false;
    s.cells_ = std::move(cells);
    // The operator's side of the keyboard is as it is.
    s.keyboard_ = keyboard_;
    s.shift_ = shift_;
    s.shiftLock_ = shiftLock_;
    s.alt_ = alt_;
    s.messageWaiting_ = messageWaiting_;
    s.request_ = request_;
    s.textKeys_ = std::move(textKeys_);
    *this = std::move(s);
    return true;
}

// ---- the error line -------------------------------------------------------------

uint8_t TwinaxScreen::shown(int position) const
{
    if (inError()) {
        const int col = position - errorLine() * cols();
        if (col >= 0 && col < cols())
            return col < static_cast<int>(errorText_.size()) ? errorText_[static_cast<std::size_t>(col)] : 0x00;
    }
    return cells_[static_cast<std::size_t>(position)];
}

void TwinaxScreen::operatorError(int number)
{
    errorText_ = {kHighIntensity};
    for (const char c : fmt::format("{:04}", number)) errorText_.push_back(ebcdic(c));
    errorText_.push_back(kNormalAttribute);
}

void TwinaxScreen::clearError() { errorText_.clear(); }

// ---- the keyboard: what a key is --------------------------------------------------

namespace {

// The typing keys, US graphics in EBCDIC code page 37: the character, and
// the one in upper shift.  A letter's is its capital.
constexpr char kDigitRow[] = "1!2@3#4$5%6\0" "7&8*9(0)-_=+";
constexpr char kTopRow[] = "qwertyuiop";
constexpr char kMiddleRow[] = "asdfghjkl";
constexpr char kBottomRow[] = "zxcvbnm";
constexpr uint8_t kNotSign = 0x5F;

uint8_t graphic(char low, char high, bool upper)
{
    const char c = upper ? high : low;
    return c == '\0' ? kNotSign : ebcdic(c);
}

uint8_t letter(char c, bool upper)
{
    const uint8_t b = ebcdic(c);
    return upper ? static_cast<uint8_t>(b | 0x40) : b;
}

}  // namespace

// Cmd and a letter.
TwinaxScreen::KeyMeaning TwinaxScreen::textFunctionKey(char c) { return {Key::TextFunction, static_cast<uint8_t>(c - 'a' + 'A')}; }

// The 122-key typewriter keyboard (identification 02 or 0A): one code a key
// position, the digit row from 31, the rows of letters from 21, 11 and 01.
// The command keys are 6F and a digit-row key.
TwinaxScreen::KeyMeaning TwinaxScreen::typewriterKey(uint8_t code, bool shift, bool lock, bool command)
{
    const bool upper = shift || lock;
    if (command) {
        if (code >= 0x31 && code <= 0x3C) return {Key::Aid, functionAid(code - 0x30 + (shift ? 12 : 0))};
        if (code == 0x3D && shift) return {Key::Aid, kAidClear};
        if (code == 0x6D) return {Key::Home};
        if (code >= 0x21 && code <= 0x2A) return textFunctionKey(kTopRow[code - 0x21]);
        if (code >= 0x11 && code <= 0x19) return textFunctionKey(kMiddleRow[code - 0x11]);
        if (code >= 0x01 && code <= 0x07) return textFunctionKey(kBottomRow[code - 0x01]);
        return {Key::Undefined, 3};
    }
    if (code >= 0x31 && code <= 0x3C) {
        const int n = 2 * (code - 0x31);
        return {Key::Character, graphic(kDigitRow[n], kDigitRow[n + 1], upper)};
    }
    if (code >= 0x21 && code <= 0x2A) return {Key::Character, letter(kTopRow[code - 0x21], upper)};
    if (code >= 0x11 && code <= 0x19) return {Key::Character, letter(kMiddleRow[code - 0x11], upper)};
    if (code >= 0x01 && code <= 0x07) return {Key::Character, letter(kBottomRow[code - 0x01], upper)};
    if (code >= 0x47 && code <= 0x49) return {Key::Character, static_cast<uint8_t>(0xF7 + code - 0x47)};
    if (code >= 0x44 && code <= 0x46) return {Key::Character, static_cast<uint8_t>(0xF4 + code - 0x44)};
    if (code >= 0x41 && code <= 0x43) return {Key::Character, static_cast<uint8_t>(0xF1 + code - 0x41)};
    switch (code) {
    case 0x2B: return {Key::Character, graphic('[', '{', upper)};
    case 0x2C: return {Key::Character, graphic(']', '}', upper)};
    case 0x1A: return {Key::Character, graphic(';', ':', upper)};
    case 0x1B: return {Key::Character, graphic('\'', '"', upper)};
    case 0x1C: return {Key::Character, graphic('\\', '|', upper)};
    case 0x08: return {Key::Character, graphic(',', '<', upper)};
    case 0x09: return {Key::Character, graphic('.', '>', upper)};
    case 0x0A: return {Key::Character, graphic('/', '?', upper)};
    case 0x3E: return {Key::Character, graphic('`', '~', upper)};
    case 0x0E: return {Key::Character, graphic('<', '>', upper)};
    case 0x0F: return {Key::Character, kBlank};
    case 0x40: return {Key::Character, kZero};
    case 0x4A: return {Key::Character, ebcdic('.')};
    case 0x68: return {Key::Aid, kAidEnter};
    case 0x7D: return {Key::Aid, kAidHelp};
    case 0x6E: return {Key::Aid, kAidPrint};
    case 0x7C: return {shift ? Key::SystemRequest : Key::Attention};
    case 0x7E: return {Key::Reset};
    case 0x2D: return {Key::FieldExit};
    case 0x4D: return {Key::FieldPlus};
    case 0x4E: return {Key::FieldMinus};
    case 0x20: return {shift ? Key::Backtab : Key::Tab};
    case 0x4B: return {Key::Backtab};
    case 0x3D: return {Key::Backspace};
    case 0x0C: return {Key::NewLine};
    case 0x6D: return {Key::Home};
    case 0x6C: return {shift ? Key::Delete : Key::Insert};
    case 0x67: return {Key::EraseInput};
    case 0x4C: return {Key::Dup};
    case 0x71: return shift ? KeyMeaning{Key::Aid, kAidRollUp} : KeyMeaning{Key::Up};
    case 0x70: return shift ? KeyMeaning{Key::Aid, kAidRollDown} : KeyMeaning{Key::Down};
    case 0x72: return {Key::Left};
    case 0x73: return {Key::Right};
    default: return {Key::Undefined, 27};
    }
}

// The Enhanced keyboard (identification bit 80): its codes are a PC
// keyboard's scan code set 3, a key's release the code with bit 80.
TwinaxScreen::KeyMeaning TwinaxScreen::enhancedKey(uint8_t code, bool shift, bool lock, bool alt)
{
    struct Typing {
        uint8_t code;
        char low, high;
    };
    static constexpr Typing kTyping[] = {
        {0x16, '1', '!'}, {0x1E, '2', '@'}, {0x26, '3', '#'}, {0x25, '4', '$'}, {0x2E, '5', '%'}, {0x36, '6', '\0'},
        {0x3D, '7', '&'}, {0x3E, '8', '*'}, {0x46, '9', '('}, {0x45, '0', ')'}, {0x4E, '-', '_'}, {0x55, '=', '+'},
        {0x54, '[', '{'}, {0x5B, ']', '}'}, {0x5C, '\\', '|'}, {0x4C, ';', ':'}, {0x52, '\'', '"'}, {0x41, ',', '<'},
        {0x49, '.', '>'}, {0x4A, '/', '?'}, {0x0E, '`', '~'}, {0x13, '<', '>'}, {0x29, ' ', ' '},
        {0x70, '0', '0'}, {0x69, '1', '1'}, {0x72, '2', '2'}, {0x7A, '3', '3'}, {0x6B, '4', '4'}, {0x73, '5', '5'},
        {0x74, '6', '6'}, {0x6C, '7', '7'}, {0x75, '8', '8'}, {0x7D, '9', '9'}, {0x71, '.', '.'},
    };
    static constexpr Typing kLetters[] = {
        {0x15, 'q', 0}, {0x1D, 'w', 0}, {0x24, 'e', 0}, {0x2D, 'r', 0}, {0x2C, 't', 0}, {0x35, 'y', 0}, {0x3C, 'u', 0},
        {0x43, 'i', 0}, {0x44, 'o', 0}, {0x4D, 'p', 0}, {0x1C, 'a', 0}, {0x1B, 's', 0}, {0x23, 'd', 0}, {0x2B, 'f', 0},
        {0x34, 'g', 0}, {0x33, 'h', 0}, {0x3B, 'j', 0}, {0x42, 'k', 0}, {0x4B, 'l', 0}, {0x1A, 'z', 0}, {0x22, 'x', 0},
        {0x21, 'c', 0}, {0x2A, 'v', 0}, {0x32, 'b', 0}, {0x31, 'n', 0}, {0x3A, 'm', 0},
    };
    static constexpr uint8_t kFunction[] = {0x07, 0x0F, 0x17, 0x1F, 0x27, 0x2F, 0x37, 0x3F, 0x47, 0x4F, 0x56, 0x5E};
    const bool upper = shift || lock;
    if (alt) {
        if (code == 0x07) return {Key::Aid, kAidHelp};
        if (code == 0x67) return {Key::Dup};
        for (const Typing& k : kLetters)
            if (k.code == code) return textFunctionKey(k.low);
        return {Key::Undefined, 3};
    }
    for (const Typing& k : kLetters)
        if (k.code == code) return {Key::Character, letter(k.low, upper)};
    for (const Typing& k : kTyping)
        if (k.code == code) return {Key::Character, graphic(k.low, k.high, upper)};
    for (int n = 0; n < 12; n++)
        if (kFunction[n] == code) return {Key::Aid, functionAid(n + 1 + (shift ? 12 : 0))};
    switch (code) {
    case 0x58: return {Key::Aid, kAidEnter};          // right Ctrl
    case 0x11: return {Key::Reset};                   // left Ctrl
    case 0x08: return {shift ? Key::SystemRequest : Key::Attention};   // Esc
    case 0x62: return {Key::Aid, kAidClear};          // Pause
    case 0x57: return {Key::Aid, kAidPrint};          // Print Screen
    case 0x5F: return {Key::Aid, kAidHelp};           // Scroll Lock
    case 0x5A: case 0x79: return {Key::FieldExit};    // Enter, keypad Enter
    case 0x7C: return {Key::FieldPlus};
    case 0x7F: return {Key::FieldMinus};
    case 0x0D: return {shift ? Key::Backtab : Key::Tab};
    case 0x66: return {Key::Backspace};
    case 0x67: return {Key::Insert};
    case 0x64: return {Key::Delete};
    case 0x6E: return {Key::Home};
    case 0x65: return {Key::EraseInput};              // End
    case 0x6F: return {Key::Aid, kAidRollDown};       // Page Up
    case 0x6D: return {Key::Aid, kAidRollUp};         // Page Down
    case 0x63: return {Key::Up};
    case 0x60: return {Key::Down};
    case 0x61: return {Key::Left};
    case 0x6A: return {Key::Right};
    default: return {Key::Undefined, 27};
    }
}

void TwinaxScreen::setKeyboard(uint8_t id)
{
    keyboard_ = id;
    shift_ = shiftLock_ = alt_ = command_ = false;
}

// The keys that only change what the next one means.  A code with bit 80
// set is a release.
bool TwinaxScreen::shiftKey(uint8_t code)
{
    const uint8_t key = code & 0x7F;
    const bool down = (code & 0x80) == 0;
    const bool enhanced = (keyboard_ & 0x80) != 0;
    if (enhanced ? key == 0x12 || key == 0x59 : key == 0x57 || key == 0x56) {
        shift_ = down;
        if (down) shiftLock_ = false;
        return true;
    }
    if (key == (enhanced ? 0x14 : 0x54)) {
        if (down) shiftLock_ = true;
        return true;
    }
    if (enhanced && (key == 0x19 || key == 0x39)) {
        alt_ = down;
        return true;
    }
    if (!enhanced && code == 0x6F) {
        command_ = true;
        return true;
    }
    // Another key's release means nothing.
    return !down;
}

void TwinaxScreen::key(uint8_t code)
{
    if (code == 0xFF) return press({Key::Overrun});
    if (shiftKey(code)) return;
    const KeyMeaning k = (keyboard_ & 0x80) != 0 ? enhancedKey(code, shift_, shiftLock_, alt_)
                                                 : typewriterKey(code, shift_, shiftLock_, command_);
    command_ = false;
    press(k);
}

// ---- the keyboard: what a key does --------------------------------------------------

void TwinaxScreen::press(const KeyMeaning& k)
{
    // These work whatever the keyboard's state.
    switch (k.key) {
    case Key::Attention: request_ = Request::Attention; return;
    case Key::SystemRequest: request_ = Request::SystemRequest; return;
    case Key::Reset:
        clearError();
        if (!text_) inserting_ = false;
        kept_.clear();
        return;
    default: break;
    }
    if (inhibited()) {
        if (text_ && keepsKeys_ && !inError()) kept_.push_back(k);
        return;
    }
    switch (k.key) {
    case Key::Aid:
        keepsKeys_ = false;
        aid(k.value);
        return;
    case Key::Overrun: operatorError(1); return;
    case Key::Undefined: operatorError(k.value); return;
    default: break;
    }
    if (text_) return textKey(k);
    if (k.key == Key::TextFunction) return operatorError(3);
    const int width = cols();
    switch (k.key) {
    case Key::Up: move(cursor_ - width); return;
    case Key::Down: move(cursor_ + width); return;
    case Key::Left: move(cursor_ - 1); return;
    case Key::Right: move(cursor_ + 1); return;
    default: break;
    }
    switch (k.key) {
    case Key::Character: type(k.value); break;
    case Key::FieldExit:
    case Key::FieldPlus:
    case Key::FieldMinus: fieldExit(k.key); break;
    case Key::Tab: tab(false); break;
    case Key::Backtab: tab(true); break;
    case Key::Backspace: backspace(); break;
    case Key::NewLine: newLine(); break;
    case Key::Home: home(); break;
    case Key::Insert: toggleInsert(); break;
    case Key::Delete: removeCharacter(); break;
    case Key::EraseInput: erase(); break;
    case Key::Dup: duplicate(); break;
    default: break;
    }
}

void TwinaxScreen::textKey(const KeyMeaning& k)
{
    const TextAnswer answer = textKeys_ ? textKeys_(k.key, k.value) : TextAnswer{0, 5};
    if (answer.error != 0) return operatorError(answer.error);
    if (answer.aid == 0) return;
    keepsKeys_ = true;
    aid(answer.aid);
}

TwinaxScreen::Field* TwinaxScreen::fieldAt(int position)
{
    for (Field& f : fields_)
        if (position >= f.start && position < f.start + f.length) return &f;
    return nullptr;
}

TwinaxScreen::Field* TwinaxScreen::inputFieldAt(int position)
{
    Field* f = fieldAt(position);
    return f != nullptr && !f->bypass() ? f : nullptr;
}

const TwinaxScreen::Field* TwinaxScreen::nextInput(int position) const
{
    const Field* first = nullptr;
    for (const Field& f : fields_) {
        if (f.bypass()) continue;
        if (f.start > position) return &f;
        if (first == nullptr) first = &f;
    }
    return first;
}

void TwinaxScreen::toNextInput(const Field& after)
{
    if (const Field* next = nextInput(after.start)) cursor_ = next->start;
    exitRequired_ = adjustPending_ = false;
}

bool TwinaxScreen::partlyFilled(const Field& f) const
{
    if (f.adjust() != 7 || !f.modified()) return false;
    const auto from = cells_.begin() + f.start;
    const auto nulls = std::count(from, from + f.typable(), 0x00);
    return nulls != 0 && nulls != f.typable();
}

// Whether a key that is no field exit key may take the cursor out of the
// field it is in.
bool TwinaxScreen::mayLeave(const Field* f)
{
    if (inserting_) {
        operatorError(13);
        return false;
    }
    if (f != nullptr && partlyFilled(*f)) {
        operatorError(14);
        return false;
    }
    return true;
}

void TwinaxScreen::move(int to)
{
    to = (to % size() + size()) % size();
    Field* f = inputFieldAt(cursor_);
    if (f != inputFieldAt(to) && !mayLeave(f)) return;
    cursor_ = to;
    exitRequired_ = false;
}

void TwinaxScreen::type(uint8_t b)
{
    Field* f = inputFieldAt(cursor_);
    if (f == nullptr) return operatorError(5);
    if (exitRequired_) return operatorError(18);
    if (cursor_ >= f->start + f->typable()) return operatorError(11);
    const bool asIs = b == kBlank || b == ebcdic(',') || b == ebcdic('.') || b == kMinus;
    switch (f->shift()) {
    case 1:
        if (!isLetter(b) && !asIs && b != ebcdic('\'')) return operatorError(8);
        b = isLetter(b) ? static_cast<uint8_t>(b | 0x40) : b;
        break;
    case 3:
        if (!isDigit(b) && !asIs && b != ebcdic('+')) return operatorError(9);
        break;
    case 5:
        if (!isDigit(b)) return operatorError(24);
        break;
    case 6: return operatorError(4);
    case Field::kSigned:
        if (!isDigit(b)) return operatorError(10);
        break;
    default: break;
    }
    if ((f->ffw & 0x0020) != 0 && isLetter(b)) b = static_cast<uint8_t>(b | 0x40);
    const int last = f->start + f->typable() - 1;
    if (inserting_) {
        // The last cell has to be free, and is not typed into this way.
        if (cursor_ == last || cells_[static_cast<std::size_t>(last)] != 0x00) return operatorError(12);
        std::copy_backward(cells_.begin() + cursor_, cells_.begin() + last, cells_.begin() + last + 1);
    }
    cells_[static_cast<std::size_t>(cursor_)] = b;
    f->ffw |= Field::kModified;
    adjustPending_ = f->rightAdjust();
    if (cursor_ < last) {
        cursor_++;
        return;
    }
    if ((f->ffw & 0x0040) != 0 || f->rightAdjust()) {
        exitRequired_ = true;
        return;
    }
    const bool enter = (f->ffw & 0x0080) != 0;
    toNextInput(*f);
    if (enter) aid(kAidAutoEnter);
}

// Field Exit, Field+ and Field-: null the rest of the field, adjust it to the
// right, sign it, and go on to the next.
void TwinaxScreen::fieldExit(Key how)
{
    Field* f = inputFieldAt(cursor_);
    if (f == nullptr) return operatorError(5);
    if (inserting_) return operatorError(13);
    const bool minus = how == Key::FieldMinus;
    // Where a minus goes into the last digit's zone.
    const bool zoned = f->shift() == 3 || f->shift() == 5 || (f->isSigned() && !f->signCell());
    if (minus && !f->signCell() && !zoned) return operatorError(16);
    if ((f->ffw & 0x0008) != 0 && !f->modified()) return operatorError(21);
    const auto start = cells_.begin() + f->start;
    const int typed = exitRequired_ ? f->typable() : std::min(cursor_ - f->start, f->typable());
    if (f->adjust() == 7 && typed != 0 && typed != f->typable()) return operatorError(17);
    const bool adjust = f->rightAdjust() || f->isSigned();
    if (minus && zoned) {
        const int digit = adjust ? typed - 1 : f->typable() - 1;
        if (digit < 0 || digit >= typed || !isDigit(start[digit])) return operatorError(26);
    }
    std::fill(start + typed, start + f->length, static_cast<uint8_t>(0x00));
    if (adjust) {
        std::rotate(start, start + typed, start + f->typable());
        std::fill(start, start + f->typable() - typed, f->adjust() == 5 ? kZero : kBlank);
    }
    if (minus && f->signCell()) start[f->typable()] = kMinus;
    if (minus && zoned) {
        uint8_t& digit = start[f->typable() - 1];
        digit = static_cast<uint8_t>((digit & 0x0F) | 0xD0);
    }
    f->ffw |= Field::kModified;
    const bool enter = (f->ffw & 0x0080) != 0;
    toNextInput(*f);
    if (enter) aid(kAidAutoEnter);
}

void TwinaxScreen::duplicate()
{
    Field* f = inputFieldAt(cursor_);
    if (f == nullptr) return operatorError(5);
    if ((f->ffw & 0x1000) == 0) return operatorError(19);
    if (inserting_) return operatorError(13);
    std::fill(cells_.begin() + cursor_, cells_.begin() + f->start + f->typable(), kDup);
    f->ffw |= Field::kModified;
    toNextInput(*f);
}

void TwinaxScreen::toggleInsert()
{
    if (inputFieldAt(cursor_) == nullptr) return operatorError(5);
    inserting_ = !inserting_;
}

void TwinaxScreen::removeCharacter()
{
    Field* f = inputFieldAt(cursor_);
    if (f == nullptr) return operatorError(5);
    const auto end = cells_.begin() + f->start + f->typable();
    if (cells_.begin() + cursor_ >= end) return operatorError(11);
    std::copy(cells_.begin() + cursor_ + 1, end, cells_.begin() + cursor_);
    *(end - 1) = 0x00;
    f->ffw |= Field::kModified;
    exitRequired_ = false;
}

void TwinaxScreen::erase()
{
    for (Field& f : fields_)
        if (!f.bypass() && f.modified())
            std::fill(cells_.begin() + f.start, cells_.begin() + f.start + f.length, static_cast<uint8_t>(0x00));
    inserting_ = false;
    if (const Field* first = nextInput(size())) cursor_ = first->start;
    exitRequired_ = adjustPending_ = false;
}

void TwinaxScreen::tab(bool back)
{
    Field* f = inputFieldAt(cursor_);
    if (exitRequired_) return operatorError(18);
    if (back && f != nullptr && cursor_ != f->start) {
        cursor_ = f->start;
        return;
    }
    if (!mayLeave(f)) return;
    const Field* to = back ? nullptr : nextInput(cursor_);
    if (back)
        for (const Field& g : fields_)
            if (!g.bypass() && (g.start < cursor_ || to == nullptr || to->start >= cursor_)) to = &g;
    if (to != nullptr) cursor_ = to->start;
    adjustPending_ = false;
}

void TwinaxScreen::backspace()
{
    // On a last cell already typed the cursor is where it should be.
    if (exitRequired_) {
        exitRequired_ = false;
        return;
    }
    Field* f = inputFieldAt(cursor_);
    if (f == nullptr || cursor_ > f->start) return move(cursor_ - 1);
    const Field* before = nullptr;
    for (const Field& g : fields_)
        if (!g.bypass() && (g.start < cursor_ || before == nullptr || before->start >= cursor_)) before = &g;
    if (before != nullptr && mayLeave(f)) cursor_ = before->start + before->typable() - 1;
}

void TwinaxScreen::newLine()
{
    if (exitRequired_) return operatorError(18);
    if (!mayLeave(inputFieldAt(cursor_))) return;
    const Field* to = nextInput((cursor_ / cols() + 1) * cols() - 1);
    if (to != nullptr) cursor_ = to->start;
    adjustPending_ = false;
}

void TwinaxScreen::home()
{
    if (cursor_ == homePosition()) return aid(kAidRecordBackspace);
    if (mayLeave(inputFieldAt(cursor_))) homeCursor();
}

void TwinaxScreen::aid(uint8_t code)
{
    if (code != kAidAutoEnter) {
        if (inserting_ && !text_ && code != kAidEnter && functionKey(code) == 0) return operatorError(13);
        if (adjustPending_ && inputFieldAt(cursor_) != nullptr) return operatorError(20);
    }
    if (code == kAidEnter || code == kAidAutoEnter) {
        for (const Field& f : fields_) {
            const bool missing = !f.bypass() && (f.ffw & 0x0008) != 0 && !f.modified();
            if (!missing && !partlyFilled(f)) continue;
            cursor_ = f.start;
            return operatorError(missing ? 7 : 14);
        }
    }
    if (text_ && textKeys_) {
        const TextAnswer answer = textKeys_(Key::Aid, code);
        if (answer.error != 0) return operatorError(answer.error);
        if (answer.aid == 0) return;
    }
    aid_ = code;
    lock();
    exitRequired_ = adjustPending_ = false;
    if (reading_) deliver();
}

}  // namespace sim36::devices
