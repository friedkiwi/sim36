// A 5250 display station on the twinax cable: the console (work station 0 on
// port 0) or any other display, when the work station controller runs its own
// code (docs/hardware-csp.md section 9.4, option C).
//
// What a display station holds, as the controller drives it: a
// regeneration buffer of one byte a screen position (EBCDIC characters, and
// attribute bytes x'20'-x'3F' that govern the cells after them), three
// counters into it (the address counter where reads and writes happen, the
// reference counter that ends a clear or a move, and the cursor), a control
// byte (cursor and blink settings, the alarm, the exception reset), the
// indicator lights, and a keyboard whose keys go back as scan codes.  The
// controller formats screens itself; the station knows nothing of fields.
//
// The command set and the poll status follow the public 5250 twinax
// protocol as a working open-source controller (inmbolmie's 5250 USB
// converter) drives real 5251, 3180 and 3477 displays.  Its rules are
// INFERRED or ASSUMED; docs/hardware-csp.md section 18.3 lists each with its
// grade.  Commands the model does not carry out are counted, never guessed.
//
// Thread use: the adapter calls `receive` on the guest thread.  Keys may be
// pressed from any thread; everything else is the guest thread's.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Processors/Microcode/TwinaxStation.h"
#include "Processors/Microcode/CspArchive.h"

namespace sim36::processors::microcode {

class TwinaxDisplayStation final : public TwinaxStation {
public:
    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);
    static constexpr int kRows = 24;
    static constexpr int kCols = 80;
    static constexpr int kCells = kRows * kCols;
    // The presentation space the station's addresses run over: the 24 x
    // 80 screen and, after it, an 80-position message line (1920-1999).
    // Addresses wrap at its end, not at the screen's.  The message line is
    // kept but not drawn; buffer() and cell() are the screen alone.
    static constexpr int kPresentationSpace = 2000;
    static constexpr int kMessageLine = kPresentationSpace - kCells;
    // Write Control Data's second byte with bit 08 selects 27 x 132: a
    // 3696-position space, the 3564 cells of the screen and its message
    // line at 3564-3695.  The screen is then 27 rows of 132 positions, and
    // that is what the station shows (the screen accessors below follow
    // the mode; `buffer()` stays the first 1920 positions).
    static constexpr int kWidePresentationSpace = 3696;
    static constexpr int kWideRows = 27;
    static constexpr int kWideCols = 132;
    static constexpr int kWideCells = kWideRows * kWideCols;
    static constexpr uint8_t kControl2Wide = 0x08;
    bool wide() const { return (control2_ & kControl2Wide) != 0; }
    int presentationSpace() const { return wide() ? kWidePresentationSpace : kPresentationSpace; }
    int rowLength() const { return wide() ? kWideCols : kCols; }
    // The screen as it stands: 24 x 80, or 27 x 132 in the wide mode.
    int screenRows() const { return wide() ? kWideRows : kRows; }
    int screenCells() const { return screenRows() * rowLength(); }

    // The station command codes (the command frame's data byte).
    enum Command : uint8_t {
        kReadActivate = 0x00,
        kWriteActivate = 0x01,
        kReset = 0x02,
        kInsertCharacter = 0x03,
        kWriteControlData = 0x05,
        kMoveData = 0x06,
        kLoadReferenceCounter = 0x07,
        // The searches: 04 from the address counter to the end of the
        // presentation space for an attribute byte, 14 from the address
        // counter to the reference counter for a null.
        kSearchNextAttribute = 0x04,
        kSearchNextNull = 0x14,
        // Load Shadow Cursor: one operand (a row, 0 for none).  Taken and
        // not shown: the display draws no second cursor here.
        kLoadShadowCursor = 0x0F,
        kReadData = 0x08,
        kReadToEndOfLine = 0x0A,
        // Read Device ID and its relatives: commands whose low five bits
        // are 0C queue one identification byte for Read Activate; 1C, Read
        // Registers, with bit 60 (7C) queues the counters.
        kReadDeviceId = 0x0C,
        kReadKeyboardId = 0x2C,
        kReadModelId = 0x8C,
        kReadExtendedId = 0x88,
        // A read with bit 10: the work station controller's code loads the
        // address and reference counters around an input field, sends it,
        // and takes the field's cells with Read Activate.
        kReadDataModified = 0x1A,
        kPoll = 0x10,
        kWriteDataLoadCursor = 0x11,
        kClear = 0x12,
        kSetMode = 0x13,
        kLoadAddressCounter = 0x15,
        kLoadCursorRegister = 0x17,
        kReadFieldImmediate = 0x19,
        kReadRegisters = 0x1C,
        kWriteImmediateData = 0x1D,
        kAcknowledge = 0x30,
        // The command byte's bits 40 and 80 modify a command (as 45 and 51
        // do 05 and 11).  The work station controller's code polls the
        // console with 70, acknowledge with bit 40; the station answers it
        // as it answers 30.
        kAcknowledgeModified = 0x70,
        // Poll with bit 40, which the same code sends once the console is
        // set up, is answered as a poll.
        kPollModified = 0x50,
        kWriteControlDataIndicators = 0x45,
        kWriteDataLoadCursorIndicators = 0x51,
        kEndOfQueue = 0x62,
        kResetMagneticStripeReader = 0x92,
        kResetLightPen = 0xA2,
    };

