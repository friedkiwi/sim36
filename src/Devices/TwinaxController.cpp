#include "Devices/TwinaxController.h"

#include <algorithm>
#include <chrono>

#include <fmt/format.h>

#include "Processors/Microcode/TwinaxDisplayStation.h"
#include "Processors/Microcode/TwinaxPrinterStation.h"

namespace sim36::devices {

namespace {

using Command = processors::microcode::TwinaxDisplayStation;
using PrinterCommand = processors::microcode::TwinaxPrinterStation;

constexpr uint8_t kPollResetsParity = 0x40;
constexpr uint8_t kLightMessageWaiting = 0x80, kLightInsert = 0x08, kLightInputInhibited = 0x02;

uint8_t high(int v) { return static_cast<uint8_t>(v >> 8); }
uint8_t low(int v) { return static_cast<uint8_t>(v); }

}  // namespace

TwinaxController::TwinaxController(host::TwinaxCable& cable, int bus, const std::array<Address, kAddresses>& addresses,
                                   monitor::Tracer& trace)
    : cable_(cable), bus_(bus), trace_(trace)
{
    const auto wake = [this] {
        {
            std::lock_guard<std::mutex> lock(gate_);
            woken_ = true;
        }
        bell_.notify_one();
    };
    for (std::size_t a = 0; a < stations_.size(); a++) {
        stations_[a].models = addresses[a];
        if (addresses[a].display != nullptr) addresses[a].display->setWake(wake);
        if (addresses[a].printer != nullptr) addresses[a].printer->setWake(wake);
    }
}

TwinaxController::~TwinaxController()
{
    stop();
    for (Station& s : stations_) {
        if (s.models.display != nullptr) s.models.display->setWake({});
        if (s.models.printer != nullptr) s.models.printer->setWake({});
    }
}

void TwinaxController::start()
{
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
}

void TwinaxController::stop()
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        stopping_ = true;
    }
    bell_.notify_one();
    if (thread_.joinable()) thread_.join();
}

void TwinaxController::run()
{
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        const int wait = round(now.count());
        std::unique_lock<std::mutex> lock(gate_);
        bell_.wait_for(lock, std::chrono::milliseconds(wait), [this] { return woken_ || stopping_; });
        if (stopping_) return;
        woken_ = false;
    }
}

int TwinaxController::round(int64_t now)
{
    // How many exchanges one station gets before the others have a turn.
    constexpr int kTurn = 8;
    int64_t next = now + kSearchMilliseconds;
    for (int a = 0; a < kAddresses; a++) {
        Station& s = stations_[static_cast<std::size_t>(a)];
        if (!cable_.connected()) {
            if (s.state != State::Absent) lose(a, "cable unplugged");
            s.due = now;
            next = std::min(next, now + 4 * kPollMilliseconds);
            continue;
        }
        // Something new to show does not wait for the next poll.
        const bool news = s.state == State::Online && !s.printer && s.models.display->generation() != s.generation;
        if (s.due <= now || news) {
            bool again = true;
            for (int n = 0; again && n < kTurn; n++) again = serve(a, now);
            s.due = again ? now + 1 : now + (s.state == State::Absent ? kSearchMilliseconds : kPollMilliseconds);
        }
        next = std::min(next, s.due);
    }
    return static_cast<int>(std::max<int64_t>(next - now, 1));
}

std::vector<uint8_t> TwinaxController::send(int address, const std::vector<uint8_t>& bytes)
{
    const std::vector<host::TwinaxFrame> answer =
        cable_.exchange(host::TwinaxCable::message(static_cast<uint8_t>(address), bytes));
    if (trace_.on(monitor::TraceWs)) {
        // A poll that says nothing new is not worth a line.
        const bool poll = (bytes[0] & ~0x60) == Command::kPoll;
        const bool quiet = answer.empty() || ((answer[0].data & ~0x21) == 0 && (answer.size() < 2 || answer[1].data == 0));
        if (!poll || !quiet) trace_.ws("twinax {} {}: {}", bus_, address, Command::messageText(bytes, answer));
    }
    std::vector<uint8_t> data;
    for (const host::TwinaxFrame& f : answer) data.push_back(f.data);
    return data;
}

void TwinaxController::forgetScreen(Station& s)
{
    s.controlKnown = s.cleared = false;
    s.cells.clear();
    s.cursor = -1;
    s.activate.clear();
    s.printed = false;
    s.settling = s.doubtFrom = s.doubtTo = 0;
}

// The display refused a command: what it was sent last may not be there.
void TwinaxController::doubtScreen(Station& s)
{
    if (++s.refusals >= kRefusals) {
        s.refusals = 0;
        return forgetScreen(s);
    }
    std::fill(s.cells.begin() + s.doubtFrom, s.cells.begin() + s.doubtTo, kUnknown);
    s.controlKnown = false;
    s.cursor = -1;
    s.activate.clear();
    s.printed = false;
    s.settling = s.doubtFrom = s.doubtTo = 0;
}

void TwinaxController::sendData(int address)
{
    Station& s = stations_[static_cast<std::size_t>(address)];
    send(address, s.activate);
    s.activate.clear();
    s.settling = kSettledPolls;
}

