// A work station address on a twinax cable that SIM/36's own controller
// drives (TwinaxController).
//
// The guest side is the station model every display has.  What is behind it
// is not a terminal that understands a 5250 data stream, as a TN5250 client
// is: it is the controller's own picture of the screen and keyboard
// (TwinaxScreen), which answers reads, saves the screen and edits the
// fields itself.  Whether a display station is there, and which, is only
// known once one has answered on the cable.
//
// The system console (0.0) takes output with or without a display station:
// what the program wrote waits for one, so an IPL can stop at its first
// panel until a terminal is plugged in, and a terminal unplugged and
// plugged in again shows the panel it left.  At any other address the
// display station is the station: it is powered off when it stops
// answering, and one that answers is a display just switched on.
//
// Threads: the guest calls the station model's methods; the controller's
// thread calls the ones under "the controller's side".
#pragma once

#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Devices/IWorkStationBackend.h"
#include "Devices/TwinaxScreen.h"
#include "Devices/VirtualWorkstation.h"

namespace sim36::devices {

class TwinaxWorkstation final : public VirtualWorkstation {
public:
    // `backend` stands for the host attachment this kind of station does not
    // have; it stays idle.  `doorbell` tells the machine something arrived.
    TwinaxWorkstation(const configuration::StationConfig& cfg, bool declared, host::WorkstationBackend& backend,
                      monitor::Tracer& trace, std::function<void()> doorbell);
    // Called when there is something to show; set before the controller runs.
    void setWake(std::function<void()> wake) { wake_ = std::move(wake); }

    // ---- the controller's side --------------------------------------------
    // What the display station is to show.
    struct Picture {
        bool wide = false;
        std::vector<uint8_t> cells;
        int cursor = 0;
        bool inhibited = true, inserting = false, error = false, messageWaiting = false;
    };
    // Changes whenever the picture does.
    uint64_t generation() const;
    // The picture as it is, and whether the alarm is to sound (once).
    Picture picture(uint64_t& generation, bool& alarm);
    // A display station answers at the address, with this keyboard.
    void found(uint8_t keyboardId);
    // It no longer does.
    void lost();
    void key(uint8_t scanCode);
    // What is on the cable, for the operator.
    std::string statusText() const;
    // A display station is there (attached() says so of the console always).
    bool answering() const;

    // ---- VirtualWorkstation -------------------------------------------------
    bool declared() const override { return declared_; }
    bool copyRetainedDeviceInput(std::vector<uint8_t>& copy) const override;
    bool attached() const override;
    bool ready() const override { return attached(); }
    bool takeAttentionPending() override;
    bool attentionPending() const override;
    bool takePowerOffPending() override;
    bool powerOffPending() const override;
    bool hostEventPending() const override;
    void powerOff() override;
    void powerOn() override;
    int listenPort() const override { return 0; }
    void start() override {}
    bool outputData(const uint8_t* data, int offset, int length) override { return output(data, offset, length, false); }
    bool outputDataWithInvite(const uint8_t* data, int offset, int length) override
    {
        return output(data, offset, length, true);
    }
    bool invite() override;
    bool cancelInvite() override;
    bool messageWaiting() const override;
    bool setMessageWaiting(bool on) override;
    bool tryTakeInput(std::vector<uint8_t>& stream) override;
    bool tryTakeInputFields(uint8_t command, std::vector<uint8_t>& stream) override;
    bool tryTakeInputStatus(uint16_t& cursor, uint8_t& aid) override;
    bool tryCompleteInviteResponse() override;
    bool pendingInputHasFields() const override;
    bool retainedInputHasFields() const override { return retained_ && retained_->hasFields(); }
    bool retainedDeviceInput() const override { return retained_.has_value(); }
    bool inviteResponsePending() const override { return pendingWireInput() != 0; }
    int pendingWireInput() const override;
    bool inputStatusPending() const override;
    int pendingInput() const override { return pendingWireInput() + (retained_ ? 1 : 0); }
    bool beginSaveScreen() override;
    bool tryTakeSaveScreen(std::vector<uint8_t>& body) override;
    int pendingSaveScreens() const override { return static_cast<int>(saveAnswers_.size()); }
    bool beginReadScreen() override;
    bool tryTakeReadScreen(std::vector<uint8_t>& image) override;
    int pendingReadScreens() const override { return static_cast<int>(readAnswers_.size()); }
    bool restoreScreen(const uint8_t* data, int offset, int length) override;
    bool resumeSavedReadMode(uint8_t mode) override;
    void detach() override { powerOff(); }
    bool restoreCheckpoint(int tub, WorkstationOutputMode mode, PutWithInviteReadMode readMode, bool inviteOutstanding,
                           uint8_t activeReadMode, long long outputStreams, long long outputBytes, long long inputRecords,
                           const std::vector<uint8_t>* lastOutput) override;
    void repaintFromImage() override;
    bool tryTakeRequest(host::WorkstationRecordFlags& request) override;
    bool presentNotice(const std::vector<std::string>& lines) override;
    void endSession(const std::string& why) override;

private:
    bool output(const uint8_t* data, int offset, int length, bool withInvite);
    bool beginRead(uint8_t mode);
    void forgetInput();
    bool takeAnswer(TwinaxScreen::Input& in);
    // With gate_ held: what a change to the screen may have brought.
    void changed();
    void wake() const
    {
        if (wake_) wake_();
    }