    // The poll answer's status byte.
    static constexpr uint8_t kStatusBusy = 0x80;
    static constexpr uint8_t kStatusLineParity = 0x40;
    // Changes with every poll answer, whatever else the answer says.
    static constexpr uint8_t kStatusAlternate = 0x20;
    static constexpr uint8_t kStatusOutstanding = 0x10;
    static constexpr uint8_t kStatusExceptionMask = 0x0E;
    static constexpr uint8_t kStatusResponseLevel = 0x01;
    // Exception status 7: powered on, mode not yet set.
    static constexpr uint8_t kExceptionPowerOn = 7;
    // A search that found nothing (status 02) or was given a reference
    // counter before the address counter (status 0C); 0C also refuses a
    // Move Data given a register outside the presentation space.
    static constexpr uint8_t kExceptionSearchNotFound = 1;
    static constexpr uint8_t kExceptionSearchRange = 6;
    // A write or a Move Data that ran past the end of the presentation
    // space (status 0A).
    static constexpr uint8_t kExceptionOverrun = 5;

    // What the identification reads return.
    static constexpr uint8_t kDeviceIdDisplay = 0xC2;
    static constexpr uint8_t kKeyboardIdTypewriter = 0x02;
    static constexpr uint8_t kModelIdMonochrome = 0x24;

    // The control byte (Write Control Data).
    static constexpr uint8_t kControlHideCursor = 0x80;
    static constexpr uint8_t kControlSecondFrame = 0x40;
    static constexpr uint8_t kControlCursorBlink = 0x20;
    static constexpr uint8_t kControlTextBlink = 0x10;
    static constexpr uint8_t kControlReverseImage = 0x08;
    static constexpr uint8_t kControlResetException = 0x04;
    static constexpr uint8_t kControlClickerOff = 0x02;
    static constexpr uint8_t kControlAlarm = 0x01;

    // Told about the station's life on the guest thread: the console host
    // takes host input and repaints the screen from here.
    class Observer {
    public:
        virtual ~Observer() = default;
        // The controller is about to poll the station.
        virtual void polled(TwinaxDisplayStation& station) = 0;
        // The line's time was told, polled or not.
        virtual void lineTold(TwinaxDisplayStation& station) { (void)station; }
    };

    explicit TwinaxDisplayStation(uint8_t address = 0);

    // ---- TwinaxStation --------------------------------------------------
    uint8_t address() const override { return address_; }
    bool present() const override { return powered_; }
    std::vector<TwinaxFrame> receive(const std::vector<uint8_t>& frames) override;
    void setPower(bool on) override;
    // The display keeps its own watch on the line, on the line's time: every
    // check period it looks whether it has been polled since the last
    // check.  A poll sets the number of quiet checks it allows; each check
    // with no poll takes one off, and the check after the last one resets
    // the display (`lineReset`), unless it already shows power-on status.
    // Polls and acknowledges count, with or without the modifier bit 40;
    // other commands do not.  So a display reset itself 2.6 to 2.8 s after
    // the last poll.
    void lineTime(uint64_t now) override;
    // The polls answered busy after a Write Activate's data: one with
    // status bit 20 on and one with it off, in either order.
    static constexpr int kStoreBusyPolls = 2;
    // The check period, guest time in tenths of a nanosecond: 200 ms.
    static constexpr uint64_t kLineCheckPeriod = 2000000000ULL;
    // Quiet checks allowed after a poll.
    static constexpr int kQuietChecks = 12;
    // Checks a display stays silent after a reset: 9 s.
    static constexpr int kSilentChecks = 45;
    // Checks a display stays silent after it is switched on, while it runs
    // its power-on test: 6.2 s.  Its first answer then is power-on status.
    // A new station is one switched on well before the machine was.
    static constexpr int kPowerOnSilentChecks = 31;
    // True while the display recovers from a reset, or tests itself after it
    // was switched on, and answers nothing.
    bool silent() const { return silentChecks_ > 0; }