void TwinaxController::lose(int address, const char* why)
{
    Station& s = stations_[static_cast<std::size_t>(address)];
    if (s.state == State::Online) {
        trace_.ws("twinax {} {}: {}", bus_, address, why);
        if (s.printer) s.models.printer->lost();
        else s.models.display->lost();
    }
    const Address models = s.models;
    s = Station();
    s.models = models;
}

bool TwinaxController::serve(int address, int64_t now)
{
    Station& s = stations_[static_cast<std::size_t>(address)];
    // A poll that acknowledges the last answer gets the next one; one that
    // does not has the station repeat it.
    uint8_t poll = s.acknowledge ? Command::kAcknowledge : Command::kPoll;
    if (s.parity) poll |= kPollResetsParity;
    const std::vector<uint8_t> answer = send(address, {poll});
    if (answer.empty()) {
        s.acknowledge = false;
        if (s.state != State::Absent && ++s.missed >= kMissedPolls) lose(address, "no answer");
        return false;
    }
    s.missed = 0;
    if (s.state == State::Absent) s.state = State::Mode;

    const uint8_t status = answer[0];
    bool keyed = false;   // there may be another key behind it
    if (answer.size() > 1 && s.state == State::Online) {
        const int level = status & Command::kStatusResponseLevel;
        if (s.printer) {
            if (s.printerStatus != answer[1]) s.models.printer->setStatus(answer[1]);
            s.printerStatus = answer[1];
        } else if (s.acknowledge && level != s.level && answer[1] != 0) {
            // Only the answer to an acknowledging poll can be a new key.
            s.models.display->key(answer[1]);
            keyed = true;
        }
        s.level = level;
    }
    s.parity = (status & Command::kStatusLineParity) != 0;
    if (s.parity) {
        // Something sent did not arrive as sent: say it all again.
        s.acknowledge = false;
        forgetScreen(s);
        return true;
    }
    const uint8_t exception = status & Command::kStatusExceptionMask;
    if (exception == Command::kExceptionPowerOn << 1 && s.state != State::Mode) {
        lose(address, "power-on status");
        s.state = State::Mode;
    }
    s.acknowledge = true;
    if ((status & Command::kStatusBusy) != 0) {
        if (s.busySince < 0) s.busySince = now;
        if (now - s.busySince > kBusyMilliseconds) lose(address, "busy too long");
        return false;
    }
    s.busySince = -1;
    if (exception != 0 && s.state != State::Mode) {
        // It refused a command, perhaps because it missed the one before:
        // what was sent since it was last settled is sent again.
        send(address, {Command::kWriteControlData, Command::kControlResetException});
        if (s.state == State::Identify) s.step = 0;
        doubtScreen(s);
        return false;
    }
    if (s.settling > 0 && --s.settling > 0) return true;
    if (s.activate.empty()) s.refusals = s.doubtFrom = s.doubtTo = 0;
    if (s.state != State::Online) return bringUp(address);
    return s.printer ? print(address) : paint(address) || keyed;
}

// Set Mode, then the reads that say what the station is.  Each read queues
// its answer; Read Activate takes it once the station is not busy.
bool TwinaxController::bringUp(int address)
{
    Station& s = stations_[static_cast<std::size_t>(address)];
    if (s.state == State::Mode) {
        if (s.step++ == 0) {
            send(address, {Command::kSetMode, 0x00});
            return true;
        }
        s.state = State::Identify;
        s.step = 0;
    }
    if (s.step == 0 || s.step == 2) {
        send(address, {s.step == 0 ? Command::kReadDeviceId : Command::kReadKeyboardId});
        s.step++;
        return true;
    }
    const std::vector<uint8_t> id = send(address, {Command::kReadActivate});
    if (id.empty() || id[0] == 0x00) {
        s.step--;
        return false;
    }
    if (s.step == 1) {
        s.deviceId = id[0];
        s.printer = s.deviceId != Command::kDeviceIdDisplay;
        if (!s.printer) {
            s.step++;
            return true;
        }
    }
    s.state = State::Online;
    forgetScreen(s);
    if (s.printer) {
        trace_.ws("twinax {} {}: printer, identification {:02X}", bus_, address, s.deviceId);
        s.models.printer->found(s.deviceId);
    } else {
        trace_.ws("twinax {} {}: display station, keyboard {:02X}", bus_, address, id[0]);
        s.models.display->found(id[0]);
    }
    return true;
}

