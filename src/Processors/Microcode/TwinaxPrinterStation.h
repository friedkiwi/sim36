// A printer on the twinax cable, as the work station controller's own code
// drives it: a 5256-class printer that takes a standard character string
// (SCS) in blocks of up to 256 bytes.
//
// The rules follow IBM's 5250 product attachment information, chapter 3
// (Printer Interface).  docs/hardware-csp.md section 18.3 lists them with
// their grades.  What a printer has that a display has not: the second frame
// of its poll answer is a status byte that always says how the printer is
// now, and its data goes to one of two receive buffers.
//
// The paper is somebody else's (Output): a station with nothing to print on
// is a printer that is switched on and not ready.  It is found and
// identified like any other, and holds its data until there is something to
// print on.  The station does not look into the data, so it never reports an
// invalid control or parameter.
//
// Thread use: everything runs on the guest thread.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Processors/Microcode/CspArchive.h"
#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Processors/Microcode/TwinaxStation.h"

namespace sim36::processors::microcode {

class TwinaxPrinterStation final : public TwinaxStation {
public:
    // The commands and the first poll answer frame that printers and
    // displays share are TwinaxDisplayStation's; these are a printer's own.
    static constexpr uint8_t kWriteData = 0x1E;
    static constexpr uint8_t kReadStatus = 0x88;

    // The poll answer's first frame: bit 20 is a printer's Ready light, out.
    static constexpr uint8_t kStatusNotAvailable = 0x20;
    static constexpr uint8_t kExceptionInvalidActivate = 2;
    static constexpr uint8_t kExceptionInvalidCommand = 4;
    static constexpr uint8_t kExceptionOverrun = TwinaxDisplayStation::kExceptionOverrun;
    static constexpr uint8_t kExceptionPowerOn = TwinaxDisplayStation::kExceptionPowerOn;

    // Its second frame.
    static constexpr uint8_t kInvalidControl = 0x80;
    static constexpr uint8_t kInvalidParameter = 0x40;
    static constexpr uint8_t kBuffersFull = 0x20;
    static constexpr uint8_t kPrintComplete = 0x10;
    static constexpr uint8_t kCancelRequest = 0x08;
    static constexpr uint8_t kNotReady = 0x04;
    static constexpr uint8_t kEndOfForms = 0x02;
    static constexpr uint8_t kGraphicCheck = 0x01;

    // Write Control Data's operand.
    static constexpr uint8_t kResetException = 0x04;

    // Two receive buffers of 256 bytes.
    static constexpr std::size_t kBuffer = 256;
    static constexpr std::size_t kBuffers = 2;
    // How often a block the output refused is offered to it again: 1 s of
    // guest time, in tenths of a nanosecond.
    static constexpr uint64_t kRetryPeriod = 10000000000ULL;

    // What the printer prints on.
    class Output {
    public:
        virtual ~Output() = default;
        // There is something to print on.
        virtual bool ready() = 0;
        // One block.  False when it was not printed: it is offered again.
        virtual bool print(const std::vector<uint8_t>& block) = 0;
        // The controller cleared the printer.
        virtual void cleared() = 0;
    };

    // `deviceId` is the answer to Read Device ID; bits 30 are 20 in every
    // printer's.
    TwinaxPrinterStation(uint8_t address, uint8_t deviceId, Output& output);

    // Its part of a checkpoint (CspArchive.h, CspCheckpoint.cpp).
    void checkpoint(CspArchive& a);

    // ---- TwinaxStation --------------------------------------------------
    uint8_t address() const override { return address_; }
    bool present() const override { return powered_; }
    std::vector<TwinaxFrame> receive(const std::vector<uint8_t>& frames) override;
    void setPower(bool on) override;
    void lineTime(uint64_t now) override;

    void setMessageLog(std::function<bool()> enabled, TwinaxDisplayStation::MessageLog log)
    {
        logEnabled_ = std::move(enabled);
        log_ = std::move(log);
    }
    static const char* commandName(uint8_t command);
    static std::string messageText(const std::vector<uint8_t>& sent, const std::vector<TwinaxFrame>& answer);

    uint8_t deviceId() const { return deviceId_; }
    uint8_t exceptionStatus() const { return exception_; }
    bool modeSet() const { return modeSet_; }
    // The two frames of the next poll answer, without the poll.
    uint8_t pollStatus() const;
    uint8_t printerStatus() const;
    long long blocksPrinted() const { return blocks_; }
    long long bytesPrinted() const { return bytes_; }
    const std::map<uint8_t, long long>& commandCounts() const { return commandCounts_; }
    // One line for the monitor.
    std::string statusText() const;

private:
    void powerOnState();
    void printWaiting();
    std::vector<TwinaxFrame> carryOut(const std::vector<uint8_t>& frames);
    std::vector<TwinaxFrame> answerPoll(bool acknowledge);
    void takeBlock(const std::vector<uint8_t>& frames, std::size_t from);

    uint8_t address_;
    uint8_t deviceId_;
    Output& output_;
    std::function<bool()> logEnabled_;
    TwinaxDisplayStation::MessageLog log_;

    bool powered_ = true;
    uint8_t mode_ = 0;
    bool modeSet_ = false;
    uint8_t exception_ = kExceptionPowerOn;
    bool responseLevel_ = false;
    // Data has just come in: the next poll finds the printer busy with it.
    bool busyNext_ = false;
    // The command whose activate is awaited; 0: none.
    uint8_t armed_ = 0;
    // The receive buffers the output has not taken yet.
    std::deque<std::vector<uint8_t>> waiting_;
    uint64_t lineNow_ = 0;
    uint64_t nextTry_ = 0;

    std::map<uint8_t, long long> commandCounts_;
    long long polls_ = 0;
    long long blocks_ = 0;
    long long bytes_ = 0;
};

}  // namespace sim36::processors::microcode