    void setObserver(Observer* observer) { observer_ = observer; }
    // Told about every message on the guest thread: what the controller
    // sent (command first) and what the station answered.  The machine
    // feeds `trace ws` from here.  Asked first whether anyone listens, so
    // a quiet log costs one call.
    using MessageLog = std::function<void(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer)>;
    void setMessageLog(std::function<bool()> enabled, MessageLog log)
    {
        logEnabled_ = std::move(enabled);
        log_ = std::move(log);
    }
    // One message as a log line: "10 -> 00@0" style, hex bytes, the
    // answer's frames as data@address.
    static std::string messageText(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer);
    // The same with the command's name given (a printer has its own).
    static std::string messageText(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer,
                                   const char* name);

    // ---- the screen -----------------------------------------------------
    // The first 1920 positions: the whole 24 x 80 screen.
    const std::array<uint8_t, kCells>& buffer() const { return buffer_; }
    // A cell of the screen as it stands (rows of `rowLength()` positions),
    // and a screen position, 0 to screenCells() - 1.
    uint8_t cell(int row, int col) const { return at(row * rowLength() + col); }
    uint8_t screenCell(int position) const { return at(position); }
    uint16_t addressCounter() const { return addressCounter_; }
    uint16_t referenceCounter() const { return referenceCounter_; }
    uint16_t cursor() const { return cursor_; }
    int cursorRow() const { return cursor_ / rowLength(); }
    int cursorCol() const { return cursor_ % rowLength(); }
    uint8_t controlByte() const { return control_; }
    // Write Control Data's second byte (sent when the first has bit 40).
    uint8_t controlByte2() const { return control2_; }
    uint8_t messageLineCell(int col) const { return messageLine_[static_cast<std::size_t>(col)]; }
    uint8_t indicators() const { return indicators_; }
    uint8_t mode() const { return mode_; }
    uint8_t exceptionStatus() const { return exception_; }
    bool cursorHidden() const { return (control_ & kControlHideCursor) != 0; }
    // The status byte the next poll answers with, without the poll.
    uint8_t pollStatus() const;
    // Bumped by every change to what the screen shows (buffer, cursor,
    // control byte, indicators); the host repaints when it moves.
    uint64_t screenGeneration() const { return generation_; }

    // How a cell reads as text: attribute bytes, nulls and the other codes
    // below x'40' are blanks, and so is a cell an attribute makes
    // nondisplay.  With `markReverse`, a blank in reverse image (how a
    // display draws a solid block) is '#'.
    std::string renderText(bool markReverse = false) const;
    std::string renderRow(int row, bool markReverse = false) const;
    // The attribute governing a cell: the nearest attribute byte before it,
    // wrapping at the end of the screen; x'20' (normal) when there is none.
    uint8_t attributeAt(int position) const;
    static bool isAttribute(uint8_t b) { return b >= 0x20 && b <= 0x3F; }
    static bool isNonDisplay(uint8_t attribute) { return (attribute & 0x07) == 0x07; }
    static bool isReverseImage(uint8_t attribute) { return !isNonDisplay(attribute) && (attribute & 0x01) != 0; }