// Send the first thing the display station does not show yet.
bool TwinaxController::paint(int address)
{
    Station& s = stations_[static_cast<std::size_t>(address)];
    if (!s.activate.empty()) {
        sendData(address);
        return true;
    }
    if (s.models.display->generation() != s.generation) {
        bool alarm = false;
        s.wanted = s.models.display->picture(s.generation, alarm);
        s.alarm = s.alarm || alarm;
    }
    const TwinaxWorkstation::Picture& p = s.wanted;
    const uint8_t control = static_cast<uint8_t>(Command::kControlSecondFrame | (p.error ? Command::kControlCursorBlink : 0) |
                                                 (p.inhibited ? Command::kControlClickerOff : 0));
    const uint8_t lights = static_cast<uint8_t>((p.messageWaiting ? kLightMessageWaiting : 0) |
                                                (p.inserting ? kLightInsert : 0) | (p.inhibited ? kLightInputInhibited : 0));
    const auto setControl = [&] {
        send(address, {Command::kWriteControlData, static_cast<uint8_t>(control | (s.alarm ? Command::kControlAlarm : 0)),
                       static_cast<uint8_t>(p.wide ? Command::kControl2Wide : 0), Command::kWriteControlDataIndicators, lights});
        s.control = control;
        s.indicators = lights;
        s.wide = p.wide;
        s.controlKnown = true;
        s.alarm = false;
    };
    // The screen's size comes first, and leaves nothing on it to rely on.
    if (!s.controlKnown || s.wide != p.wide) {
        if (s.wide != p.wide) s.cleared = false;
        setControl();
        return true;
    }
    if (!s.cleared) {
        const int last = (p.wide ? Command::kWidePresentationSpace : Command::kPresentationSpace) - 1;
        send(address, {Command::kLoadAddressCounter, 0, 0, Command::kLoadReferenceCounter, high(last), low(last), Command::kClear});
        s.cells.assign(p.cells.size(), 0x00);
        s.doubtTo = static_cast<int>(s.cells.size());
        s.cleared = true;
        return true;
    }
    const auto differs = std::mismatch(p.cells.begin(), p.cells.end(), s.cells.begin());
    if (differs.first != p.cells.end()) return write(address, static_cast<int>(differs.first - p.cells.begin()));
    if (s.cursor != p.cursor) {
        send(address, {Command::kLoadCursorRegister, high(p.cursor), low(p.cursor)});
        s.cursor = p.cursor;
        return true;
    }
    if (s.alarm || s.control != control || s.indicators != lights) {
        setControl();
        return true;
    }
    return false;
}

// Bring the cells from the first wrong one on up to date: a clear for a run
// of nulls, a queued write for a few cells, a Write Activate for many.
bool TwinaxController::write(int address, int from)
{
    constexpr int kWorthClearing = 8;   // nulls in a row
    constexpr int kSame = 6;            // right cells worth writing again
    constexpr int kFew = 8;             // cells that fit the queue with a cursor
    constexpr int kMany = 240;
    Station& s = stations_[static_cast<std::size_t>(address)];
    const std::vector<uint8_t>& want = s.wanted.cells;
    const int size = static_cast<int>(want.size());
    const auto cell = [&](int p) { return want[static_cast<std::size_t>(p)]; };
    const auto nullsAt = [&](int p) {
        int n = 0;
        while (p + n < size && cell(p + n) == 0x00) n++;
        return n;
    };
    const auto took = [&](int to) {
        std::copy(want.begin() + from, want.begin() + to, s.cells.begin() + from);
        s.doubtFrom = from;
        s.doubtTo = to;
    };

    if (const int nulls = nullsAt(from); nulls >= kWorthClearing) {
        const int last = from + nulls - 1;
        send(address, {Command::kLoadAddressCounter, high(from), low(from), Command::kLoadReferenceCounter, high(last), low(last),
                       Command::kClear});
        took(last + 1);
        return true;
    }
    int to = from + 1;
    for (int p = to; p < size && p - from < kMany && p - to < kSame; p++) {
        if (cell(p) == 0x00 && nullsAt(p) >= kWorthClearing) break;
        if (cell(p) != s.cells[static_cast<std::size_t>(p)]) to = p + 1;
    }
    std::vector<uint8_t> m;
    if (to - from <= kFew) {
        m = {Command::kLoadAddressCounter, high(from), low(from), Command::kWriteDataLoadCursor, low(to - from)};
        m.insert(m.end(), want.begin() + from, want.begin() + to);
        m.insert(m.end(), {Command::kLoadCursorRegister, high(s.wanted.cursor), low(s.wanted.cursor)});
        s.cursor = s.wanted.cursor;
        send(address, m);
    } else {
        send(address, {Command::kWriteImmediateData, high(from), low(from)});
        s.activate = {Command::kWriteActivate};
        s.activate.insert(s.activate.end(), want.begin() + from, want.begin() + to);
    }
    took(to);
    return true;
}

bool TwinaxController::print(int address)
{
    Station& s = stations_[static_cast<std::size_t>(address)];
    if (!s.activate.empty()) {
        sendData(address);
        s.printed = true;
        return true;
    }
    // Nothing refused it: the block is the printer's.
    if (s.printed) s.models.printer->blockSent();
    s.printed = false;
    std::vector<uint8_t> block;
    if ((s.printerStatus & PrinterCommand::kBuffersFull) != 0 || !s.models.printer->nextBlock(block)) return false;
    send(address, {PrinterCommand::kWriteData});
    s.activate = {Command::kWriteActivate};
    s.activate.insert(s.activate.end(), block.begin(), block.end());
    return true;
}

}  // namespace sim36::devices
