// Shows a twinax display station through SIM/36's console attachment, and
// turns what the operator does there into the station's keys.
//
// This is the opposite direction of the native path.  There, SSP's 5250
// data stream passes through the console attachment to the operator
// interface and to a TN5250 mirror client.  Here the work station
// controller's own code drives a display station model below the twinax
// adapter, and the station's regeneration buffer is what the operator sees:
// this host renders the buffer as a 5250 data stream (the changed rows, the
// cursor) and sends that to the same console attachment, so `show
// console`, `show console screen` and a TN5250 client all show it.  An Enter or PF
// key from either comes back as the station's key codes.
//
// The station's screen is 24 x 80 or, when the controller selects it,
// 27 x 132.  The wide screen goes out as the native path's wide displays
// do: a stream that starts with Clear Unit Alternate and addresses 27 rows
// of 132, which the console attachment passes to its TN5250 client
// unchanged (a client has to negotiate a 27 x 132 terminal type to show
// it, and the attachment tells the operator when one did not).  The
// attachment's own decoded image stays 24 x 80, so a client that attaches
// while the screen is wide is sent the whole wide screen again at the next
// poll.
//
// A 5250 client edits fields locally and sends only an AID key and the
// fields' contents, so the host gives it one input field: the one the
// cursor stands in on the station's screen, from the attribute byte before
// the cursor to the next attribute byte or the end of the row.  What the
// operator typed there comes back as the keys that type it, then the AID
// key's codes; Attn and Sys Req become the station's Attn and Sys Req keys.
//
// The host runs on the guest thread: the station calls it each time the
// controller polls, and the monitor calls `refresh` before showing the
// screen.  The native path is untouched; the machine builds this host only
// when its CSP is the microcode CSP.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "Host/StationBackend.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"

namespace sim36::machine {

class TwinaxConsoleHost final : public processors::microcode::TwinaxDisplayStation::Observer {
public:
    using Station = processors::microcode::TwinaxDisplayStation;

    TwinaxConsoleHost(Station& station, host::WorkstationBackend& backend);
    ~TwinaxConsoleHost() override;
    TwinaxConsoleHost(const TwinaxConsoleHost&) = delete;
    TwinaxConsoleHost& operator=(const TwinaxConsoleHost&) = delete;

    // TwinaxDisplayStation::Observer: take host input, repaint if changed.
    void polled(Station& station) override;

    // Repaint now if the screen changed since the last repaint.
    void refresh();
    // Repaint the whole screen whatever changed (a client attaching later
    // is given the console's image by the attachment itself).
    void repaintAll();
    // The attachment's screen was cleared behind this host's back (an IPL
    // ends the display session): paint everything at the next refresh.
    void forgetShown() { painted_ = false; }
    // Hand the operator's queued records to the station as keys.
    void takeInput();

    Station& station() { return station_; }
    long long repaints() const { return repaints_; }
    long long inputRecords() const { return inputRecords_; }
    long long ignoredRecords() const { return ignored_; }

    // The data stream that paints `rows` (true = repaint) of the station's
    // screen, places the cursor and unlocks a client's keyboard, ending with
    // a read command for its AID keys.
    // `clear` starts with Clear Unit, or Clear Unit Alternate when the
    // station's screen is 27 x 132; the rows run over the screen as it
    // stands (Station::screenRows()).
    using Rows = std::array<bool, Station::kWideRows>;
    static std::vector<uint8_t> dataStream(const Station& station, const Rows& rows, bool clear);

    // The input field a client is given: its first cell and its length,
    // the attribute byte in the cell before the first.  None (length 0)
    // when the cursor is hidden or no attribute byte comes before it on
    // its row.
    struct InputField {
        int start = 0;
        int length = 0;
        friend bool operator==(const InputField& a, const InputField& b)
        {
            return a.start == b.start && a.length == b.length;
        }
    };
    static InputField inputField(const Station& station);
    // The keys that make the field show `content` (EBCDIC, as a client
    // returns it): the characters from the first that differs from what
    // the station shows there to the last that is not blank.
    static std::vector<uint8_t> keysForContent(const Station& station, const InputField& field,
                                               const std::vector<uint8_t>& content);

private:
    void paint(bool all);

    Station& station_;
    host::WorkstationBackend& backend_;
    std::array<uint8_t, Station::kWideCells> shown_{};
    uint64_t shownGeneration_ = 0;
    bool painted_ = false;
    // An AID key came in and nothing has been painted since.
    bool clientLocked_ = false;
    // The screen size last painted, and the attachment's count of images
    // sent to a client at the last look.
    bool shownWide_ = false;
    long long imagesSeen_ = 0;
    InputField shownField_;
    long long repaints_ = 0;
    long long inputRecords_ = 0;
    long long ignored_ = 0;
};

}  // namespace sim36::machine
