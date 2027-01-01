#include "Gui/DisplayTerminal.h"

#include <algorithm>
#include <utility>

#include "Devices/TextKeys.h"
#include "Host/DataStream5250.h"
#include "Storage/Ebcdic.h"

namespace sim36::gui {

namespace ds = host::ds5250;
using Opcode = host::WorkstationOpcode;
using Flags = host::WorkstationRecordFlags;

namespace {

constexpr uint8_t kDupCharacter = 0x1C;

bool isAttribute(uint8_t b) { return (b & 0xE0) == 0x20; }

// The control characters of a text that a 3477 can show.
bool isTextCode(uint8_t b)
{
    switch (b) {
    case 0x01: case 0x02: case 0x03: case 0x05: case 0x06: case 0x09: case 0x0C: case 0x1A: case 0x1E: case 0x41: return true;
    default: return false;
    }
}

char16_t shownCharacter(uint8_t b)
{
    if (b == kDupCharacter) return u'*';
    if (b < 0x40) return u' ';
    const uint16_t c = storage::Ebcdic::toUnicode(b);
    return c < 0x20 || (c >= 0x7F && c < 0xA0) ? u' ' : static_cast<char16_t>(c);
}

}  // namespace

// SC30-3533's attributes as a colour display shows them.
DisplayTerminal::Look DisplayTerminal::look(uint8_t attribute)
{
    Look l;
    if ((attribute & 0x07) == 0x07) {
        l.hidden = true;
        return l;
    }
    const bool second = (attribute & 0x02) != 0;
    l.reverse = (attribute & 0x01) != 0;
    l.underline = (attribute & 0x04) != 0;
    switch ((attribute >> 3) & 3) {
    case 0: l.color = second ? Color::White : Color::Green; break;
    case 1:
        l.color = Color::Red;
        l.blink = second;
        break;
    case 2:
        l.color = second ? Color::Yellow : Color::Turquoise;
        l.separators = true;
        break;
    default: l.color = second ? Color::Blue : Color::Pink; break;
    }
    return l;
}

// Runs `work` under the lock, then sends what it left to send.
template <typename F>
void DisplayTerminal::act(F&& work)
{
    std::vector<Record> out;
    Send send;
    {
        std::lock_guard<std::mutex> lock(gate_);
        work();
        out.swap(outgoing_);
        send = send_;
    }
    if (send)
        for (const Record& r : out) send(r);
    if (changed_) changed_();
}

DisplayTerminal::DisplayTerminal(std::function<void()> changed) : changed_(std::move(changed))
{
    devices::editTextScreen(screen_, text_);
}

// ---- the machine's side ----------------------------------------------------------

void DisplayTerminal::attach(const std::shared_ptr<DisplayTerminal>& terminal, host::LocalTerminals& stations,
                             const std::string& station)
{
    const std::weak_ptr<host::LocalTerminalSession> session = stations.session(station);
    if (session.expired() || terminal->connected()) return;
    terminal->connect([session](const Record& r) {
        if (const auto s = session.lock()) s->submit(r);
    });
    if (!stations.attach(station, {[terminal](const Record& r) { terminal->receive(r); },
                                   [terminal] { terminal->disconnect(); }}))
        terminal->disconnect();
}

void DisplayTerminal::clear()
{
    outgoing_.clear();
    saved_.clear();
    screen_.reset();
    screen_.setMessageWaiting(false);
    text_.apply({ds::kEsc, ds::kClearUnit});
    showCodes_ = false;
    read_ = Read::ModifiedFields;
}

void DisplayTerminal::connect(Send send)
{
    act([&] {
        clear();
        send_ = std::move(send);
    });
}

void DisplayTerminal::disconnect()
{
    act([&] {
        clear();
        send_ = nullptr;
    });
}

bool DisplayTerminal::connected() const
{
    std::lock_guard<std::mutex> lock(gate_);
    return send_ != nullptr;
}

void DisplayTerminal::receive(const Record& record)
{
    act([&] {
        switch (record.opcode) {
        case Opcode::SaveScreen: saveScreen(); break;
        case Opcode::ReadScreen: outgoing_.emplace_back(Opcode::ReadScreen, Flags::None, screen_.cells()); break;
        case Opcode::ReadImmediate: readImmediate(); break;
        case Opcode::RestoreScreen: restoreScreen(record.data); break;
        case Opcode::CancelInvite: screen_.cancelRead(); break;
        case Opcode::TurnOnMessageLight: screen_.setMessageWaiting(true); break;
        case Opcode::TurnOffMessageLight: screen_.setMessageWaiting(false); break;
        case Opcode::Invite:
        case Opcode::PutGet:
            apply(record.data);
            noteRead(record.data);
            screen_.beginRead();
            break;
        default:
            apply(record.data);
            // Alone it ends the session: a read still outstanding goes too.
            if (record.data == std::vector<uint8_t>{ds::kEsc, ds::kClearUnit}) screen_.cancelRead();
            break;
        }
        collect();
    });
}

void DisplayTerminal::apply(const std::vector<uint8_t>& data)
{
    if (data.empty()) return;
    screen_.apply(data.data(), static_cast<int>(data.size()));
    text_.apply(data);
    devices::showTextScreen(screen_, text_);
}

// Which read command the record ends with, for the form of the answer.
void DisplayTerminal::noteRead(const std::vector<uint8_t>& data)
{
    ds::Tokenizer tokens(data.data(), 0, static_cast<int>(data.size()));
    ds::Token t;
    while (tokens.next(t)) {
        if (t.kind != ds::Kind::Command) continue;
        if (t.code == ds::kReadInputFields) read_ = Read::Fields;
        else if (t.code == ds::kReadMdtFields || t.code == ds::kReadMdtFieldsAlternate) read_ = Read::ModifiedFields;
    }
}

void DisplayTerminal::saveScreen()
{
    std::vector<uint8_t> body = screen_.save();
    if (saved_.size() >= kSaved) saved_.erase(saved_.begin());
    saved_.push_back({body, text_.captureState()});
    outgoing_.emplace_back(Opcode::SaveScreen, Flags::None, std::move(body));
}

// The read outstanding stays, and so do the marks of changed text.
void DisplayTerminal::readImmediate()
{
    const auto now = screen_.inputNow();
    std::vector<uint8_t> body = now.hasFields() ? now.all : std::vector<uint8_t>{now.row, now.col, now.aid};
    if (text_.textMode()) {
        text_.setCursor(now.row, now.col);
        body = text_.buildInput(now.aid);
    }
    outgoing_.emplace_back(Opcode::PutGet, Flags::None, std::move(body));
}

void DisplayTerminal::restoreScreen(const std::vector<uint8_t>& data)
{
    if (!screen_.restore(data.data(), static_cast<int>(data.size()))) {
        // The console's images are data streams the core made.
        apply(data);
        return;
    }
    const auto kept = std::find_if(saved_.rbegin(), saved_.rend(), [&](const Saved& s) { return s.body == data; });
    if (kept != saved_.rend()) text_.restoreState(kept->text);
    if (screen_.text()) devices::showTextScreen(screen_, text_);
}

void DisplayTerminal::collect()
{
    using Request = devices::TwinaxScreen::Request;
    const Request request = screen_.takeRequest();
    if (request != Request::None)
        outgoing_.emplace_back(Opcode::NoOperation, request == Request::Attention ? Flags::Attention : Flags::SystemRequest,
                               std::vector<uint8_t>());
    const auto in = screen_.takeInput();
    if (!in) return;
    std::vector<uint8_t> body = in->modified;
    if (read_ == Read::Fields && in->hasFields()) body = in->all;
    // DW/36 reads its editor with an ordinary read when Help has ended.
    if (text_.textMode()) {
        text_.setCursor(in->row, in->col);
        body = text_.buildInput(in->aid);
        text_.clearPending();
    }
    outgoing_.emplace_back(Opcode::PutGet, Flags::None, std::move(body));
}

// ---- the operator's side ---------------------------------------------------------

void DisplayTerminal::setLocked(bool locked)
{
    act([&] { locked_ = locked; });
}

void DisplayTerminal::operate(Key key, uint8_t value)
{
    act([&] {
        if (locked_ || !send_) return;
        screen_.operate(key, value);
        collect();
    });
}

// 0 when the code page does not have it.
uint8_t DisplayTerminal::encode(char32_t character)
{
    if (character < 0x20) return 0;
    const uint8_t b = storage::Ebcdic::fromChar(static_cast<uint32_t>(character));
    if (b < 0x40 || (b == storage::Ebcdic::kSubstitute && character != U'?')) return 0;
    return b;
}

bool DisplayTerminal::type(char32_t character)
{
    const uint8_t b = encode(character);
    if (b == 0) return false;
    operate(Key::Character, b);
    return true;
}

bool DisplayTerminal::textFunction(char letter)
{
    {
        std::lock_guard<std::mutex> lock(gate_);
        if (!screen_.text()) return false;
    }
    if (letter == 'T') {
        act([&] { showCodes_ = !showCodes_; });
        return true;
    }
    if (host::ConsoleDisplay::kTextFunctions.find(letter) == std::string_view::npos) return false;
    operate(Key::TextFunction, static_cast<uint8_t>(letter));
    return true;
}

bool DisplayTerminal::typable(int position) const
{
    for (const auto& f : screen_.fields())
        if (!f.bypass() && position >= f.start && position < f.start + f.typable()) return true;
    return false;
}

void DisplayTerminal::endOfField()
{
    act([&] {
        if (locked_) return;
        if (screen_.text()) {
            screen_.operate(Key::End);
            return;
        }
        const int at = screen_.cursor();
        for (const auto& f : screen_.fields()) {
            if (f.bypass() || at < f.start || at >= f.start + f.length) continue;
            const auto blank = [&](int n) {
                const uint8_t b = screen_.cells()[static_cast<std::size_t>(f.start + n)];
                return b == 0x00 || b == 0x40;
            };
            int end = f.typable();
            while (end > 0 && blank(end - 1)) --end;
            screen_.pointTo(f.start + std::min(end, f.typable() - 1));
            return;
        }
    });
}

void DisplayTerminal::pointTo(int position)
{
    act([&] {
        if (locked_ || position < 0 || position >= screen_.size()) return;
        // Out of insert mode, in which the cursor cannot leave the field.
        if (screen_.inserting() && !screen_.text()) screen_.operate(Key::Reset);
        screen_.pointTo(position);
    });
}

void DisplayTerminal::paste(const std::u32string& text)
{
    act([&] {
        if (locked_) return;
        if (screen_.text()) {
            for (const char32_t c : text) {
                if (c == U'\r') continue;
                const uint8_t b = encode(c);
                if (c == U'\n') screen_.operate(Key::FieldExit);
                else if (c == U'\t') screen_.operate(Key::Tab);
                else screen_.operate(Key::Character, b != 0 ? b : storage::Ebcdic::kSubstitute);
                if (screen_.inError()) break;
            }
            collect();
            return;
        }
        if (screen_.inhibited()) return;
        if (screen_.inserting()) screen_.operate(Key::Reset);
        const int column = screen_.cursor() % screen_.cols();
        int row = screen_.cursor() / screen_.cols(), at = screen_.cursor();
        for (const char32_t c : text) {
            if (c == U'\r') continue;
            if (c == U'\n') {
                if (++row >= screen_.rows()) break;
                at = row * screen_.cols() + column;
                continue;
            }
            if (c == U'\t') {
                screen_.operate(Key::Tab);
                at = screen_.cursor();
                row = at / screen_.cols();
            } else if (at < screen_.size()) {
                if (typable(at)) {
                    const uint8_t b = encode(c);
                    if (screen_.cursor() != at) screen_.pointTo(at);
                    if (!screen_.inhibited()) screen_.operate(Key::Character, b != 0 ? b : storage::Ebcdic::kSubstitute);
                }
                ++at;
            }
            // An operator error, or a field that enters by itself.
            if (screen_.inhibited()) break;
        }
        collect();
    });
}

std::u16string DisplayTerminal::copy(int from, int to) const
{
    const Picture p = picture();
    const int last = p.rows * p.cols - 1;
    from = std::clamp(from, 0, last);
    to = std::clamp(to, 0, last);
    const auto rows = std::minmax({from / p.cols, to / p.cols}), cols = std::minmax({from % p.cols, to % p.cols});
    std::u16string text;
    for (int row = rows.first; row <= rows.second; ++row) {
        std::u16string line;
        for (int col = cols.first; col <= cols.second; ++col)
            line += p.cells[static_cast<std::size_t>(row * p.cols + col)].character;
        line.erase(line.find_last_not_of(u' ') + 1);
        if (row != rows.first) text += u"\r\n";
        text += line;
    }
    return text;
}

// ---- the picture -------------------------------------------------------------------

DisplayTerminal::Picture DisplayTerminal::picture() const
{
    std::lock_guard<std::mutex> lock(gate_);
    Picture p;
    p.rows = screen_.rows();
    p.cols = screen_.cols();
    p.cells.resize(static_cast<std::size_t>(screen_.size()));
    const auto paint = [&](int first, int count, auto&& byteAt) {
        Look now;
        for (int n = first; n < first + count; ++n) {
            const uint8_t b = byteAt(n);
            Cell& c = p.cells[static_cast<std::size_t>(n)];
            c = Cell();
            if (isAttribute(b)) {
                now = look(b);
                continue;
            }
            c.look = now;
            // A hidden character does not leave the display.
            if (now.hidden) continue;
            c.character = shownCharacter(b);
            if (screen_.text() && (showCodes_ || n == screen_.cursor()) && isTextCode(b)) c.code = b;
        }
    };
    paint(0, screen_.size(), [&](int n) { return screen_.cells()[static_cast<std::size_t>(n)]; });
    // The error line has attributes of its own; the rows below keep theirs.
    if (const int line = screen_.errorLine(); line >= 0)
        paint(line * p.cols, p.cols, [&](int n) { return screen_.shown(n); });
    p.cursor = screen_.cursor();
    p.connected = send_ != nullptr;
    p.locked = locked_;
    p.inhibited = screen_.inhibited();
    p.error = screen_.inError();
    p.inserting = screen_.inserting();
    p.messageWaiting = screen_.messageWaiting();
    return p;
}

bool DisplayTerminal::takeAlarm()
{
    std::lock_guard<std::mutex> lock(gate_);
    return screen_.takeAlarm();
}

}  // namespace sim36::gui
