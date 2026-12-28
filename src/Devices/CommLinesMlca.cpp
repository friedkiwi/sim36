// SVC 44 on a 5360 or 5362: the multiline communications adapter (MLCA).
//
// On these machines SSP drives the adapter itself.  Its SDLC modules
// (#SDIT opens and closes a line, #SDLC runs the data link, #SDRI posts the
// completions) build every SDLC frame, control byte included, and hand the
// adapter one command per IOB: enable, receive, transmit, autoresponse.  The
// CSP's $MLIN/$MEIN take the IOB, queue it to the line, and the adapter's
// own processor runs the protocol module for the line (@MLCS secondary,
// @MLCP primary).  This file is that pair for SDLC, with the far end of the
// line either:
//   - absent: a modem on a nonswitched line with no station behind it; or
//   - a CommLinkBackend (snusnu).  For a secondary guest this model plays
//     the primary station at the other end of the cable; for a primary
//     guest it runs the adapter's autopoll over SSP's poll list and plays
//     the secondary station.  Either way it turns the guest's frames into
//     the link's XIDs, contact, PIUs and disconnects.
//
// Evidence tags in the comments:
//   [code] read from the MLCA microcode (SSP R5.1 DIAG24 $MLIN, @MLCS,
//          @MLCP listings) or from SSP R5's own #SDIT/#SDLC;
//   [S/36] an S/36 manual page (SY31-9017 SLCA MIM 30-522/523; the
//          SA21-9436-5 table of contents);
//   [S/34] SA21-9243-4 chapter 12 (the S/34 MLCA), whose commands, status
//          bits and completion codes the S/36 sources match wherever both
//          exist; used for behaviour no S/36 source describes;
//   [inferred] reasoned from the above, said so where it is used.
//
// The IOB (offsets hex) [code: $MLIN 0046-00C4 and 0249-02C6]:
//   +02..04 chain (the CSP's line queue); +06 completion: 40, plus 01 when
//   status byte 0 is not zero, 04 for a controller check; +07 protocol: 02
//   SDLC secondary, 03 SDLC primary (04/05 BSC, 06 wrap, 07 autocall, 08
//   X.21, 09 X.25, 0A LPDA); +0A command, +0B modifier; +0C station; +0D..0F
//   buffer; +10..11 its length; +12 status byte 0, +13 status byte 1;
//   +14..15 the bytes stored, set on completion as +10..11 less the residual
//   count at +1E..1F; +18 the line, 16 for line 1 ($MLIN 00C4: SI 15).
// A received frame fills the buffer: the control byte, then the
// information field [S/34 Fig 12-15; code: #SDLC reads the control byte at
// buffer+0, and points its receive buffers at IOB+40].  A transmitted
// frame is in two parts: +3F holds a count of bytes at IOB+40 sent first,
// and the buffer at +0D..0F, +10..11 bytes, follows [code: #SDLC 16D4-16DB
// and 1AD2-1AF4 move the control byte to IOB+40, set +3F to 1 and point
// +0D at the information field; $MLIN 0322-0326 reads +3F and offset 40].
// The S/34 adapter took the control byte in the buffer [S/34 Fig 12-14]:
// a buffer with +3F zero is sent as it is.  The adapter adds the address,
// the flags and the frame check.
#include <algorithm>
#include <array>

#include <fmt/format.h>

#include "Devices/CommLines.h"
#include "Devices/IoBlock.h"

