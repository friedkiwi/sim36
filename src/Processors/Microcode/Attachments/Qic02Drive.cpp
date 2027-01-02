#include "Processors/Microcode/Attachments/Qic02Drive.h"

#include <algorithm>

#include <fmt/format.h>

#include "Devices/MediaSet.h"
#include "Storage/TapeBackend.h"

namespace sim36::processors::microcode {

namespace {

// The commands that need Online (QIC-02: read, write, write file mark, read
// file mark, by their high nibble).
bool needsOnline(uint8_t c)
{
    switch (c & 0xF0) {
    case 0x40: case 0x60: case 0x70: case 0x80: case 0xA0: case 0xB0: return true;
    default: return false;
    }
}

}  // namespace

Qic02Drive::Qic02Drive(devices::TapeDrive* drive) : drive_(drive) {}

// ---- the medium ------------------------------------------------------------------

bool Qic02Drive::present() const { return drive_ != nullptr && drive_->hasCartridge(); }

bool Qic02Drive::writeProtected() const { return present() && drive_->medium()->readOnly(); }

bool Qic02Drive::atBeginning() const
{
    if (!present()) return false;
    const storage::TapePosition p = drive_->medium()->readPosition();
    return p.beginningOfTape || (p.fileNumber == 0 && p.blockNumber == 0 && !p.atTapeMark);
}

void Qic02Drive::rewindMedium()
{
    if (present()) drive_->medium()->rewind();
}

// Erase (and self test 2, which writes the whole cartridge) leaves a blank
// cartridge: the medium's append-forward writes discard everything after
// the head, so a tape mark written at load point and stepped back over
// leaves nothing readable but that mark.  The drive then reports "no data"
// at load point as for a blank tape (the mark is SIM/36's, not the guest's).
void Qic02Drive::eraseMedium()
{
    if (!present() || writeProtected()) return;
    storage::ITapeBackend* m = drive_->medium();
    m->rewind();
    try {
        m->writeTapeMark();
        m->sync();
    } catch (const storage::TapeIoError& e) {
        note(fmt::format("erase: {}", e.what()));
    }
    m->rewind();
    erased_ = true;
}

// ---- status ----------------------------------------------------------------------

std::vector<uint8_t> Qic02Drive::status() const
{
    uint8_t s0 = static_cast<uint8_t>(s0_ | (present() ? 0 : kS0NoCartridge) | (writeProtected() ? kS0WriteProtected : 0));
    uint8_t s1 = static_cast<uint8_t>(s1_ | (atBeginning() ? kS1BeginningOfMedia : 0));
    if ((s0 & 0x7F) != 0) s0 |= kS0Any;
    if ((s1 & 0x7F) != 0) s1 |= kS1Any;
    return {s0,
            s1,
            static_cast<uint8_t>(errors_ >> 8),
            static_cast<uint8_t>(errors_ & 0xFF),
            static_cast<uint8_t>(underruns_ >> 8),
            static_cast<uint8_t>(underruns_ & 0xFF)};
}

// Every status bit but beginning of media raises Exception.
void Qic02Drive::post(uint8_t s0, uint8_t s1)
{
    s0_ |= s0;
    s1_ |= s1;
    if (((s0 | s1) & 0x7F) != 0) exception_ = true;
}

// ---- events ----------------------------------------------------------------------

void Qic02Drive::at(uint64_t when, Event kind, uint8_t arg)
{
    events_.push_back({when, order_++, kind, arg});
}

void Qic02Drive::step(uint64_t now)
{
    for (;;) {
        auto due = events_.end();
        for (auto e = events_.begin(); e != events_.end(); ++e)
            if (e->when <= now && (due == events_.end() || e->when < due->when ||
                                   (e->when == due->when && e->order < due->order)))
                due = e;
        if (due == events_.end()) return;
        const Pending p = *due;
        events_.erase(due);
        run(p.kind, p.arg);
    }
}

uint64_t Qic02Drive::nextDue() const
{
    uint64_t due = ~uint64_t{0};
    for (const Pending& e : events_) due = std::min(due, e.when);
    return due;
}

void Qic02Drive::run(Event kind, uint8_t arg)
{
    switch (kind) {
    case Event::Take: take(); break;
    case Event::NextStatus: nextStatus(); break;
    case Event::Idle: idle(); break;
    case Event::DataPhase: dataPhase(); break;
    case Event::RewoundReady:
        ++motions_;
        rewindMedium();
        ready_ = true;
        break;
    case Event::SelfTest:
        if (arg == 0xCA) {   // self test 2 runs the cartridge
            ++motions_;
            eraseMedium();
        }
        rewindMedium();
        errors_ = kSelfTestGood;
        ready_ = true;
        break;
    case Event::Rewind:
        ++motions_;
        rewindMedium();
        idle();
        break;
    case Event::Erase:
        ++motions_;
        eraseMedium();
        idle();
        break;
    case Event::SpaceBlock:
        ++motions_;
        spaceBlock();
        idle();
        break;
    case Event::SpaceReverse:
        ++motions_;
        spaceReverse();
        idle();
        break;
    case Event::SpaceFile:
        ++motions_;
        spaceFile(1);
        idle();
        break;
    case Event::Adapter:
        if (adapterHook_) adapterHook_(arg);
        break;
    }
}

void Qic02Drive::note(const std::string& text)
{
    if (log_) log_(text);
}

// ---- the host lines --------------------------------------------------------------

// Reset: the drive drops Ready and raises Exception at once, forgets what it
// was doing, and after initialising comes back Ready with power-on reset in
// the status and Exception on until the status is read (QIC-02).
void Qic02Drive::setReset(bool on, uint64_t now)
{
    if (on && !resetting_) {
        resetting_ = true;
        ready_ = false;
        exception_ = true;
        events_.clear();
        mode_ = Mode::Idle;
        pending_ = -1;
        inData_ = false;
        note("reset");
    } else if (!on && resetting_) {
        resetting_ = false;
        s0_ = 0;
        s1_ = kS1PowerOnReset;
        exception_ = true;
        at(now + kResetInit, Event::Idle);
    }
}

// Online down ends a read or a write: a write leaves a file mark, and the
// drive rewinds to load point (QIC-02).
void Qic02Drive::setOnline(bool on, uint64_t now)
{
    if (online_ && !on && (mode_ == Mode::Read || mode_ == Mode::Write)) {
        if (mode_ == Mode::Write && present()) {
            try {
                drive_->medium()->writeTapeMark();
            } catch (const storage::TapeIoError& e) {
                note(fmt::format("file mark: {}", e.what()));
            }
        }
        note(fmt::format("online off: end of the {}, rewind", mode_ == Mode::Write ? "write" : "read"));
        mode_ = Mode::Idle;
        inData_ = false;
        ready_ = false;
        at(now + kMotion, Event::RewoundReady);
    }
    online_ = on;
}

void Qic02Drive::setRequest(bool on, uint8_t byte, uint64_t now)
{
    const bool was = request_;
    request_ = on;
    if (on == was) return;
    if (on) {
        if (mode_ == Mode::Status) {   // a status byte taken
            ready_ = false;
            return;
        }
        requestByte_ = byte;
        if (ready_) {
            ready_ = false;
            at(now + kHandshake, Event::Take);
        }
        // Busy (resetting, moving): the byte is taken when it ends (idle()).
        return;
    }
    if (mode_ == Mode::Status) {
        at(now + kHandshake, Event::NextStatus);
        return;
    }
    if (pending_ >= 0) {
        const uint8_t c = static_cast<uint8_t>(pending_);
        pending_ = -1;
        ready_ = false;
        command(c, now);
    }
}

// The command byte taken: Ready rises under Request.  Read Status captures
// and clears the status and drops Exception as it is taken.
void Qic02Drive::take()
{
    if (requestByte_ == 0xC0) {
        snapshot_ = status();
        s0_ = 0;
        s1_ = 0;
        errors_ = 0;
        underruns_ = 0;
        exception_ = false;
    }
    pending_ = requestByte_;
    ready_ = true;
}

// The end of a busy phase: Ready rises, or a Request raised while busy is
// taken now.
void Qic02Drive::idle()
{
    if (request_ && mode_ != Mode::Status && pending_ < 0)
        take();
    else
        ready_ = true;
}

void Qic02Drive::illegal(uint64_t now)
{
    post(0, kS1Illegal);
    at(now + kHandshake, Event::Idle);
}

void Qic02Drive::nextStatus()
{
    if (!statusBytes_.empty()) {
        bus_ = statusBytes_.front();
        statusBytes_.erase(statusBytes_.begin());
        ready_ = true;
    } else {
        mode_ = Mode::Idle;
        idle();
    }
}

// ---- commands --------------------------------------------------------------------

// The command set the 5362's programs issue (QIC-02 command summary; section
// 18.7 grades each).  Anything else is an illegal command.
void Qic02Drive::command(uint8_t c, uint64_t now)
{
    command_ = c;
    inData_ = false;
    note(fmt::format("command {:02X}", c));
    if (c == 0xC0 || c == 0xC1 || c == 0xC4) {
        if (c == 0xC0) {
            statusBytes_ = snapshot_;
        } else if (c == 0xC4) {   // extended status 2: read and write file numbers
            const int f = present() ? drive_->medium()->readPosition().fileNumber : 0;
            statusBytes_ = {static_cast<uint8_t>(f >> 8), static_cast<uint8_t>(f & 0xFF),
                            static_cast<uint8_t>(f >> 8), static_cast<uint8_t>(f & 0xFF), 0, 0};
        } else {
            statusBytes_.assign(6, 0);
        }
        mode_ = Mode::Status;
        at(now + kHandshake, Event::NextStatus);
        return;
    }
    if (exception_) {   // a command before the status is read
        illegal(now);
        return;
    }
    if (needsOnline(c) && !online_) {
        illegal(now);
        return;
    }
    if (!present() && (needsOnline(c) || c == 0x21 || c == 0x22 || c == 0x24)) {
        post(kS0NoCartridge, 0);
        at(now + kHandshake, Event::Idle);
        return;
    }
    const bool protectedCartridge = writeProtected();
    auto refuseWrite = [&] {
        post(kS0WriteProtected, 0);
        at(now + kHandshake, Event::Idle);
    };
    switch (c) {
    case 0xC2: case 0xCA: case 0xCB:
        // Self tests; the result goes to status byte 3.  CA writes the
        // cartridge and is refused on a protected one.
        if (c == 0xCA && protectedCartridge) { refuseWrite(); return; }
        at(now + kMotion, Event::SelfTest, c);
        return;
    case 0x01: case 0x02: case 0x04: case 0x08: case 0x11: case 0x12: case 0x14: case 0x18:
        at(now + kHandshake, Event::Idle);   // select drive (and lock the cartridge)
        return;
    case 0x2E:
        at(now + kHandshake, Event::Idle);   // vendor unique: accepted, nothing done
        return;
    case 0x21: case 0x24:   // to load point; initialise (to the end and back)
        at(now + kMotion, Event::Rewind);
        return;
    case 0x22:
        if (protectedCartridge) { refuseWrite(); return; }
        at(now + kMotion, Event::Erase);
        return;
    case 0x40: case 0x41:
        if (protectedCartridge) { refuseWrite(); return; }
        mode_ = Mode::Write;
        at(now + kHandshake, Event::DataPhase);
        return;
    case 0x60: case 0x62:
        if (protectedCartridge) { refuseWrite(); return; }
        try {
            drive_->medium()->writeTapeMark();
            erased_ = false;
        } catch (const storage::TapeIoError& e) {
            note(fmt::format("file mark: {}", e.what()));
        }
        mode_ = Mode::Idle;
        at(now + kMotion, Event::Idle);
        return;
    case 0x80: case 0x82:
        mode_ = Mode::Read;
        at(now + kMotion, Event::DataPhase);
        return;
    case 0x81:
        at(now + kMotion, Event::SpaceBlock);
        return;
    case 0x89:
        at(now + kMotion, Event::SpaceReverse);
        return;
    case 0xA0:
        at(now + kMotion, Event::SpaceFile);
        return;
    default: break;
    }
    illegal(now);
}

// The medium's next block, as the drive sees it: data, a file mark, or no
// more data (a blank tape after an erase is no data at once).
Qic02Drive::Next Qic02Drive::next(std::vector<uint8_t>& data)
{
    data.clear();
    if (!present()) return Next::NoData;
    storage::ITapeBackend* m = drive_->medium();
    if (erased_ && atBeginning()) return Next::NoData;
    storage::TapeResult r = storage::TapeResult::EndOfData;
    try {
        r = m->readBlock(data);
    } catch (const storage::TapeIoError& e) {
        note(fmt::format("read: {}", e.what()));
        return Next::Error;
    }
    switch (r) {
    case storage::TapeResult::Ok: return Next::Data;
    case storage::TapeResult::TapeMark: return Next::Mark;
    case storage::TapeResult::RecordError: return Next::Error;
    default: return Next::NoData;
    }
}

void Qic02Drive::spaceFile(int count)
{
    std::vector<uint8_t> data;
    for (int i = 0; i < count; ++i)
        for (;;) {
            const Next k = next(data);
            if (k == Next::Mark) break;
            if (k == Next::NoData) {
                post(kS0Unrecoverable | kS0BlockNotLocated, kS1NoData);
                return;
            }
        }
}

void Qic02Drive::spaceBlock()
{
    std::vector<uint8_t> data;
    const Next k = next(data);
    if (k == Next::Mark) post(kS0FileMark, 0);
    else if (k == Next::NoData) post(kS0Unrecoverable | kS0BlockNotLocated, kS1NoData);
}

// Space reverse one block; at load point it is "no data" with beginning of
// media (QIC-02 exception summary).
void Qic02Drive::spaceReverse()
{
    if (!present() || atBeginning()) {
        post(kS0Unrecoverable | kS0BlockNotLocated, kS1NoData);
        return;
    }
    int spaced = 0;
    const storage::TapeResult r = drive_->medium()->spaceRecords(-1, spaced);
    if (r == storage::TapeResult::TapeMark) {
        drive_->medium()->spaceFiles(-1, spaced);
        post(kS0FileMark, 0);
    }
}

// ---- data ------------------------------------------------------------------------

// The read or write has reached its data: blocks move one per adapter
// strobe, and Ready stays down until the adapter has moved one.
void Qic02Drive::dataPhase()
{
    inData_ = true;
    if (dataHook_) dataHook_();
}

bool Qic02Drive::readBlock(std::vector<uint8_t>& block)
{
    if (mode_ != Mode::Read) {
        post(0, kS1Illegal);
        return false;
    }
    std::vector<uint8_t> data;
    const Next k = next(data);
    if (k == Next::Data) {
        ++blocks_;
        data.resize(kBlockBytes, 0);
        block = std::move(data);
        return true;
    }
    // A file mark ends the read; past the recorded data it is "read error,
    // no data", byte 0 86 and byte 1 A0 (QIC-02 exception summary).
    mode_ = Mode::Idle;
    inData_ = false;
    if (k == Next::Mark)
        post(kS0FileMark, 0);
    else if (k == Next::Error)
        post(kS0Unrecoverable, 0);
    else
        post(kS0Unrecoverable | kS0BlockNotLocated, kS1NoData);
    return false;
}

bool Qic02Drive::writeBlock(const std::vector<uint8_t>& block)
{
    if (mode_ != Mode::Write) {
        post(0, kS1Illegal);
        return false;
    }
    if (!present()) {
        post(kS0NoCartridge, 0);
        return false;
    }
    std::vector<uint8_t> data(block);
    data.resize(kBlockBytes, 0);
    try {
        const storage::TapeResult r =
            drive_->medium()->writeBlock(data.data(), 0, static_cast<int>(data.size()));
        if (r == storage::TapeResult::WriteProtected) {
            post(kS0WriteProtected, 0);
            return false;
        }
        if (r != storage::TapeResult::Ok) {
            post(kS0EndOfMedia, 0);
            return false;
        }
    } catch (const storage::TapeIoError& e) {
        note(fmt::format("write: {}", e.what()));
        post(kS0Unrecoverable, 0);
        return false;
    }
    erased_ = false;
    ++blocks_;
    return true;
}

std::string Qic02Drive::describe() const
{
    std::string cart = "no cartridge";
    if (present())
        cart = fmt::format("{}{}, {}", drive_->medium()->path(), writeProtected() ? " (protected)" : "",
                           drive_->medium()->readPosition().toString());
    const char* mode = mode_ == Mode::Status ? "status" : mode_ == Mode::Read ? "read" : mode_ == Mode::Write ? "write" : "idle";
    return fmt::format("QIC-02 drive: {}{}{}{}{}, {}, last command {}, status {:02X} {:02X}, {} motions, {} blocks "
                       "moved; {}",
                       ready_ ? "ready" : "not ready", exception_ ? ", exception" : "", online_ ? ", online" : "",
                       request_ ? ", request" : "", resetting_ ? ", reset" : "", mode,
                       command_ < 0 ? std::string("none") : fmt::format("{:02X}", command_), s0_, s1_, motions_,
                       blocks_, cart);
}

}  // namespace sim36::processors::microcode
