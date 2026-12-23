#include "Machine/TwinaxConsoleHost.h"

#include "Host/DataStream5250.h"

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
        // A 5250 input record is cursor (two bytes), AID, then fields.  The
        // station's screen has no fields of its own, so only the key counts.
        uint8_t code = 0;
        if (r.data.size() >= 3 && Station::scanCodeForAid(r.data[2], code)) {
            station_.pressKey(code);
            inputRecords_++;
        } else {
            ignored_++;
        }
    }
    // Attn and Sys Req arrive out of band; the model has no scan code for
    // either, so they are taken and counted rather than left parked.
    host::WorkstationRecordFlags flags;
    while (backend_.tryTakeUnsolicitedRequest(flags)) ignored_++;
}

void TwinaxConsoleHost::refresh()
{
    if (!painted_) {
        paint(true);
        return;
    }
    if (station_.screenGeneration() != shownGeneration_) paint(false);
}

void TwinaxConsoleHost::repaintAll() { paint(true); }

void TwinaxConsoleHost::paint(bool all)
{
    std::array<bool, Station::kRows> rows{};
    for (int r = 0; r < Station::kRows; r++) {
        bool changed = all;
        for (int c = 0; c < Station::kCols && !changed; c++)
            changed = station_.cell(r, c) != shown_[static_cast<std::size_t>(r * Station::kCols + c)];
        rows[static_cast<std::size_t>(r)] = changed;
    }
    shownGeneration_ = station_.screenGeneration();
    // A change of cursor or control byte alone still repaints, with no row.
    std::vector<uint8_t> s = dataStream(station_, rows, all);
    backend_.sendPut(s.data(), 0, static_cast<int>(s.size()), true);
    shown_ = station_.buffer();
    painted_ = true;
    repaints_++;
}

std::vector<uint8_t> TwinaxConsoleHost::dataStream(const Station& station, const std::array<bool, Station::kRows>& rows,
                                                   bool clear)
{
    std::vector<uint8_t> s;
    if (clear) s.insert(s.end(), {ds::kEsc, ds::kClearUnit});
    s.insert(s.end(), {ds::kEsc, ds::kWriteToDisplay, 0x00, 0x00});
    for (int r = 0; r < Station::kRows; r++) {
        if (!rows[static_cast<std::size_t>(r)]) continue;
        // Each row from its first cell: SBA rows and columns count from 1.
        s.insert(s.end(), {ds::kSetBufferAddress, static_cast<uint8_t>(r + 1), 1});
        for (int c = 0; c < Station::kCols; c++) {
            const uint8_t b = station.cell(r, c);
            if (ds::isOrder(b))
                // A byte that reads as an order is written by a Repeat to
                // Address that ends on its own cell.
                s.insert(s.end(), {ds::kRepeatToAddress, static_cast<uint8_t>(r + 1), static_cast<uint8_t>(c + 1), b});
            else
                s.push_back(b);
        }
    }
    s.insert(s.end(), {ds::kInsertCursor, static_cast<uint8_t>(station.cursorRow() + 1),
                       static_cast<uint8_t>(station.cursorCol() + 1)});
    // Read Input Fields, so a TN5250 client unlocks its keyboard and sends
    // its AID keys back.
    s.insert(s.end(), {ds::kEsc, ds::kReadInputFields, 0x00, 0x00});
    return s;
}

}  // namespace sim36::machine