namespace sim36::devices {

using namespace sdlc;

namespace {

bool isReceive(uint8_t command) { return command == 0x83 || command == 0x87; }
bool isTransmit(uint8_t command) { return command == 0x82 || command == 0x84 || command == 0x85 || command == 0x86; }

}  // namespace

const char* CommLines::mlcaCommandName(uint8_t command, uint8_t protocol)
{
    switch (command) {
    case 0x80: return "control";
    case 0x82: return "transmit, P/F on";
    case 0x83: return "receive initial";
    case 0x84: return "transmit final";
    case 0x85: return "transmit only";
    case 0x86: return "transmit initial";
    case 0x87: return "receive delayed";
    case 0x88: return protocol == 3 ? "start autopoll (RR)" : "start autoresponse";
    case 0x89: return "start autopoll (RNR)";
    case 0x8C: return "dial";
    case 0x8E: return "DSR wait";
    case 0x8F: return protocol == 3 ? "stop autopoll" : "stop autoresponse";
    default: return "unknown command";
    }
}

// ---- requests ------------------------------------------------------------

CommLines::Outcome CommLines::mlcaComplete(int iob, int code, uint8_t status0, const std::string& why)
{
    m_.writeByte(iob + kOffMlcaStatus0, status0);
    m_.writeByte(iob + kOffMlcaStatus1, 0);
    IoBlock::complete(m_, iob, code);
    trace_.comm("SVC 44 iob={:06X} MLCA complete: {:02X}, status 0 {:02X} - {}", iob, 0x40 | code, status0, why);
    return Outcome::Completed;
}

void CommLines::mlcaPostLater(Line& l, int iob, int code, uint8_t status0, const std::string& why)
{
    l.mlcaQueue.erase(std::remove_if(l.mlcaQueue.begin(), l.mlcaQueue.end(),
                                     [iob](const MlcaHeld& h) { return h.iob == iob; }),
                      l.mlcaQueue.end());
    m_.writeByte(iob + kOffMlcaStatus0, status0);
    m_.writeByte(iob + kOffMlcaStatus1, 0);
    IoBlock::complete(m_, iob, code);
    trace_.comm("SVC 44 iob={:06X} MLCA complete (line {}): {:02X}, status 0 {:02X} - {}", iob, l.number, 0x40 | code,
                status0, why);
    if (!host_.completeRetained || !host_.completeRetained(iob))
        trace_.comm("SVC 44 iob={:06X}: the requester's ACE could not be posted", iob);
}

void CommLines::mlcaReset(Line& l)
{
    l.mlcaQueue.clear();
    l.mlcaReceiving = false;
    l.mlcaIdleDeadline = -1;
    l.peer.reset();
    l.mlcaPollIob = l.mlcaPollStart = l.mlcaPollNext = l.mlcaPollChain = 0;
    l.mlcaPollStation = 0;
    l.mlcaPollStationSet = l.mlcaPollWaitsIdle = false;
    l.mlcaPollDeadline = -1;
    l.mlcaPollPasses = l.mlcaPollRrs = 0;
    l.mlcaIdleStation = 0;
}

int CommLines::mlcaFreeReceives(const Line& l) const
{
    int n = 0;
    for (const MlcaHeld& h : l.mlcaQueue)
        if (isReceive(h.command)) n++;
    return n;
}

CommLines::Outcome CommLines::mlcaRequest(int iob, const std::function<bool(int, int&)>& resolve)
{
    const uint8_t protocol = m_.readByte(iob + kOffMlcaProtocol);
    const uint8_t command = m_.readByte(iob + kOffMlcaCommand);
    const uint8_t modifier = m_.readByte(iob + kOffMlcaModifier);
    const int number = m_.readByte(iob + kOffMlcaLineCode) - kMlcaLineCodeBase;
    const int field = m_.readAddr24(iob + kOffMlcaBuffer);
    const int length = m_.readHalf(iob + kOffMlcaLength);
    trace_.comm("SVC 44 iob={:06X} MLCA {:02X}{:02X} ({}) line {} (+18={:02X}) protocol +07={:02X} station +0C={:02X} "
                "buffer +0D={:06X} length +10={}",
                iob, command, modifier, mlcaCommandName(command, protocol), number, m_.readByte(iob + kOffMlcaLineCode),
                protocol, m_.readByte(iob + kOffMlcaStation), field, length);
    if (trace_.on(monitor::TraceCommData)) {
        std::vector<uint8_t> bytes;
        for (int i = 0; i < 0x40; i++) bytes.push_back(m_.readByte(iob + i));
        trace_.commData("SVC 44 iob={:06X} MLCA IOB: {}", iob, hex(bytes));
    }

    // A line the machine does not have.  SIM/36's own answer: the MLCA's
    // for an uninstalled line is not decoded, and a controller check makes
    // SSP report the line rather than wait for it.
    Line* l = line(number);
    if (l == nullptr)
        return mlcaComplete(iob, kMlcaControllerCheck, 0,
                            fmt::format("line {} is not one of this machine's lines (SIM/36: controller check)", number));

    MlcaHeld held{iob, command, 0, length, -1};
    if (field != 0 && (length > 0 || command == 0x88 || command == 0x89) && !resolve(field, held.buffer)) {
        trace_.comm("SVC 44 iob={:06X}: buffer {:06X} is not mapped", iob, field);
        held.buffer = 0;
    }
    if ((command == 0x88 || command == 0x89) && held.buffer != 0 && trace_.on(monitor::TraceCommData)) {
        std::vector<uint8_t> bytes;
        for (int i = 0; i < 0x40; i++) bytes.push_back(m_.readByte(held.buffer + i));
        trace_.commData("SVC 44 iob={:06X} poll list at {:06X} (real {:06X}): {}", iob, field, held.buffer, hex(bytes));
    }

    // Control: 80C0 enable (loads the protocol's microcode), 80D0 reenable,
    // 8080 disable [S/36: FR TOC 12-59/60; code: $MLIN 00D2 takes 80C0 to
    // the microcode load at 00F3].
    if (command == 0x80) {
        if (modifier == 0xC0 || modifier == 0xD0) {
            // $MLIN 0116-0130 picks the line microcode by +07 [code]; this
            // model has the SDLC pair only.
            if (protocol != 2 && protocol != 3)
                return mlcaComplete(iob, kMlcaControllerCheck, 0,
                                    fmt::format("protocol +07={:02X} ({}) is not modelled; only SDLC (02/03) is "
                                                "(SIM/36: controller check)",
                                                protocol, protocol == 4 || protocol == 5 ? "BSC" : "not SDLC"));
            const bool was = l->enabled;
            mlcaReset(*l);
            l->mlcaProtocol = protocol;
            l->primary = protocol == 3;
            l->stationAddress = m_.readByte(iob + kOffMlcaStation);
            l->open = true;
            l->enabled = true;
            l->station = Station::AwaitingContact;
            const std::string attached =
                l->backend ? "carried by " + l->backend->name() : std::string("nothing connected");
            announce(*l, "attached",
                     fmt::format("SDLC line enabled by the system (MLCA, {} station {:02X}), {}",
                                 l->primary ? "primary" : "secondary", l->stationAddress, attached));
            if (l->backend && !was) {
                l->linkReady = false;
                l->peer.setPartnerReady(false);
                l->backend->enable();
            }
            // DTR is raised; a nonswitched modem answers with DSR, so the
            // 500 ms DSR check passes [S/34 12-39: 41 with status 02 only
            // when DSR stays off].
            return mlcaComplete(iob, 0, 0,
                                fmt::format("line {} {}abled as SDLC {} station {:02X}: DTR and DSR on; {}", number,
                                            modifier == 0xC0 ? "en" : "reen", l->primary ? "primary" : "secondary",
                                            l->stationAddress, attached));
        }
        if (modifier == 0x80) {
            // DTR off.  The IOBs still queued are SSP's to reclaim: #SDIT
            // clears the receive IOBs itself after the disable [S/36: LY21-
            // 0590-4 2-438 step 6], so the adapter forgets them without
            // posting [inferred].
            const std::size_t forgotten = l->mlcaQueue.size();
            if (l->backend) l->backend->terminate();
            mlcaReset(*l);
            l->open = false;
            l->enabled = false;
            l->station = Station::Inactive;
            l->linkReady = false;
            l->peer.setPartnerReady(false);
            announce(*l, "detached", "SDLC line disabled by the system (MLCA)");
            return mlcaComplete(iob, 0, 0,
                                fmt::format("line {} disabled: DTR off; {} queued IOB(s) dropped without a post",
                                            number, forgotten));
        }
        return mlcaComplete(iob, kMlcaControllerCheck, 0,
                            fmt::format("control modifier {:02X} is not modelled (SIM/36: controller check)", modifier));
    }

    if (!l->enabled)
        return mlcaComplete(iob, kMlcaControllerCheck, 0,
                            "the line is not enabled (SIM/36: controller check; the MLCA's answer is not decoded)");

    switch (command) {
    case 0x83:   // receive initial: starts queue processing [S/34 12-40]
        l->mlcaReceiving = true;
        [[fallthrough]];
    case 0x87:   // receive delayed: queued, processing not started [S/34 12-42]
        l->mlcaQueue.push_back(held);
        // A nonswitched receive has no inactivity timer [S/34 12-46: "The
        // timer is not used during receive operations on a nonswitched
        // network"]: with nothing connected it waits for ever.
        trace_.comm("SVC 44 iob={:06X}: receive IOB queued on line {} ({} receive(s) held){}", iob, number,
                    mlcaFreeReceives(*l), l->mlcaReceiving ? "" : "; queue processing not started");
        // Frames already waiting go in at the next service: a receive is
        // always posted after the request returns.
        if (!l->peer.toGuest().empty()) rung_->store(true);
        return Outcome::Retained;
    case 0x88:
    case 0x89:
        if (l->primary) {
            if (l->mlcaPollIob != 0)
                return mlcaComplete(iob, kMlcaControllerCheck, 0,
                                    "a start autopoll is already active on the line (SIM/36: controller check)");
            if (held.buffer == 0)
                return mlcaComplete(iob, kMlcaControllerCheck, 0,
                                    "start autopoll without a poll list (SIM/36: controller check)");
            // [code: $MLIN 0090/00C3 hands the MLCA IOB+0D..0F untranslated;
            // @MLCP 0303 keeps it as the start and the next fetch, and
            // clears the pass and RR counts.]  The first pass runs at the
            // next service.
            l->mlcaQueue.push_back(held);
            l->mlcaReceiving = true;
            l->mlcaPollIob = iob;
            l->mlcaPollStart = l->mlcaPollNext = held.buffer;
            // A start at a station entry goes on in the group it stopped
            // in: the chain saved from that group's control entry stays
            // [code: @MLCP keeps [4E]/[37] across starts; S/34 12-43].
            if (l->mlcaPollChain == 0) l->mlcaPollChain = held.buffer;
            l->mlcaPollStationSet = false;
            l->mlcaPollWaitsIdle = false;
            l->mlcaPollPasses = l->mlcaPollRrs = 0;
            l->mlcaPollDeadline = now();
            rung_->store(true);
            trace_.comm("SVC 44 iob={:06X}: {} active on line {}, poll list at {:06X}", iob,
                        mlcaCommandName(command, l->mlcaProtocol), number, held.buffer);
            return Outcome::Retained;
        }
        // Start autoresponse (secondary) / autopoll (primary): held until
        // the stop [S/36: TOC 12-64/65; S/34 12-43].  Autopoll's polls of
        // the poll list's stations go unanswered with nothing connected;
        // how the MLCA posts their exhaustion is not decoded, so the IOB is
        // held.
        l->mlcaQueue.push_back(held);
        trace_.comm("SVC 44 iob={:06X}: {} active on line {}", iob, mlcaCommandName(command, l->mlcaProtocol), number);
        return Outcome::Retained;
    case 0x8F: {
        // A primary's stop with autopoll off is posted as a no-op [code:
        // @MLCP 02B4].
        if (l->primary && l->mlcaPollIob == 0) return mlcaComplete(iob, 0, 0, "stop autopoll: autopoll is not active");
        // Stop: posted, then the start it stops [S/34 12-43: "If the stop
        // poll IOB is in the queue, it is posted ... The start poll is
        // posted"].  Both are posted at the next service, in that order.
        held.due = now();
        l->mlcaQueue.push_back(held);
        rung_->store(true);
        return Outcome::Retained;
    }
    case 0x8E:
        // DSR wait (primary): a nonswitched modem's DSR is already on
        // [inferred from the enable's DSR check].
        return mlcaComplete(iob, 0, 0, "data set ready is on");
    case 0x82:
    case 0x84:
    case 0x85:
    case 0x86: {
        bool now = false;
        std::string why;
        if (!mlcaTransmit(*l, held, now, why)) {
            l->mlcaQueue.push_back(held);
            trace_.comm("SVC 44 iob={:06X}: {} held: {}", iob, mlcaCommandName(command, l->mlcaProtocol), why);
            return Outcome::Retained;
        }
        (void)now;
        return mlcaComplete(iob, 0, 0, why);
    }
    default:
        break;
    }
    return mlcaComplete(iob, kMlcaControllerCheck, 0,
                        fmt::format("command {:02X}{:02X} ({}) is not modelled (SIM/36: controller check)", command,
                                    modifier, mlcaCommandName(command, l->mlcaProtocol)));
}

// A transmit IOB.  True when the frame is sent (the IOB completes 40);
// false when the adapter holds it.
bool CommLines::mlcaTransmit(Line& l, const MlcaHeld& h, bool& completeNow, std::string& why)
{
    completeNow = false;
    std::vector<uint8_t> frame;
    const int prefix = m_.readByte(h.iob + kOffMlcaPrefixLength);
    for (int i = 0; i < prefix; i++) frame.push_back(m_.readByte(h.iob + kOffMlcaPrefix + i));
    if ((m_.readByte(h.iob + 5) & 0x40) != 0 && h.length > 0) {
        // The buffer is an offset into the work area of the storage block
        // at +38..3A, as on the A/36 form (guestBytes): #SDRI takes an SNA
        // task's write and #SDLC issues it from its own task, so the task
        // translation of the issuer does not reach the data.
        const int field = m_.readAddr24(h.iob + kOffMlcaBuffer);
        if (!guestBytes(h.iob, field, h.length, [](int, int&) { return false; }, frame))
            trace_.comm("SVC 44 iob={:06X}: buffer {:06X} is not mapped; {} byte(s) not sent", h.iob, field, h.length);
    } else if (h.buffer != 0) {
        for (int i = 0; i < h.length; i++) frame.push_back(m_.readByte(h.buffer + i));
    }
    if (l.primary) {
        // A primary sends when it likes [code: @MLCP 043B-044B: the
        // address is IOB+0C, the frame the +3F bytes at +40 and then the
        // buffer; the MLCA keeps no N(S)/N(R) of its own].  The IOB is
        // posted when the frame is out; an 82, or an 86 with P, turns the
        // line round to receive, and what the station answers fills the
        // next receive IOB.
        const uint8_t address = m_.readByte(h.iob + kOffMlcaStation);
        trace_.commData("SVC 44 iob={:06X} frame out to station {:02X}: {}", h.iob, address, hex(frame));
        if (!frame.empty() && isIFrame(frame[0]) && l.backend && l.peer.state() == SdlcStation::State::Normal &&
            l.peer.writeBlocked()) {
            why = "the link's send queue is full";
            return false;
        }
        const bool turn = h.command == 0x82 || (h.command == 0x86 && !frame.empty() && (frame[0] & kPollFinal) != 0);
        l.mlcaReceiving = true;
        mlcaPrimaryFrame(l, frame, address);
        if (l.peer.writeBlocked() && !frame.empty() && isIFrame(frame[0]) && l.peer.state() == SdlcStation::State::Normal &&
            ((frame[0] >> 1) & 7) == l.peer.expected()) {
            why = "the link's send queue is full";
            return false;
        }
        // Idle detect [S/34 12-46, 3 s] when nothing will answer, or when the
        // answer must come from the partner and it does not.
        if (turn && (l.peer.awaiting() != SdlcStation::Await::None || l.peer.toGuest().empty())) {
            l.mlcaIdleDeadline = now() + kMlcaIdleDetectNs;
            l.mlcaIdleStation = address;
        }
        if (!l.peer.toGuest().empty()) rung_->store(true);
        why = fmt::format("{} sent to station {:02X}{}", frame.empty() ? std::string("frame") : frameName(frame), address,
                          !l.backend ? "; nothing connected: nothing answers" : "");
        completeNow = true;
        return true;
    }
    // A secondary sends only when the primary polls it.  With nothing
    // connected nobody does, and the IOB waits [inferred: the 16 s transmit
    // timer starts when transmission does, S/34 12-46].
    if (!l.backend || l.peer.state() == SdlcStation::State::Idle) {
        why = l.backend ? "no primary has contacted the station yet: not polled"
                        : "nothing connected: no primary polls the station";
        // A response to an XID or TEST is taken even before contact.
        if (l.backend && !frame.empty() && (unnumbered(frame[0]) == kXid || unnumbered(frame[0]) == kTest)) {
            mlcaFromGuest(l, frame);
            why = frameName(frame) + " sent to the link";
            completeNow = true;
            return true;
        }
        return false;
    }
    // The primary this model plays polls whenever the guest has something
    // queued: the frame goes now.  A PIU the link cannot take yet waits.
    if (!frame.empty() && isIFrame(frame[0]) && l.peer.writeBlocked()) {
        why = "the link's send queue is full";
        return false;
    }
    mlcaFromGuest(l, frame);
    if (l.peer.writeBlocked() && !frame.empty() && isIFrame(frame[0])) {
        why = "the link's send queue is full";
        return false;
    }
    why = (frame.empty() ? std::string("empty frame") : frameName(frame)) + " sent to the link";
    completeNow = true;
    return true;
}

// ---- the station at the other end of a link ------------------------------------
//
// SdlcStation plays it: the primary for a secondary guest, the secondary for
// a primary one.  The link carries XIDs, TEST, contact, PIUs and
// disconnects; SDLC's sequencing ends in the station.

// What the station of a line does here: traces with the line's number, and
// what the line shows.
void CommLines::mlcaConnectPeer(Line& l)
{
    SdlcStation::Hooks hooks;
    hooks.trace = [this, &l](const std::string& text) { trace_.comm("line {}: {}", l.number, text); };
    hooks.link = [&l](SdlcStation::Link link) {
        if (link == SdlcStation::Link::Contacted)
            l.station = Station::Contacted;
        else if (link == SdlcStation::Link::AwaitingContact)
            l.station = Station::AwaitingContact;
        else if (l.station == Station::Contacted)
            l.station = Station::Open;
    };
    hooks.announce = [this, &l](const char* state, const std::string& message) { announce(l, state, message); };
    hooks.answered = [&l] { l.mlcaIdleDeadline = -1; };
    // A primary's answers go into its receive IOBs.
    hooks.room = [this, &l] { return mlcaFreeReceives(l) - static_cast<int>(l.peer.toGuest().size()); };
    l.peer.setHooks(std::move(hooks));
    l.peer.setBackend(l.backend.get());
    l.peer.setGuestPrimary(l.primary);
}

// A frame a secondary guest sent.
void CommLines::mlcaFromGuest(Line& l, const std::vector<uint8_t>& frame)
{
    if (frame.empty()) return;
    trace_.comm("line {}: guest -> {}", l.number, frameName(frame));
    trace_.commData("line {}: guest frame {}", l.number, hex(frame));
    l.peer.setGuestPrimary(l.primary);
    l.peer.fromGuest(frame, 0);
}

// A frame from a primary guest to the station at `address`.  Answers are
// queued for the guest; an answer the partner gives later is awaited.
void CommLines::mlcaPrimaryFrame(Line& l, const std::vector<uint8_t>& frame, uint8_t address)
{
    if (frame.empty()) return;
    trace_.comm("line {}: guest -> station {:02X}: {}", l.number, address, frameName(frame));
    l.peer.setGuestPrimary(l.primary);
    l.peer.fromGuest(frame, address);
}

// Fill receive IOBs with the frames for the guest, in queue order.
bool CommLines::mlcaDeliver(Line& l)
{
    bool posted = false;
    while (!l.peer.toGuest().empty() && l.mlcaReceiving) {
        auto it = std::find_if(l.mlcaQueue.begin(), l.mlcaQueue.end(),
                               [](const MlcaHeld& h) { return isReceive(h.command); });
        if (it == l.mlcaQueue.end()) break;
        const MlcaHeld h = *it;
        std::vector<uint8_t> frame = std::move(l.peer.toGuest().front());
        l.peer.toGuest().pop_front();
        uint8_t status = 0;
        int stored = static_cast<int>(frame.size());
        if (stored > h.length) {
            // The buffer fills; the rest of the frame is lost [S/34 12-38;
            // status 10, receive buffer overrun: SY31-9017 30-523].
            stored = h.length;
            status = kMlcaOverrun;
        }
        if (h.buffer != 0)
            for (int i = 0; i < stored; i++) m_.writeByte(h.buffer + i, frame[static_cast<std::size_t>(i)]);
        else
            stored = 0;
        // +14..15 = +10..11 less the residual at +1E..1F [code: $MLIN
        // 02B9-02C6]; the residual is written to match.
        m_.writeHalf(h.iob + kOffMlcaResidual, static_cast<uint16_t>(h.length - stored));
        m_.writeHalf(h.iob + kOffMlcaReceived, static_cast<uint16_t>(stored));
        // A primary's receive carries the sending station [S/34 12-42 note
        // 2; code: @MLCP posts the received address, [62], at +0C].
        if (l.primary) m_.writeByte(h.iob + kOffMlcaStation, l.peer.address());
        trace_.commData("line {}: receive IOB {:06X} filled, {} byte(s): {}", l.number, h.iob, stored,
                        hex(std::vector<uint8_t>(frame.begin(), frame.begin() + stored)));
        mlcaPostLater(l, h.iob, status != 0 ? kMlcaError : 0, status,
                      fmt::format("frame received: {}", frameName(frame)));
        posted = true;
    }
    return posted;
}

bool CommLines::mlcaRetryHeldTransmits(Line& l)
{
    bool posted = false;
    std::vector<MlcaHeld> held = l.mlcaQueue;
    for (const MlcaHeld& h : held) {
        if (!isTransmit(h.command)) continue;
        bool now = false;
        std::string why;
        if (!mlcaTransmit(l, h, now, why)) break;   // in order: the rest wait too
        mlcaPostLater(l, h.iob, 0, 0, why);
        posted = true;
    }
    return posted;
}

// A link event.  False for one the common code handles (link up and down,
// circuits).
bool CommLines::mlcaTakeEvent(Line& l, const CommLinkEvent& e)
{
    l.peer.setGuestPrimary(l.primary);
    return l.peer.takeEvent(e);
}

bool CommLines::mlcaService(Line& l)
{
    bool posted = false;
    const long long t = now();
    // A secondary's stops, in order, each followed by the start it stops.
    // A primary's stop waits for the entry in process [code: @MLCP
    // 05C4-05C9: the stop is honoured at an entry boundary]; the pass runs
    // whole here, so only an unanswered poll holds it back.
    std::vector<MlcaHeld> held = l.mlcaQueue;
    for (const MlcaHeld& h : held) {
        if (h.command != 0x8F || h.due < 0 || h.due > t) continue;
        if (l.primary && l.mlcaPollWaitsIdle) continue;
        mlcaPostLater(l, h.iob, 0, 0, fmt::format("{} posted", mlcaCommandName(0x8F, l.mlcaProtocol)));
        if (l.primary && l.mlcaPollIob != 0) {
            mlcaEndAutopoll(l, 0, "autopoll ended by the stop");
        } else {
            auto start = std::find_if(l.mlcaQueue.begin(), l.mlcaQueue.end(),
                                      [](const MlcaHeld& s) { return s.command == 0x88 || s.command == 0x89; });
            if (start != l.mlcaQueue.end())
                mlcaPostLater(l, start->iob, 0, 0,
                              fmt::format("{} ended by the stop", mlcaCommandName(start->command, l.mlcaProtocol)));
        }
        posted = true;
    }
    if (l.primary) posted = mlcaDeliver(l) || posted;
    // A primary's idle detect ran out with nothing on the line: the next
    // receive IOB is posted 41, status 01, with the station that was polled
    // [code: @MLCP 0A29, 0516; #SDLC 265A reads +0C].
    if (l.mlcaIdleDeadline >= 0 && l.mlcaIdleDeadline <= t) {
        l.mlcaIdleDeadline = -1;
        l.peer.stopAwaiting();
        auto it = std::find_if(l.mlcaQueue.begin(), l.mlcaQueue.end(),
                               [](const MlcaHeld& h) { return isReceive(h.command); });
        if (it != l.mlcaQueue.end()) {
            m_.writeHalf(it->iob + kOffMlcaResidual, static_cast<uint16_t>(it->length));
            m_.writeHalf(it->iob + kOffMlcaReceived, 0);
            if (l.primary) m_.writeByte(it->iob + kOffMlcaStation, l.mlcaIdleStation);
            mlcaPostLater(l, it->iob, kMlcaError, kMlcaIdle,
                          fmt::format("idle detected: station {:02X} did not answer (S/34 12-46 idle detect, 3 s)",
                                      l.mlcaIdleStation));
            posted = true;
        }
        if (l.primary && l.mlcaPollWaitsIdle) {
            l.mlcaPollWaitsIdle = false;
            mlcaEndAutopoll(l, 0, "a polled station did not answer");
            posted = true;
        }
    }
    if (l.primary) {
        if (l.backend && !l.peer.writeBlocked()) posted = mlcaRetryHeldTransmits(l) || posted;
        if (l.mlcaPollIob != 0 && !l.mlcaPollWaitsIdle && l.mlcaPollDeadline >= 0 && l.mlcaPollDeadline <= t)
            posted = mlcaPollPass(l) || posted;
        return posted;
    }
    if (l.backend) {
        if (!l.peer.writeBlocked()) posted = mlcaRetryHeldTransmits(l) || posted;
        posted = mlcaDeliver(l) || posted;
    }
    return posted;
}

long long CommLines::mlcaNextDeadline(const Line& l) const
{
    long long next = l.mlcaIdleDeadline;
    if (l.mlcaPollIob != 0 && !l.mlcaPollWaitsIdle && l.mlcaPollDeadline >= 0 &&
        (next < 0 || l.mlcaPollDeadline < next))
        next = l.mlcaPollDeadline;
    for (const MlcaHeld& h : l.mlcaQueue)
        if (h.due >= 0 && (next < 0 || h.due < next)) next = h.due;
    return next;
}

// ---- a primary guest: autopoll ------------------------------------------------
//
// SSP's #SDLC starts autopoll (8800) whenever it has nothing to send, and
// sends nothing while it runs: #SDRI puts every transmit (XID, SNRM, data)
// on its station's intermediate transmit queue in the poll list, and only
// the start-autopoll IOB's post makes #SDLC look at the queue [code: #SDLC
// 1657 returns while LCB+15 bit 80 is on; 1587 -> 2AA4 -> 16F2 on the 8800
// completion].  The MLCA walks the poll list [code: @MLCP 0303, 05C4-05E9,
// 0389-03C8, 0570-05C3, 049E-04E5]:
//
//   group control entry: +02 bit 10 group, 20 stop polling (go to the
//     chain), +03..05 the chain to the next group;
//   station entry (0x18 bytes; the MLCA reads the first 12): +00 address,
//     +01 N(R) in bits 70 and N(S) in bits 07, +02 bit 40 last entry, 08
//     operational, +03 bit 80 normal response mode, 40 RNR expected, 01
//     timeout ERP, +06..07 the intermediate transmit queue (tested for
//     zero), +08..09 the slow poll interval, +0A..0B the slow poll counter
//     (the only field written back).
//
// For each operational station: timeout ERP ends autopoll (start IOB 41,
// status 01); a queued transmit ends it (40) unless an RNR is expected; a
// station in normal response mode is sent RR (RNR for 8900) with P and
// stays polled while it answers exactly the RR expected, with N(R) equal
// to the station's N(S); any other answer goes to the next receive IOB and
// ends autopoll; a station not in normal response mode is slow polled
// (TEST with P when its counter runs out; an answer ends autopoll and is
// discarded).  At the end of a pass the MLCA waits for its pass timer and
// starts again [S/34 12-52: 131 ms; the S/36 timer's units are not
// decoded].  The start IOB is posted last: +0C the station of the entry in
// process, +14..15 the passes, +16..17 the RRs that matched.

bool CommLines::mlcaPollPass(Line& l)
{
    const int limit = m_.backingBytes() - kMlcaPollEntry;
    auto entryAt = [&](int at, std::array<uint8_t, 12>& e) {
        if (at <= 0 || at > limit) return false;
        for (int i = 0; i < 12; i++) e[static_cast<std::size_t>(i)] = m_.readByte(at + i);
        return true;
    };
    auto chainOf = [](const std::array<uint8_t, 12>& e) { return (e[3] << 16) | (e[4] << 8) | e[5]; };
    const int before = mlcaFreeReceives(l);
    for (int steps = 0; steps < 256; steps++) {
        const int at = l.mlcaPollNext;
        std::array<uint8_t, 12> e{};
        if (!entryAt(at, e)) {
            mlcaEndAutopoll(l, kMlcaAdapterCheck,
                            fmt::format("poll list entry {:06X} is outside storage (SIM/36: adapter check)", at));
            return true;
        }
        if ((e[2] & 0x10) != 0) {   // group control
            l.mlcaPollChain = chainOf(e);
            l.mlcaPollNext = (e[2] & 0x20) != 0 ? l.mlcaPollChain : at + kMlcaPollEntry;
        } else {
            l.mlcaPollStation = e[0];
            l.mlcaPollStationSet = true;
            l.mlcaPollNext = (e[2] & 0x40) != 0 ? l.mlcaPollChain : at + kMlcaPollEntry;
            if ((e[2] & 0x08) != 0) {
                const uint8_t ctl2 = e[3];
                const bool queued = ((e[6] << 8) | e[7]) != 0;
                const bool erp = (ctl2 & 0x01) != 0;
                const bool nrm = (ctl2 & 0x80) != 0;
                // [code: @MLCP 03A2-03B8] a station in normal response
                // mode: timeout ERP ends autopoll (41, status 01); a queued
                // transmit ends it (40) unless an RNR is expected.  A
                // station that is not: with nothing queued it is passed
                // over (timeout ERP ends autopoll); with a transmit queued,
                // a slow poll interval of 0 ends autopoll (40), the
                // timeout ERP bit ends it 41.
                if (nrm || !queued) {
                    if (erp) {
                        mlcaEndAutopoll(l, kMlcaIdle, fmt::format("station {:02X} has its timeout ERP bit on", e[0]));
                        return true;
                    }
                } else if (((e[8] << 8) | e[9]) == 0) {
                    mlcaEndAutopoll(l, 0, fmt::format("station {:02X} has a transmit queued", e[0]));
                    return true;
                } else if (erp) {
                    mlcaEndAutopoll(l, kMlcaIdle, fmt::format("station {:02X} has its timeout ERP bit on", e[0]));
                    return true;
                }
                if (nrm && queued && (ctl2 & 0x40) == 0) {
                    mlcaEndAutopoll(l, 0, fmt::format("station {:02X} has a transmit queued", e[0]));
                    return true;
                }
                if ((ctl2 & 0x80) != 0) {
                    // Normal poll.
                    const bool rnr = m_.readByte(l.mlcaPollIob + kOffMlcaCommand) == 0x89;
                    const uint8_t nr = static_cast<uint8_t>((e[1] >> 4) & 7);
                    const uint8_t poll = static_cast<uint8_t>((rnr ? 0x15 : 0x11) | (nr << 5));
                    const uint8_t expected = static_cast<uint8_t>(((ctl2 & 0x40) != 0 ? 0x15 : 0x11) | ((e[1] & 7) << 5));
                    trace_.commData("line {}: autopoll: {} to station {:02X}", l.number,
                                    frameName({poll}), e[0]);
                    const std::size_t had = l.peer.toGuest().size();
                    mlcaPrimaryFrame(l, {poll}, e[0]);
                    if (l.peer.toGuest().size() == had) {
                        // Nothing answers: idle detect, then autopoll ends.
                        l.mlcaPollWaitsIdle = true;
                        l.mlcaIdleDeadline = now() + kMlcaIdleDetectNs;
                        l.mlcaIdleStation = e[0];
                        l.peer.stopAwaiting();
                        return false;
                    }
                    if (l.peer.toGuest().size() == had + 1 && l.peer.toGuest().back().size() == 1 &&
                        l.peer.toGuest().back()[0] == expected) {
                        // The RR expected: nonproductive, keep polling.
                        l.peer.toGuest().pop_back();
                        l.mlcaPollRrs = std::min(l.mlcaPollRrs + 1, 0xFFFF);
                    } else {
                        mlcaDeliver(l);
                        mlcaEndAutopoll(l, 0, fmt::format("station {:02X} answered {}", e[0],
                                                          l.peer.toGuest().empty() ? std::string("a frame") : "frames"));
                        return true;
                    }
                } else if (queued) {
                    // Slow poll [code: @MLCP 03B3-03C6].
                    const int interval = (e[8] << 8) | e[9];
                    // The counter counts passes down to the slow poll
                    // [code: @MLCP 03B4-03C3 decrements it and polls at 0,
                    // writing it back].  A counter already 0 is taken as
                    // "poll now", the S/34 rule [S/34 Fig 12-21 byte 7: "If
                    // zero, the station is polled"]: #SDIT opens a station
                    // with it 0 [code: #SDIT 1551-159F] and #SDLC clears it
                    // on every frame [code: #SDLC 1D1B], and read as a
                    // 16-bit wrap the first XID would wait 65535 passes.
                    // [inferred]
                    const int was = (e[10] << 8) | e[11];
                    int counter = was == 0 ? 0 : was - 1;
                    if (counter == 0) {
                        const bool answers = l.backend && l.linkReady;
                        trace_.commData("line {}: autopoll: TEST P/F (slow poll) to station {:02X}: {}", l.number,
                                        e[0], answers ? "answered" : "no answer");
                        if (answers) {
                            // Any answer ends autopoll; the frame is not
                            // stored [code: @MLCP 05B0 -> 049E].
                            mlcaEndAutopoll(l, 0, fmt::format("station {:02X} answered the slow poll", e[0]));
                            return true;
                        }
                        counter = interval;
                    }
                    m_.writeHalf(at + 0x0A, static_cast<uint16_t>(counter));
                }
            }
        }
        if (l.mlcaPollNext == l.mlcaPollStart) {
            l.mlcaPollPasses = std::min(l.mlcaPollPasses + 1, 0xFFFF);
            l.mlcaPollDeadline = now() + kMlcaPollPassNs;
            return mlcaFreeReceives(l) != before;
        }
    }
    mlcaEndAutopoll(l, kMlcaAdapterCheck, "the poll list does not come back to its start (SIM/36: adapter check)");
    return true;
}

void CommLines::mlcaEndAutopoll(Line& l, uint8_t status0, const std::string& why)
{
    const int iob = l.mlcaPollIob;
    if (iob == 0) return;
    l.mlcaPollIob = 0;
    l.mlcaPollDeadline = -1;
    l.mlcaPollWaitsIdle = false;
    // A stop still queued is posted first [code: @MLCP 049E].
    std::vector<MlcaHeld> held = l.mlcaQueue;
    for (const MlcaHeld& h : held)
        if (h.command == 0x8F) mlcaPostLater(l, h.iob, 0, 0, "stop autopoll posted");
    if (l.mlcaPollStationSet) m_.writeByte(iob + kOffMlcaStation, l.mlcaPollStation);
    m_.writeHalf(iob + kOffMlcaReceived, static_cast<uint16_t>(l.mlcaPollPasses));
    m_.writeHalf(iob + kOffMlcaReceived + 2, static_cast<uint16_t>(l.mlcaPollRrs));
    mlcaPostLater(l, iob, status0 != 0 ? kMlcaError : 0, status0,
                  fmt::format("autopoll ended: {} (station {:02X}, {} pass(es), {} RR(s))", why, l.mlcaPollStation,
                              l.mlcaPollPasses, l.mlcaPollRrs));
}

// ---- show and snapshot -------------------------------------------------------

std::string CommLines::mlcaDescribe(const Line& l) const
{
    int receives = 0, transmits = 0, other = 0;
    for (const MlcaHeld& h : l.mlcaQueue) {
        if (isReceive(h.command)) receives++;
        else if (isTransmit(h.command)) transmits++;
        else other++;
    }
    const bool autoActive = std::any_of(l.mlcaQueue.begin(), l.mlcaQueue.end(),
                                        [](const MlcaHeld& h) { return h.command == 0x88 || h.command == 0x89; });
    const char* peer = l.peer.state() == SdlcStation::State::Normal     ? ", link in normal response mode"
                       : l.peer.state() == SdlcStation::State::SnrmSent ? ", SNRM sent to the guest"
                       : l.peer.state() == SdlcStation::State::DiscSent ? ", DISC sent to the guest"
                                                          : "";
    return fmt::format("line{}: MLCA, {}, {} station {:02X}, {} receive IOB(s) held{}, {} transmit(s) held, {}{}{}\n",
                       l.number, l.enabled ? "open, enabled" : "not open, not enabled", l.primary ? "primary" : "secondary",
                       l.stationAddress, receives, l.mlcaReceiving ? "" : " (queue not started)", transmits,
                       autoActive ? (l.primary ? "autopoll active" : "autoresponse active")
                                  : (l.primary ? "autopoll off" : "autoresponse off"),
                       other > (autoActive ? 1 : 0) ? fmt::format(", {} other", other - (autoActive ? 1 : 0)) : "",
                       peer);
}

void CommLines::mlcaCapture(std::vector<int>& v) const
{
    const long long t = now();
    v.push_back(static_cast<int>(lines_.size()));
    for (const auto& [number, l] : lines_) {
        v.push_back(number);
        v.push_back(l->mlcaProtocol);
        v.push_back(l->mlcaReceiving ? 1 : 0);
        v.push_back(l->mlcaIdleDeadline < 0 ? -1
                                            : static_cast<int>(std::max<long long>(0, (l->mlcaIdleDeadline - t) / 1000000)));
        v.push_back(static_cast<int>(l->mlcaQueue.size()));
        for (const MlcaHeld& h : l->mlcaQueue) {
            v.push_back(h.iob);
            v.push_back(h.command);
            v.push_back(h.buffer);
            v.push_back(h.length);
            v.push_back(h.due < 0 ? -1 : 0);
        }
    }
}

bool CommLines::mlcaRestore(const std::vector<int>& v, std::size_t& at, std::string& failure)
{
    auto next = [&](int lo, int hi, int& out) {
        if (at >= v.size() || v[at] < lo || v[at] > hi) return false;
        out = v[at++];
        return true;
    };
    const long long t = now();
    int count = 0;
    if (!next(0, 64, count)) return false;
    for (int i = 0; i < count; i++) {
        int number = 0, protocol = 0, receiving = 0, idleMs = 0, n = 0;
        if (!next(1, 15, number) || !next(0, 255, protocol) || !next(0, 1, receiving) || !next(-1, 1 << 30, idleMs) ||
            !next(0, 4096, n))
            return false;
        Line* l = line(number);
        if (l == nullptr) {
            failure = fmt::format("the snapshot has communications line {}, which this machine does not", number);
            return false;
        }
        mlcaReset(*l);
        l->mlcaProtocol = static_cast<uint8_t>(protocol);
        l->mlcaReceiving = receiving != 0;
        l->mlcaIdleDeadline = idleMs < 0 ? -1 : t + static_cast<long long>(idleMs) * 1000000;
        for (int k = 0; k < n; k++) {
            MlcaHeld h;
            int command = 0, due = 0;
            if (!next(1, m_.backingBytes() - 1, h.iob) || !next(0, 255, command) ||
                !next(0, m_.backingBytes() - 1, h.buffer) || !next(0, 0xFFFF, h.length) || !next(-1, 0, due))
                return false;
            h.command = static_cast<uint8_t>(command);
            h.due = due < 0 ? -1 : t;
            l->mlcaQueue.push_back(h);
        }
    }
    return true;
}

}  // namespace sim36::devices