    // ---- the keyboard ---------------------------------------------------
    // The station's keyboard is the 122-key typewriter keyboard (keyboard
    // ID 02): one code a key position; Shift goes as a key of its own,
    // pressed (57) and released (D7) around the shifted key; the command
    // keys (PF1-PF24) go as the CMD code 6F and then a digit-row key's code.
    static constexpr uint8_t kShiftMake = 0x57;
    static constexpr uint8_t kShiftBreak = 0xD7;
    static constexpr uint8_t kCommandPrefix = 0x6F;
    // Queue a key's scan code, or a key's codes in order; any thread.
    void pressKey(uint8_t scanCode);
    void pressKeys(const std::vector<uint8_t>& codes);
    // Queue the scan codes that type `text` on the station's keyboard.
    // False, and nothing queued, when a character has no key.
    bool typeText(const std::string& text);
    // The codes a named key sends ("Enter", "PF1", "FieldExit", "Attn") or
    // a single character; false when there is none.
    static bool keyCodes(const std::string& name, std::vector<uint8_t>& codes);
    static bool scanCodesForChar(char ch, std::vector<uint8_t>& codes);
    // The codes of the key a TN5250 client reports by its 5250 AID byte
    // (Enter, PF1-PF24, Help, Print, Roll Up and Down, Clear); false for
    // an AID with no key here.
    static bool aidCodes(uint8_t aid, std::vector<uint8_t>& codes);
    // The key names `keyCodes` knows, for help and errors.
    static std::string keyNames();
    int pendingKeys() const;

    // ---- accounting -----------------------------------------------------
    // Messages received, by command code.
    const std::map<uint8_t, long long>& commandCounts() const { return commandCounts_; }
    // Commands received that the model does not carry out, by code.
    const std::map<uint8_t, long long>& unmodelledCounts() const { return unmodelled_; }
    long long polls() const { return polls_; }
    long long keysDelivered() const { return keysDelivered_; }
    // Times the display reset itself after a quiet spell on the line.
    long long quietResets() const { return quietResets_; }
    static const char* commandName(uint8_t command);
    // One line for the monitor.
    std::string statusText() const;

private:
    std::vector<TwinaxFrame> carryOut(const std::vector<uint8_t>& frames);
    void resetLogic();
    void powerOnState();
    void notePolled();
    void lineReset();
    void lineCheck();
    void touch() { generation_++; }
    std::vector<TwinaxFrame> answerPoll(bool acknowledge);
    static uint16_t operand16(const std::vector<uint8_t>& f, std::size_t at);
    uint16_t wrap(int position) const;
    // A presentation space position: the screen, then the message line.
    uint8_t& at(int position);
    uint8_t at(int position) const;
    void writeAt(uint16_t& counter, uint8_t value);
    void queueRead(int from, int to);
    bool readIdentification(uint8_t command);

    uint8_t address_;
    bool powered_ = true;
    Observer* observer_ = nullptr;
    std::function<bool()> logEnabled_;
    MessageLog log_;

    std::array<uint8_t, kCells> buffer_{};
    std::array<uint8_t, kMessageLine> messageLine_{};
    std::array<uint8_t, kWidePresentationSpace - kPresentationSpace> wide_{};
    uint16_t addressCounter_ = 0;
    uint16_t referenceCounter_ = 0;
    uint16_t cursor_ = 0;
    uint8_t control_ = 0;
    uint8_t control2_ = 0;
    uint8_t indicators_ = 0;
    uint8_t mode_ = 0;
    // Set Mode received since power-on or Reset: polls get two frames.
    bool modeSet_ = false;
    // The polls still to be answered busy after a Write Activate's data.
    int busyPolls_ = 0;
    // The last write command, whose data a Write Activate brings.
    uint8_t lastWrite_ = 0;
    uint8_t exception_ = kExceptionPowerOn;
    bool responseLevel_ = false;
    // The status bit that changes with every poll answer.
    bool alternate_ = false;
    std::vector<uint8_t> readQueue_;
    uint64_t generation_ = 0;

    mutable std::mutex keyGate_;
    std::deque<uint8_t> keys_;

    std::map<uint8_t, long long> commandCounts_;
    std::map<uint8_t, long long> unmodelled_;
    long long polls_ = 0;
    long long keysDelivered_ = 0;
    long long quietResets_ = 0;

    // The key the last poll answer carried (00: none); a poll without the
    // acknowledge bit sends it again.
    uint8_t lastKey_ = 0;
    // A Reset command waits for the next poll's answer.
    bool resetPending_ = false;
    bool lineResetAfterAnswer_ = false;
    // The line watch: the line's time as last told, the next check, a poll
    // since the last check, the quiet checks left (-1: none counted yet),
    // and the checks left to stay silent after a reset.
    uint64_t lineNow_ = 0;
    uint64_t nextCheck_ = 0;
    bool polledSinceCheck_ = false;
    int quietCount_ = -1;
    int silentChecks_ = 0;
};

}  // namespace sim36::processors::microcode
