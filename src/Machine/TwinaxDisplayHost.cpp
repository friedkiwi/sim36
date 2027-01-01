#include "Machine/TwinaxDisplayHost.h"

#include <algorithm>

#include "Host/DataStream5250.h"
#include "Storage/Ebcdic.h"

namespace sim36::machine {

namespace ds = host::ds5250;

TwinaxDisplayHost::TwinaxDisplayHost(Station& station, host::WorkstationBackend& backend)
    : station_(station), backend_(backend)
{
    station_.setObserver(this);
}

TwinaxDisplayHost::~TwinaxDisplayHost() { station_.setObserver(nullptr); }

void TwinaxDisplayHost::polled(Station&)
{
    if (wasSilent_) {
        // What was typed at a terminal that was off or testing itself went
        // nowhere.  The client gets the screen the terminal starts with.
        wasSilent_ = false;
        backend_.clearForPowerOff();
        painted_ = false;
    }
    takeInput();
    refresh();
}

void TwinaxDisplayHost::lineTold(Station&) { followClient(); }

void TwinaxDisplayHost::followClient()
{
    if (backend_.isConsoleAttachment()) return;
    // The latch a client's records raise serves the native controller.
    if (backend_.attentionPending()) backend_.takeAttentionPending();
    // `reset station`: the display goes off and on, its client stays and is
    // blank and locked until the display answers again.
    if (backend_.powerCyclePending() && backend_.takePowerOffPending()) {
        station_.setPower(false);
        station_.setPower(true);
        wasSilent_ = true;
        backend_.clearForPowerOff();
        return;
    }
    if (station_.silent()) wasSilent_ = true;
    // What a client that has gone left behind is nobody's.  Its latch can
    // come after the next client is there: that one's input stays, for its
    // arrival cleared the old one's.
    const bool left = backend_.powerOffPending() && backend_.takePowerOffPending();
    if (!clientReady()) {
        if (left) backend_.clearForPowerOff();
        return;
    }
    if (backend_.sessionsAccepted() == clientSeen_) return;
    clientSeen_ = backend_.sessionsAccepted();
    backend_.clearForPowerOff();
    paint(true);
}

bool TwinaxDisplayHost::clientReady() const { return backend_.attached() && backend_.ready(); }

void TwinaxDisplayHost::takeInput()
{
    host::WorkstationRecord r;
    // Which keys a record needs depends on where the cursor is: the keys
    // before it go first.
    while (station_.pendingKeys() == 0 && backend_.tryReceive(r)) {
        // A client locks its keyboard with each AID key it sends.
        clientLocked_ = true;
        // A 5250 input record is cursor (two bytes), AID, then each changed
        // field: Set Buffer Address, row, column and its contents.
        std::vector<uint8_t> codes;
        if (r.data.size() >= 3 && Station::aidCodes(r.data[2], codes)) {
            std::vector<uint8_t> keys;
            if (operatorError(station_)) Station::keyCodes("reset", keys);
            const std::vector<uint8_t> typed =
                keysForInput(station_, shownFields_, contents(station_, r.data, shownFields_), r.data[2]);
            keys.insert(keys.end(), typed.begin(), typed.end());
            station_.pressKeys(keys);
            inputRecords_++;
        } else {
            ignored_++;
        }
    }
    // Attn and Sys Req arrive out of band: they are the station's Attn key
    // and Shift with it.
    host::WorkstationRecordFlags flags;
    while (backend_.tryTakeUnsolicitedRequest(flags)) {
        std::vector<uint8_t> codes;
        const char* key = flags == host::WorkstationRecordFlags::SystemRequest ? "sysreq" : "attn";
        if (Station::keyCodes(key, codes)) {
            station_.pressKeys(codes);
            inputRecords_++;
        } else {
            ignored_++;
        }
    }
}

TwinaxDisplayHost::InputField TwinaxDisplayHost::inputField(const Station& station)
{
    InputField f;
    if (station.cursorHidden()) return f;
    const int cursor = station.cursor();
    if (cursor >= station.screenCells()) return f;
    const int cols = station.rowLength();
    const int rowStart = (cursor / cols) * cols;
    const int rowEnd = rowStart + cols;
    if (Station::isAttribute(station.screenCell(cursor))) return f;
    int attr = cursor - 1;
    while (attr >= rowStart && !Station::isAttribute(station.screenCell(attr))) attr--;
    if (attr < rowStart) return f;
    int end = cursor;
    while (end < rowEnd && !Station::isAttribute(station.screenCell(end))) end++;
    f.start = attr + 1;
    f.length = end - f.start;
    return f;
}

bool TwinaxDisplayHost::operatorError(const Station& station)
{
    // Write Control Data's cursor blink with the input inhibited indicator:
    // how the controller marks the place of an error.
    constexpr uint8_t kBlinkCursor = 0x20;
    constexpr uint8_t kInputInhibited = 0x02;
    return (station.controlByte() & kBlinkCursor) != 0 && (station.indicators() & kInputInhibited) != 0;
}

TwinaxDisplayHost::Fields TwinaxDisplayHost::formatTable(const Station& station,
                                                         const std::function<uint16_t(uint16_t)>& word, uint16_t address,
                                                         uint16_t* tableEnd)
{
    // An entry is the attribute byte's position, the field's length and its
    // field format word (01 in its first two bits), then any field control
    // words (10).  A word FFxx ends the table.
    Fields fields;
    const int cells = station.screenCells();
    int last = -1;
    uint32_t at = address;
    while (at + 3 <= 0xFFFF) {
        const int attribute = word(static_cast<uint16_t>(at));
        if ((attribute >> 8) == 0xFF) {
            if (tableEnd != nullptr) *tableEnd = static_cast<uint16_t>(at);
            return fields;
        }
        const int length = word(static_cast<uint16_t>(at + 1));
        const uint16_t format = word(static_cast<uint16_t>(at + 2));
        const int end = attribute + length + 1;
        if (attribute <= last || length == 0 || end > cells || (format & 0xC000) != InputField::kFormat ||
            !Station::isAttribute(station.screenCell(attribute)))
            return {};
        // A field runs to the next attribute byte and has none inside.
        for (int p = attribute + 1; p < end; p++)
            if (Station::isAttribute(station.screenCell(p))) return {};
        if (end < cells && !Station::isAttribute(station.screenCell(end))) return {};
        fields.push_back({attribute + 1, length, format});
        last = attribute + length;
        at += 3;
        while (at <= 0xFFFF && (word(static_cast<uint16_t>(at)) & 0xC000) == 0x8000) at++;
    }
    return {};
}

TwinaxDisplayHost::Fields TwinaxDisplayHost::stationTable(const Station& station,
                                                          const std::function<uint16_t(uint16_t)>& word,
                                                          uint8_t portAddress)
{
    // The block's first byte is the port and address; further on it has the
    // address of the station's table and that of the word that ends it.
    constexpr uint32_t kTable = 17;
    constexpr uint32_t kTableEnd = 19;
    for (uint32_t a = 0; a + kTableEnd <= 0xFFFF; a++) {
        if ((word(static_cast<uint16_t>(a)) >> 8) != portAddress) continue;
        const uint16_t table = word(static_cast<uint16_t>(a + kTable));
        const uint16_t last = word(static_cast<uint16_t>(a + kTableEnd));
        if (last <= table) continue;
        uint16_t end = 0;
        Fields fields = formatTable(station, word, table, &end);
        if (!fields.empty() && end == last) return fields;
    }
    return {};
}

TwinaxDisplayHost::Fields TwinaxDisplayHost::currentFields()
{
    const int cursor = station_.cursor();
    const auto input = [](Fields fields) {
        fields.erase(std::remove_if(fields.begin(), fields.end(),
                                    [](const InputField& f) { return (f.format & InputField::kBypass) != 0; }),
                     fields.end());
        return fields;
    };
    const auto cursorIn = [cursor](const Fields& fields) {
        return std::any_of(fields.begin(), fields.end(), [cursor](const InputField& f) { return f.holds(cursor); });
    };
    if (controllerWord_ && !station_.cursorHidden()) {
        // Two stations can show screens of the same shape: the station's own
        // block says which table is its own.
        const Fields own = stationTable(station_, controllerWord_, cablePosition_);
        if (!own.empty()) return input(own);
        Fields fields = input(formatTable(station_, controllerWord_, tableAddress_));
        if (cursorIn(fields)) return fields;
        // No such block: look for the table itself.
        // The first table that fits the screen and has the cursor in a field
        // is the one: a later one is the same table from its middle.
        for (uint32_t a = 0; a <= 0xFFFF; a++) {
            Fields found = input(formatTable(station_, controllerWord_, static_cast<uint16_t>(a)));
            if (!cursorIn(found)) continue;
            tableAddress_ = static_cast<uint16_t>(a);
            return found;
        }
        // The cursor keys can take the cursor out of the fields.
        if (!fields.empty()) return fields;
    }
    const InputField field = inputField(station_);
    return field.length > 0 ? Fields{field} : Fields{};
}

std::vector<TwinaxDisplayHost::Content> TwinaxDisplayHost::contents(const Station& station, const std::vector<uint8_t>& record,
                                                                    const Fields& fields)
{
    std::vector<Content> out;
    std::size_t i = 3;
    if (record.size() > i && record[i] != ds::kSetBufferAddress) {
        for (const InputField& f : fields) {
            const std::size_t end = i + static_cast<std::size_t>(f.length);
            if (end > record.size()) break;
            out.push_back({f.start, {record.begin() + static_cast<std::ptrdiff_t>(i),
                                     record.begin() + static_cast<std::ptrdiff_t>(end)}});
            i = end;
        }
        return out;
    }
    while (i + 2 < record.size() && record[i] == ds::kSetBufferAddress) {
        Content c;
        c.start = (record[i + 1] - 1) * station.rowLength() + record[i + 2] - 1;
        i += 3;
        while (i < record.size() && record[i] != ds::kSetBufferAddress) c.bytes.push_back(record[i++]);
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<uint8_t> TwinaxDisplayHost::keysForInput(const Station& station, const Fields& fields,
                                                     const std::vector<Content>& contents, uint8_t aid)
{
    std::vector<uint8_t> keys;
    const auto press = [&keys](const char* name) {
        std::vector<uint8_t> codes;
        if (Station::keyCodes(name, codes)) keys.insert(keys.end(), codes.begin(), codes.end());
    };
    const auto blank = [](uint8_t b) { return b == 0x00 || b == 0x40; };
    const int count = static_cast<int>(fields.size());
    int cursor = station.cursor();
    // Tab goes to the next field and wraps; Backtab first goes to the start
    // of the field the cursor is in.
    const auto goTo = [&](int target) {
        int in = -1;
        int next = 0;
        for (int i = 0; i < count; i++) {
            const InputField& f = fields[static_cast<std::size_t>(i)];
            if (f.holds(cursor)) in = i;
            if (f.start <= cursor) next = (i + 1) % count;
        }
        const int start = fields[static_cast<std::size_t>(target)].start;
        if (cursor == start) return;
        if (in == target) {
            press("backtab");
        } else {
            for (int i = next;; i = (i + 1) % count) {
                press("tab");
                if (i == target) break;
            }
        }
        cursor = start;
    };
    bool entered = false;
    for (const Content& c : contents) {
        int index = -1;
        for (int i = 0; i < count; i++)
            if (fields[static_cast<std::size_t>(i)].start == c.start) index = i;
        if (index < 0) continue;
        const InputField& f = fields[static_cast<std::size_t>(index)];
        const auto wanted = [&](int i) { return i < static_cast<int>(c.bytes.size()) ? c.bytes[static_cast<std::size_t>(i)] : uint8_t{0x00}; };
        bool same = true;
        int last = -1;       // the last cell to type
        int shownLast = -1;  // the last cell the station shows something in
        for (int i = 0; i < f.length; i++) {
            const uint8_t shown = station.screenCell(f.start + i);
            if (shown != wanted(i) && !(blank(shown) && blank(wanted(i)))) same = false;
            if (!blank(wanted(i))) last = i;
            if (!blank(shown)) shownLast = i;
        }
        if (same) continue;
        goTo(index);
        const bool isSigned = (f.format & InputField::kShiftMask) == InputField::kSignedNumeric;
        // The last cell of a signed field holds its sign and takes no digit.
        if (isSigned) last = std::min(last, f.length - 2);
        bool negative = false;
        for (int i = 0; i <= last; i++) {
            uint8_t b = blank(wanted(i)) ? uint8_t{0x40} : wanted(i);
            // A negative number comes back with zone D in its last digit.
            if (isSigned && i == last && b >= 0xD0 && b <= 0xD9) {
                negative = true;
                b = static_cast<uint8_t>(b | 0xF0);
            }
            const std::string ch = b == 0x40 ? std::string(" ") : storage::Ebcdic::toAscii(&b, 1);
            std::vector<uint8_t> codes;
            if (!ch.empty() && Station::scanCodesForChar(ch[0], codes)) keys.insert(keys.end(), codes.begin(), codes.end());
        }
        const bool full = last == f.length - 1;
        const int adjust = f.format & InputField::kAdjustMask;
        // Right adjust (5 zero fill, 6 blank fill) is done by Field Exit.
        const bool needsExit = (f.format & InputField::kFieldExitRequired) != 0 || adjust == 5 || adjust == 6 || isSigned;
        const int next = fields[static_cast<std::size_t>((index + 1) % count)].start;
        if (needsExit || (!full && shownLast > last)) {
            // Field Exit clears the rest of the field and leaves it.
            press(negative ? "fieldminus" : "fieldexit");
            cursor = next;
            entered = (f.format & InputField::kAutoEnter) != 0;
        } else if (full) {
            cursor = next;
            entered = (f.format & InputField::kAutoEnter) != 0;
        } else {
            cursor = f.start + last + 1;
        }
    }
    // An auto enter field sends its own Enter when it is left.
    constexpr uint8_t kEnterAid = 0xF1;
    std::vector<uint8_t> codes;
    if (!(entered && aid == kEnterAid) && Station::aidCodes(aid, codes)) keys.insert(keys.end(), codes.begin(), codes.end());
    return keys;
}

void TwinaxDisplayHost::refresh()
{
    // A client that attached to the console was given the attachment's decoded image,
    // which is 24 x 80: a wide screen goes to it again, whole.
    if (!clientReady()) {
        // Nobody watches this display: the next client gets it whole.
        painted_ = false;
        return;
    }
    const long long images = backend_.consoleImagesPresented();
    const bool imageSent = images != imagesSeen_;
    imagesSeen_ = images;
    if (!painted_ || (imageSent && station_.wide())) {
        paint(true);
        return;
    }
    // Keys that changed nothing on the screen still have to unlock the
    // client's keyboard once the controller has them all.
    if (station_.screenGeneration() != shownGeneration_ || (clientLocked_ && station_.pendingKeys() == 0)) paint(false);
}

void TwinaxDisplayHost::repaintAll() { paint(true); }

void TwinaxDisplayHost::paint(bool all)
{
    // New input fields need a fresh format table: everything is painted.
    Fields fields = currentFields();
    if (fields != shownFields_) all = true;
    shownFields_ = std::move(fields);
    // A new screen size is a new screen: Clear Unit or Clear Unit
    // Alternate, and every row.
    if (station_.wide() != shownWide_) all = true;
    shownWide_ = station_.wide();
    const int cols = station_.rowLength();
    Rows rows{};
    for (int r = 0; r < station_.screenRows(); r++) {
        bool changed = all;
        for (int c = 0; c < cols && !changed; c++)
            changed = station_.cell(r, c) != shown_[static_cast<std::size_t>(r * cols + c)];
        rows[static_cast<std::size_t>(r)] = changed;
    }
    shownGeneration_ = station_.screenGeneration();
    // A change of cursor or control byte alone still repaints, with no row.
    std::vector<uint8_t> s = dataStream(station_, rows, all, shownFields_);
    backend_.sendPut(s.data(), 0, static_cast<int>(s.size()), true);
    for (int p = 0; p < station_.screenCells(); p++) shown_[static_cast<std::size_t>(p)] = station_.screenCell(p);
    painted_ = true;
    clientLocked_ = false;
    repaints_++;
}

std::vector<uint8_t> TwinaxDisplayHost::dataStream(const Station& station, const Rows& rows, bool clear, const Fields& fields)
{
    std::vector<uint8_t> s;
    if (clear) s.insert(s.end(), {ds::kEsc, station.wide() ? ds::kClearUnitAlternate : ds::kClearUnit});
    if (clear && station.wide()) s.push_back(0x00);   // Clear Unit Alternate has a parameter
    // The second control byte unlocks the keyboard.  A client also moves its
    // cursor to the Insert Cursor position only when it does.
    s.insert(s.end(), {ds::kEsc, ds::kWriteToDisplay, 0x00, 0x08});
    const int cols = station.rowLength();
    for (int r = 0; r < station.screenRows(); r++) {
        if (!rows[static_cast<std::size_t>(r)]) continue;
        // Each row from its first cell: SBA rows and columns count from 1.
        s.insert(s.end(), {ds::kSetBufferAddress, static_cast<uint8_t>(r + 1), 1});
        for (int c = 0; c < cols; c++) {
            const uint8_t b = station.cell(r, c);
            const auto field = std::find_if(fields.begin(), fields.end(),
                                            [&](const InputField& f) { return f.start - 1 == r * cols + c; });
            if (field != fields.end())
                // An input field's attribute byte: a Start of Field with
                // its format word, the station's attribute and its length.
                s.insert(s.end(), {ds::kStartOfField, static_cast<uint8_t>(field->format >> 8),
                                   static_cast<uint8_t>(field->format & 0xFF), b, static_cast<uint8_t>(field->length >> 8),
                                   static_cast<uint8_t>(field->length & 0xFF)});
            else if (ds::isOrder(b))
                // A byte that reads as an order is written by a Repeat to
                // Address that ends on its own cell.
                s.insert(s.end(), {ds::kRepeatToAddress, static_cast<uint8_t>(r + 1), static_cast<uint8_t>(c + 1), b});
            else
                s.push_back(b);
        }
    }
    s.insert(s.end(), {ds::kInsertCursor, static_cast<uint8_t>(station.cursorRow() + 1),
                       static_cast<uint8_t>(station.cursorCol() + 1)});
    // An operator error: the code on the station's message line, which the
    // client shows until its Reset key.
    if (operatorError(station)) {
        std::vector<uint8_t> text;
        for (int c = 0; c < Station::kMessageLine; c++) {
            const uint8_t b = station.messageLineCell(c);
            if (Station::isAttribute(b) && Station::isNonDisplay(b)) break;
            text.push_back(b < 0x40 ? uint8_t{0x40} : b);
        }
        while (!text.empty() && text.back() == 0x40) text.pop_back();
        if (!text.empty()) {
            s.insert(s.end(), {ds::kEsc, ds::kWriteErrorCode});
            s.insert(s.end(), text.begin(), text.end());
        }
    }
    // Read MDT Fields, so a TN5250 client sends its AID keys back, and the
    // fields it changed with their addresses.
    s.insert(s.end(), {ds::kEsc, ds::kReadMdtFields, 0x00, 0x00});
    return s;
}

}  // namespace sim36::machine
