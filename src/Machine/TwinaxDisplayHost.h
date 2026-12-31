// Shows a twinax display station through its SIM/36 host end, and turns what
// the operator does there into the station's keys.  The host end is the
// console attachment for the console, and a TN5250 client's session for
// every other display.
//
// This is the opposite direction of the native path.  There, SSP's 5250
// data stream passes through the host end to the operator interface and to
// a TN5250 client.  Here the work station controller's own code drives a
// display station model below the twinax adapter, and the station's
// regeneration buffer is what the operator sees: this host renders the
// buffer as a 5250 data stream (the changed rows, the cursor) and sends that
// to the same host end, so `show console`, `show console screen` and a TN5250
// client all show it.  An Enter or PF key from either comes back as the
// station's key codes.
//
// The station is a terminal that is always switched on, like the console: a
// TN5250 client that attaches is given the whole screen as it stands, and one
// that leaves changes nothing on the cable.  The sockets' threads only set
// the host end's latches; a new client is noticed here, on the guest thread,
// when the adapter tells the line's time.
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
// contents of the fields it changed, so the host gives it the input fields
// the controller works with: the format table the controller's code keeps
// in its storage.  Without one that fits the screen the client gets one
// field, the one the cursor stands in, from the attribute byte before the
// cursor to the next attribute byte or the end of the row.  What the
// operator typed comes back as the keys that go to each field and type it,
// then the AID key's codes; Attn and Sys Req become the station's Attn and
// Sys Req keys.
//
// When the controller refuses a key it shows a code on the station's
// message line and takes no key but Reset.  The client gets the code as an
// operator error, and its next input goes to the station after a Reset.
//
// The host runs on the guest thread: the station calls it when it is told the
// line's time and each time the controller polls, and the monitor calls
// `refresh` before showing the screen.  The native path is untouched; the
// machine builds these hosts, one a display, only when its CSP is the
// microcode CSP.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "Host/StationBackend.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"

namespace sim36::machine {

class TwinaxDisplayHost final : public processors::microcode::TwinaxDisplayStation::Observer {
public:
    using Station = processors::microcode::TwinaxDisplayStation;

    TwinaxDisplayHost(Station& station, host::WorkstationBackend& backend);
    ~TwinaxDisplayHost() override;
    TwinaxDisplayHost(const TwinaxDisplayHost&) = delete;
    TwinaxDisplayHost& operator=(const TwinaxDisplayHost&) = delete;

    // TwinaxDisplayStation::Observer: take host input, repaint if changed.
    void polled(Station& station) override;
    // Look whether a new client has attached.
    void lineTold(Station& station) override;
    void followClient();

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
    // How to read the controller's storage, a word at a time.  Without it a
    // client gets only the field the cursor stands in.
    void setControllerStorage(std::function<uint16_t(uint16_t)> word) { controllerWord_ = std::move(word); }
    // The station's port and address on the cabling, as the controller's
    // storage has them: port in the high hex digit.
    void setCablePosition(uint8_t portAddress) { cablePosition_ = portAddress; }
    uint8_t cablePosition() const { return cablePosition_; }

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

    // An input field a client is given: its first cell, its length and its
    // field format word; the attribute byte is the cell before the first.
    struct InputField {
        // Field format word bits.
        static constexpr uint16_t kFormat = 0x4000;
        static constexpr uint16_t kBypass = 0x2000;
        static constexpr uint16_t kModified = 0x0800;
        static constexpr uint16_t kShiftMask = 0x0700;
        static constexpr uint16_t kSignedNumeric = 0x0700;
        static constexpr uint16_t kAutoEnter = 0x0080;
        static constexpr uint16_t kFieldExitRequired = 0x0040;
        static constexpr uint16_t kAdjustMask = 0x0007;

        int start = 0;
        int length = 0;
        uint16_t format = kFormat;

        bool holds(int position) const { return position >= start && position < start + length; }
        // The modified bit comes and goes as the field is typed in: it does
        // not make another field.
        friend bool operator==(const InputField& a, const InputField& b)
        {
            return a.start == b.start && a.length == b.length && (a.format | kModified) == (b.format | kModified);
        }
    };
    using Fields = std::vector<InputField>;
    // The field the cursor stands in, read off the screen.  None (length 0)
    // when the cursor is hidden or no attribute byte comes before it on
    // its row.
    static InputField inputField(const Station& station);
    // The format table at `address` of the controller's storage: every
    // field in it, or none when there is no table there or the screen's
    // attribute bytes are not where its fields begin and end.
    // `end` receives where the word that ends the table is.
    static Fields formatTable(const Station& station, const std::function<uint16_t(uint16_t)>& word, uint16_t address,
                              uint16_t* end = nullptr);
    // The format table of the station at `portAddress`, by the block the
    // controller keeps for each station; none when no block names one that
    // fits the screen.
    static Fields stationTable(const Station& station, const std::function<uint16_t(uint16_t)>& word,
                               uint8_t portAddress);
    static std::vector<uint8_t> dataStream(const Station& station, const Rows& rows, bool clear, const Fields& fields);

    // A field a client sent back: where its contents start, and the bytes.
    struct Content {
        int start = 0;
        std::vector<uint8_t> bytes;
    };
    // The fields of an input record, after its cursor and AID bytes.  A
    // client's record gives each field's address; the monitor's console sends
    // the contents of all of `fields`, one after the other.
    static std::vector<Content> contents(const Station& station, const std::vector<uint8_t>& record, const Fields& fields);
    // The keys that make the fields show `contents`, going from field to
    // field as the controller moves the cursor, then the AID key's codes.
    static std::vector<uint8_t> keysForInput(const Station& station, const Fields& fields,
                                             const std::vector<Content>& contents, uint8_t aid);
    // The controller refused a key and waits for Reset.
    static bool operatorError(const Station& station);

private:
    void paint(bool all);
    // Somebody to paint for: the console always, else a negotiated client.
    bool clientReady() const;
    // The input fields of the screen as it stands, protected ones left out.
    Fields currentFields();

    Station& station_;
    host::WorkstationBackend& backend_;
    std::array<uint8_t, Station::kWideCells> shown_{};
    uint64_t shownGeneration_ = 0;
    bool painted_ = false;
    // The station was silent at the last look, and has not been polled since.
    bool wasSilent_ = false;
    // The backend's count of sessions at the last client painted for.
    long long clientSeen_ = 0;
    // An AID key came in and nothing has been painted since.
    bool clientLocked_ = false;
    // The screen size last painted, and the attachment's count of images
    // sent to a client at the last look.
    bool shownWide_ = false;
    long long imagesSeen_ = 0;
    Fields shownFields_;
    std::function<uint16_t(uint16_t)> controllerWord_;
    uint8_t cablePosition_ = 0;
    // Where the last format table found by its fit to the screen was.
    uint16_t tableAddress_ = 0;
    long long repaints_ = 0;
    long long inputRecords_ = 0;
    long long ignored_ = 0;
};

}  // namespace sim36::machine