    const bool declared_;
    std::function<void()> doorbell_;
    std::function<void()> wake_;

    mutable std::mutex gate_;
    TwinaxScreen screen_;
    uint64_t generation_ = 1;
    bool online_ = false;
    uint8_t keyboardId_ = 0;
    bool attention_ = false;
    bool powerOffPending_ = false;
    // The AID that answered the last read, until the guest takes it.
    std::optional<TwinaxScreen::Input> answer_;
    bool statusTaken_ = false;

    // The guest's thread only.
    std::optional<TwinaxScreen::Input> retained_;
    uint8_t retainedMode_ = 0;
    struct SavedImage {
        std::vector<uint8_t> body;
        host::ConsoleDisplay::RetainedState display;
    };
    static constexpr std::size_t kSavedImages = 16;
    std::deque<SavedImage> savedImages_;
    std::deque<std::vector<uint8_t>> saveAnswers_, readAnswers_;
};

// A printer on the cable: SCS data goes out in blocks as it has room.
class TwinaxPrinter final : public IPrinterBackend {
public:
    static constexpr std::size_t kBlock = 256;

    TwinaxPrinter(std::string name, monitor::Tracer& trace) : name_(std::move(name)), trace_(trace) {}
    void setWake(std::function<void()> wake) { wake_ = std::move(wake); }

    // ---- the controller's side --------------------------------------------
    // The device identification says which printer.
    void found(uint8_t deviceId);
    void lost();
    void setStatus(uint8_t status);
    // The next block; it stays the next until it was sent.
    bool nextBlock(std::vector<uint8_t>& block) const;
    void blockSent();
    std::string statusText() const;

    // ---- the guest's side -------------------------------------------------
    // The code SSP's device table has for the printer that answered, empty
    // when none did.
    std::string deviceCode() const;
    std::string name() const override { return name_; }
    bool attached() const override;
    bool ready() const override { return attached(); }
    bool sendDataStream(const uint8_t* data, int offset, int length) override;
    // The spool writer's form feed ends a job on paper; nothing else marks it.
    bool endJob() override { return attached(); }

private:
    const std::string name_;
    monitor::Tracer& trace_;
    std::function<void()> wake_;
    mutable std::mutex gate_;
    bool online_ = false;
    uint8_t deviceId_ = 0, status_ = 0;
    std::deque<std::vector<uint8_t>> blocks_;
    long long bytesSent_ = 0;
};

}  // namespace sim36::devices
