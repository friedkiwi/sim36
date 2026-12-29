#include "Machine/TwinaxConsoleHost.h"

#include <algorithm>

#include "Host/DataStream5250.h"
#include "Storage/Ebcdic.h"

namespace sim36::machine {

namespace ds = host::ds5250;

TwinaxConsoleHost::TwinaxConsoleHost(Station& station, host::WorkstationBackend& backend)
    : station_(station), backend_(backend)
{
    station_.setObserver(this);
}

TwinaxConsoleHost::~TwinaxConsoleHost() { station_.setObserver(nullptr); }

void TwinaxConsoleHost::polled(Station&)
{
    takeInput();
    refresh();
}

void TwinaxConsoleHost::takeInput()
{
    host::WorkstationRecord r;
    while (backend_.tryReceive(r)) {
        // A client locks its keyboard with each AID key it sends.
        clientLocked_ = true;
        // A 5250 input record is cursor (two bytes), AID, then the input
        // field's contents when the client sends them.
        std::vector<uint8_t> codes;
        if (r.data.size() >= 3 && Station::aidCodes(r.data[2], codes)) {
            const std::vector<uint8_t> content(r.data.begin() + 3, r.data.end());
            std::vector<uint8_t> typed = keysForContent(station_, shownField_, content);
            typed.insert(typed.end(), codes.begin(), codes.end());
            station_.pressKeys(typed);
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

TwinaxConsoleHost::InputField TwinaxConsoleHost::inputField(const Station& station)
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

std::vector<uint8_t> TwinaxConsoleHost::keysForContent(const Station& station, const InputField& field,
                                                       const std::vector<uint8_t>& content)
{
    std::vector<uint8_t> keys;
    if (field.length == 0 || content.empty()) return keys;
    auto blank = [](uint8_t b) { return b == 0x00 || b == 0x40; };
    const int n = std::min<int>(field.length, static_cast<int>(content.size()));
    int last = n - 1;
    while (last >= 0 && blank(content[static_cast<std::size_t>(last)])) last--;
    int first = 0;
    while (first <= last) {
        const uint8_t shown = station.screenCell(field.start + first);
        const uint8_t typed = content[static_cast<std::size_t>(first)];
        if (shown != typed && !(blank(shown) && blank(typed))) break;
        first++;
    }
    for (int i = first; i <= last; i++) {
        const uint8_t b = content[static_cast<std::size_t>(i)];
        const std::string ch = blank(b) ? std::string(" ") : storage::Ebcdic::toAscii(&b, 1);
        std::vector<uint8_t> codes;
        if (!ch.empty() && Station::scanCodesForChar(ch[0], codes)) keys.insert(keys.end(), codes.begin(), codes.end());
    }
    return keys;
}

void TwinaxConsoleHost::refresh()
{
    // A client that attached was given the attachment's decoded image,
    // which is 24 x 80: a wide screen goes to it again, whole.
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

void TwinaxConsoleHost::repaintAll() { paint(true); }

void TwinaxConsoleHost::paint(bool all)
{
    // A new input field needs a fresh format table: everything is painted.
    const InputField field = inputField(station_);
    if (!(field == shownField_)) all = true;
    shownField_ = field;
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
    std::vector<uint8_t> s = dataStream(station_, rows, all);
    backend_.sendPut(s.data(), 0, static_cast<int>(s.size()), true);
    for (int p = 0; p < station_.screenCells(); p++) shown_[static_cast<std::size_t>(p)] = station_.screenCell(p);
    painted_ = true;
    clientLocked_ = false;
    repaints_++;
}

std::vector<uint8_t> TwinaxConsoleHost::dataStream(const Station& station, const Rows& rows, bool clear)
{
    std::vector<uint8_t> s;
    const InputField field = inputField(station);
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
            if (field.length > 0 && r * cols + c == field.start - 1)
                // The input field's attribute byte: a Start of Field with
                // no flags in its format word, the station's attribute and
                // the field's length.
                s.insert(s.end(), {ds::kStartOfField, 0x40, 0x00, b, static_cast<uint8_t>(field.length >> 8),
                                   static_cast<uint8_t>(field.length & 0xFF)});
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
    // Read Input Fields, so a TN5250 client sends its AID keys back.
    s.insert(s.end(), {ds::kEsc, ds::kReadInputFields, 0x00, 0x00});
    return s;
}

}  // namespace sim36::machine
