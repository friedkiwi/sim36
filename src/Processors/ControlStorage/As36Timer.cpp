// Transient 0A, the timer transient (the A/36 host's timer component):
// operation 00 (date only), 20 (register), 30 (inquire, 34 wait, 38
// cancel), 40 and 50 (format a time), the expiry dispatch the timer
// second-level interrupt handler runs, and the timer side of task end.
//
// A guest timer is a 16-byte 'TQ' entry in the system queue space, chained
// on system queue 54 in due order:
//   +0..1   E3D8 'TQ'
//   +2      the TRB's control byte (80 post, 40 wait, 10 neither)
//   +3      bit 80 while queued; the low nibble is the expiry subtype, zero
//           for every guest entry
//   +4      the key
//   +5..7   the action control element for control 80, else the task block
//   +9..11  the queue-54 chain
//   +12..15 the due time, in 8.192 ms units of the free-running timer
// The entry lives in guest storage and carries all of the timer's state;
// the free-running timer is machine time, which a snapshot carries too.
// Subtypes 1..4 belong to timers the machine registers for itself at IPL
// (the timer initialisation); none of those run here, so every entry on
// queue 54 is a guest entry.
#include "Processors/ControlStorage/As36ControlStorageProcessor.h"

#include <algorithm>
#include <climits>

#include <fmt/format.h>

#include "Processors/ControlStorage/ActionControlElement.h"
#include "Processors/ControlStorage/GuestLowStorage.h"
#include "Processors/ControlStorage/TaskBlock.h"

namespace sim36::processors::controlstorage {

namespace {

constexpr uint8_t kControlPost = 0x80;      // TRB+0: complete the ACE at expiry
constexpr uint8_t kControlWait = 0x40;      // TRB+0: the issuer waits for expiry
constexpr uint8_t kControlNone = 0x10;      // TRB+0: no notification
constexpr uint8_t kQDifferentTask = 0x10;   // rb+21: the timer's task is named in XR1
constexpr uint8_t kQEventType = 0x04;       // rb+21: the request supplies the event type
constexpr uint8_t kSystemQueueFifo = 0x40;  // the system queue enqueue's flags
constexpr uint8_t kDequeue = 0x20;
constexpr uint8_t kInlineWait = 0x04;       // operation 34
constexpr uint8_t kInlineCancel = 0x08;     // operation 38
constexpr uint8_t kInlineFindDiscard = 0x28;  // ace+9 bits the timer find tests for
constexpr long long kUnitNanoseconds = 8192000LL;
constexpr uint32_t kMachineDayUnits = 0x00A0EEBB;

}  // namespace

// Transient 0A.  The timer request block is reached through saved XR2 and
// only the high nibble of inline 2 selects the operation.  Before it
// dispatches, the transient writes the current date as three two-digit zoned
// fields at TRB+8, +10 and +12 (the zoned-date formatter), for every operation.
bool As36ControlStorageProcessor::transientTimer(uint8_t inline2, int xr2, int taskBlock, int requestBlock)
{
    const uint8_t operation = static_cast<uint8_t>(inline2 & 0xF0);

    int block;
    if (!resolveThreeByteAddress(xr2, block)) return false;

    const machine::GuestClock::Civil now = m_.clock.timeOfDay();
    writeTimerDate(block, now);

    switch (operation) {
    case 0x00:
        return timerDateOnly(block, requestBlock, now);
    case 0x20:
        return registerNativeTimer(inline2, block, taskBlock, requestBlock);
    case 0x30:
        return inquireNativeTimer(inline2, block, taskBlock, requestBlock);
    case 0x40:
    case 0x50:
        return formatTimerValue(inline2, block, now);
    default:
        return refuse("transient 0A (timer): XR2 TRB {:06X}, operation {:02X} (inline {:02X}) is machine check 24, which "
                      "is not modelled; only the date at +8..+13 was written",
                      block, operation, inline2);
    }
}

// Operation 00: nothing beyond the pre-dispatch date, for a
// privileged caller; an unprivileged one is machine check 23, which is not
// modelled.  MSIPL issues it with its 08 01 date/time buffer and #CPON with
// its own TRB; neither reads the block back.
bool As36ControlStorageProcessor::timerDateOnly(int block, int requestBlock, const machine::GuestClock::Civil& now)
{
    if (!RequestBlock::isPrivileged(m_, requestBlock))
        return refuse("transient 0A (timer): operation 00 TRB {:06X} from an unprivileged request block {:06X} is machine "
                      "check 23, "
                      "which is not modelled; only the date at +8..+13 was written",
                      block, requestBlock);
    trace_.csp("transient 0A (timer): XR2 TRB {:06X}, operation 00 -> zoned date {:02}/{:02}/{:02} at +8..+13 (the "
               "pre-dispatch date; emulator date-order policy MMDDYY); nothing else",
               block, now.month, now.day, now.year % 100);
    return true;
}

// Operations 40 and 50: the timer-value formatter on (TRB, value), with
// the value the current time of day in timer units (timer manager request 6) for 40 and
// the fullword at TRB+4..+7 for 50.  Synchronous, with no post, wait or
// scheduler effect.
bool As36ControlStorageProcessor::formatTimerValue(uint8_t inline2, int block, const machine::GuestClock::Civil& now)
{
    const uint8_t representation = static_cast<uint8_t>(m_.readByte(block) & 0x0F);
    if (!isTimerRepresentation(representation)) {
        return refuse("transient 0A (timer): XR2 TRB {:06X}, operation {:02X}, representation {:X} is machine check 18 in "
                      "the timer-value formatter, which is not modelled; only the date at +8..+13 was written",
                      block, inline2, representation);
    }
    const bool timeOfDay = (inline2 & 0xF0) == 0x40;
    const uint32_t units =
        timeOfDay ? timeOfDayTimerUnits(now)
                  : (static_cast<uint32_t>(m_.readHalf(block + 4)) << 16) | static_cast<uint32_t>(m_.readHalf(block + 6));
    writeTimerRepresentation(block, representation, units);

    const uint32_t seconds = timerUnitsToSeconds(units);
    const std::string source = timeOfDay ? std::string("the time of day") : fmt::format("the units {:08X} at +4..+7", units);
    if (representation == 0x08 || representation == 0x01) {
        trace_.csp("transient 0A (timer): XR2 TRB {:06X}, operation {:02X}, representation {:X} -> zoned {:02}:{:02}:{:02} "
                   "{:02}/{:02}/{:02} at +2..+13 ({}; guest clock; emulator date-order policy MMDDYY); no task post, wait, "
                   "or scheduling side effect",
                   block, inline2, representation, seconds / 3600U, (seconds / 60U) % 60U, seconds % 60U, now.month, now.day,
                   now.year % 100, source);
    } else {
        trace_.csp("transient 0A (timer): XR2 TRB {:06X}, operation {:02X}, representation {:X} -> +2..+3 = 0000, +4..+7 = "
                   "{:08X} ({} of {}), zoned date {:02}/{:02}/{:02} at +8..+13 (guest clock; emulator date-order policy "
                   "MMDDYY); no task post, wait, or scheduling side effect",
                   block, inline2, representation, representation == 0x02 ? units : seconds,
                   representation == 0x02 ? fmt::format("{} timer unit(s) of 8.192 ms", units)
                                          : fmt::format("{} second(s)", seconds),
                   source, now.month, now.day, now.year % 100);
    }
    return true;
}

// The representations the timer-value formatter formats; any other is
// machine check 18.
bool As36ControlStorageProcessor::isTimerRepresentation(uint8_t representation)
{
    return representation == 0x08 || representation == 0x01 || representation == 0x04 || representation == 0x02;
}

// The units-to-seconds conversion: whole seconds are units x 128 / 15625, truncated.
uint32_t As36ControlStorageProcessor::timerUnitsToSeconds(uint32_t units)
{
    return static_cast<uint32_t>((static_cast<unsigned long long>(units) * 128ULL) / 15625ULL);
}

// The time of day in 8.192 ms timer units since midnight, the value
// timer manager request 6 returns (the host timer modulo 00A0EEBB units)
// and SVC 2E hands back.
uint32_t As36ControlStorageProcessor::timeOfDayTimerUnits(const machine::GuestClock::Civil& now)
{
    double totalMs = ((now.hour * 60.0 + now.minute) * 60.0 + now.second) * 1000.0 + now.millisecond;
    long long units = static_cast<long long>(totalMs / kTimerUnitMilliseconds);
    if (units >= kTimerUnitsPerDay) units = kTimerUnitsPerDay - 1;
    if (units < 0) units = 0;
    return static_cast<uint32_t>(units);
}

// The timer-value formatter writes a timer value into TRB+2..+7 by the
// representation in TRB+0's low nibble:
//   8 and 1: the zoned-time formatter, zoned HHMMSS at +2..+7;
//   4: the units-to-seconds conversion, +2..+3 = 0000 and the whole
//      seconds as a big-endian
//      fullword at +4..+7;
//   2: +2..+3 = 0000 and the timer units themselves as a big-endian
//      fullword at +4..+7.
// The caller has checked isTimerRepresentation.
void As36ControlStorageProcessor::writeTimerRepresentation(int block, uint8_t representation, uint32_t units)
{
    const uint32_t seconds = timerUnitsToSeconds(units);
    if (representation == 0x08 || representation == 0x01) {
        writeZonedTwoDigits(block + 2, static_cast<int>(seconds / 3600U));
        writeZonedTwoDigits(block + 4, static_cast<int>((seconds / 60U) % 60U));
        writeZonedTwoDigits(block + 6, static_cast<int>(seconds % 60U));
        return;
    }
    const uint32_t value = representation == 0x02 ? units : seconds;
    m_.writeHalf(block + 2, 0x0000);
    m_.writeHalf(block + 4, static_cast<uint16_t>(value >> 16));
    m_.writeHalf(block + 6, static_cast<uint16_t>(value));
}

// The three zoned date fields the zoned-date formatter writes, in the order the native date
// format selects; MMDDYY here, emulator policy.
void As36ControlStorageProcessor::writeTimerDate(int block, const machine::GuestClock::Civil& now)
{
    writeZonedTwoDigits(block + 8, now.month);
    writeZonedTwoDigits(block + 10, now.day);
    writeZonedTwoDigits(block + 12, now.year % 100);
}

// The host timer read (request 2): the free-running timer, in 8.192 ms units of machine
// time.  Machine time does not move when the guest sets its date or time,
// and a snapshot carries it, so a restored entry keeps its due time.
uint32_t As36ControlStorageProcessor::timerCounter() const
{
    return static_cast<uint32_t>(m_.clock.machineNanoseconds() / kUnitNanoseconds);
}

uint32_t As36ControlStorageProcessor::timerEntryDue(int entry) const
{
    return (static_cast<uint32_t>(m_.readHalf(entry + kTimerEntryDue)) << 16) | m_.readHalf(entry + kTimerEntryDue + 2);
}

// The remaining-interval read: the due time less now, or zero once it has passed.
uint32_t As36ControlStorageProcessor::timerEntryRemaining(int entry) const
{
    const uint32_t due = timerEntryDue(entry), now = timerCounter();
    return due > now ? due - now : 0;
}

// The interval read: the interval a TRB asks for, in timer units, by the
// representation in TRB+0's low nibble.
//   8: zoned HHMMSS at +2..+7, relative.  Only each digit's low nibble is
//      used (hours x 36000 + x 3600, minutes x 600 + x 60, seconds x 10 +
//      x 1, with no range check).
//   1: the same, as a time of day.  It is set against timer manager request 6, the time
//      of day in units, and a time already past moves on by a whole day
//      (00A0EEBB units) until it is not, so the interval runs to the next
//      occurrence; a time equal to now is zero.
//   4: whole seconds, a big-endian fullword at +4..+7.
//   2: timer units, a big-endian fullword at +4..+7.
// Seconds become units through the seconds-to-units conversion: x 15625 /
// 128, truncated, with no clamp.  Any other representation is machine check 24; false then.
bool As36ControlStorageProcessor::timerIntervalUnits(int block, uint32_t& units)
{
    auto toUnits = [](unsigned long long seconds) { return static_cast<uint32_t>((seconds * 15625ULL) / 128ULL); };
    auto fullword = [this, block]() {
        return (static_cast<uint32_t>(m_.readHalf(block + 4)) << 16) | static_cast<uint32_t>(m_.readHalf(block + 6));
    };
    const uint8_t representation = static_cast<uint8_t>(m_.readByte(block) & 0x0F);
    if (representation == 0x08 || representation == 0x01) {
        auto digit = [this, block](int offset) { return static_cast<unsigned long long>(m_.readByte(block + offset) & 0x0F); };
        const unsigned long long seconds =
            (digit(2) * 10 + digit(3)) * 3600 + (digit(4) * 10 + digit(5)) * 60 + digit(6) * 10 + digit(7);
        units = toUnits(seconds);
        if (representation == 0x01) {
            const uint32_t now = timeOfDayTimerUnits(m_.clock.timeOfDay());
            uint32_t target = units;
            while (target < now) target += kMachineDayUnits;
            units = target - now;
        }
        return true;
    }
    if (representation == 0x04) {
        units = toUnits(fullword());
        return true;
    }
    if (representation == 0x02) {
        units = fullword();
        return true;
    }
    return false;
}

// The timer owner lookup: the task a timer belongs to.  The issuer, unless the
// TRB asks for a post (control 80) and the request's Q byte has bit 10:
// then the task block whose address the ACE build copied from XR1 to ace+29..31,
// or none at all when that does not carry the 'TB' eyecatcher.
int As36ControlStorageProcessor::timerTargetTask(int block, int taskBlock, int requestBlock)
{
    if ((m_.readByte(block) & kControlPost) == 0) return taskBlock;
    if ((m_.readByte(requestBlock + RequestBlock::kOffQByte) & kQDifferentTask) == 0) return taskBlock;
    const int named = RequestBlock::readXr1Field(m_, requestBlock);
    return TaskBlock::isTaskBlock(m_, named) ? named : 0;
}

// The task a queued entry belongs to (the timer find): the task
// its ACE names at +19..21 for a posting timer, entry+5..7 otherwise.
int As36ControlStorageProcessor::timerEntryOwner(int entry) const
{
    const int field = m_.readAddr24(entry + kTimerEntryOwner);
    if ((m_.readByte(entry + kTimerEntryControl) & kControlPost) == 0) return field;
    if (field <= 0 || field + ActionControlElement::kSize > m_.backingBytes()) return 0;
    return m_.readAddr24(field + ActionControlElement::kOffTaskBlock);
}

// The timer find: the queue-54 entry of this task and key, walking the
// chain at entry+9..11.  When there is none and the request's operation
// byte (ace+9) has bit 20 or 08, it also looks on the task's complete
// event queue (tb+45..47) for a timer element that already completed
// there - event type 01xx with the key at ace+31 - and discards the first
// one it finds (dequeued, and its 32 bytes freed).  The answer is still
// "none".
int As36ControlStorageProcessor::findTimerEntry(uint8_t inline2, int tb, uint8_t key)
{
    const int header = GuestLowStorage::queueHeader(kTimerQueue);
    int entry = m_.readAddr24(header);
    for (int steps = 0; entry != 0; steps++) {
        if (!chainStepValid(entry, steps, header)) break;
        if (timerEntryOwner(entry) == tb && m_.readByte(entry + kTimerEntryKey) == key) return entry;
        entry = m_.readAddr24(entry + kTimerEntryChainLast - 2);
    }

    if ((inline2 & kInlineFindDiscard) == 0 || !TaskBlock::isTaskBlock(m_, tb)) return 0;
    const int completeQueue = tb + TaskBlock::kOffCompleteQueue;
    int ace = m_.readAddr24(completeQueue);
    for (int steps = 0; ace != 0; steps++) {
        if (!chainStepValid(ace, steps, completeQueue)) break;
        if ((m_.readHalf(ace + ActionControlElement::kOffEventType) & 0xFF00) == kTimerEventType &&
            m_.readByte(ace + ActionControlElement::kOffXr1Copy + 2) == key) {
            queueOperation(completeQueue, ace, ActionControlElement::kChainLastByte, kDequeue);
            releaseQueueSpaceElement(ace);
            trace_.csp("transient 0A (timer): the timer find discards the completed timer element {:06X} (key {:02X}) from "
                       "the "
                       "complete event queue of task block {:06X}",
                       ace, key, tb);
            return 0;
        }
        ace = m_.readAddr24(ace + ActionControlElement::kOffChainLink);
    }
    return 0;
}

// The timer element purge posts nothing.  Every element on
// system queue 29 whose ace+13..15 names this entry is dequeued and freed.
void As36ControlStorageProcessor::purgeTimerAces(int entry, const std::string& call)
{
    const int header = GuestLowStorage::queueHeader(kTimerAceQueue);
    for (int guard = 0; guard < 4096; guard++) {
        int ace = m_.readAddr24(header), found = 0;
        for (int steps = 0; ace != 0; steps++) {
            if (!chainStepValid(ace, steps, header)) return;
            if (m_.readAddr24(ace + ActionControlElement::kOffXr1) == entry) {
                found = ace;
                break;
            }
            ace = m_.readAddr24(ace + ActionControlElement::kOffChainLink);
        }
        if (found == 0) return;
        queueOperation(header, found, ActionControlElement::kChainLastByte, kDequeue);
        releaseQueueSpaceElement(found);
        trace_.csp("{}: element {:06X} of timer entry {:06X} dequeued from queue {} and freed; nothing posted",
                   call, found, entry, kTimerAceQueue);
    }
}

// The timer enqueue: unless the entry is already queued (+3 bit 80), mark it
// queued, store its due time - the free-running timer plus the interval -
// at +12..15, and chain it on queue 54 after every entry due no later.
void As36ControlStorageProcessor::insertTimerEntry(int entry, uint32_t interval)
{
    const uint8_t subtype = m_.readByte(entry + kTimerEntrySubtype);
    if ((subtype & kTimerEntryQueued) != 0) return;
    m_.writeByte(entry + kTimerEntrySubtype, static_cast<uint8_t>(kTimerEntryQueued | subtype));
    const uint32_t due = timerCounter() + interval;
    m_.writeHalf(entry + kTimerEntryDue, static_cast<uint16_t>(due >> 16));
    m_.writeHalf(entry + kTimerEntryDue + 2, static_cast<uint16_t>(due));

    const int header = GuestLowStorage::queueHeader(kTimerQueue);
    int previousField = header;
    int at = m_.readAddr24(header);
    for (int steps = 0; at != 0; steps++) {
        if (!chainStepValid(at, steps, header)) break;
        if (due < timerEntryDue(at)) break;
        previousField = at + kTimerEntryChainLast - 2;
        at = m_.readAddr24(previousField);
    }
    m_.writeAddr24(entry + kTimerEntryChainLast - 2, at);
    m_.writeAddr24(previousField, entry);
}

// The timer dequeue: unchain the entry from queue 54, clear its queued bit,
// and return what was left of its interval (the remaining-interval read).
uint32_t As36ControlStorageProcessor::dequeueTimerEntry(int entry, const std::string& call)
{
    const uint32_t remaining = timerEntryRemaining(entry);
    const bool dequeued =
        queueOperation(GuestLowStorage::queueHeader(kTimerQueue), entry, kTimerEntryChainLast, kDequeue);
    m_.writeByte(entry + kTimerEntrySubtype, static_cast<uint8_t>(m_.readByte(entry + kTimerEntrySubtype) & 0x0F));
    if (!dequeued) trace_.csp("{}: timer entry {:06X} was not on queue {}", call, entry, kTimerQueue);
    return remaining;
}

// A timer entry is a 16-byte system queue space assignment; the free returns it.
void As36ControlStorageProcessor::freeTimerEntry(int entry)
{
    if (heap_.contains(entry)) heap_.free(entry, kTimerEntryBytes, "timer queue entry");
}

// The free of a 32-byte element out of the system queue space: through the
// ACE allocator when it handed the element out, so its ownership record
// goes too, and directly otherwise.
void As36ControlStorageProcessor::releaseQueueSpaceElement(int ace)
{
    if (aces_.owns(ace))
        aces_.release(ace);
    else if (heap_.contains(ace))
        heap_.free(ace, ActionControlElement::kSize, "free ACE");
}

// The timer side of task end for one entry (the timer dequeue at task end
// and the end-of-task cleanup): the timer dequeue, then a 16-byte free when
// +3 is zero.
void As36ControlStorageProcessor::releaseTimerEntryAtTaskEnd(int entry, const std::string& call)
{
    dequeueTimerEntry(entry, call);
    const bool freed = m_.readByte(entry + kTimerEntrySubtype) == 0;
    if (freed) freeTimerEntry(entry);
    trace_.csp("{}: timer entry {:06X} (key {:02X}) leaves queue {}{}", call, entry, m_.readByte(entry + kTimerEntryKey),
               kTimerQueue, freed ? " and is freed" : "; its subtype is not zero, so it is kept");
}

// The timer wait: TB_STAT2 bit 08 off, then the task wait with wait code 04
// while tb+6 is held at zero and restored afterwards.  The expiry's
// post of 04 to the task block is what ends this wait.
bool As36ControlStorageProcessor::timerWait(int taskBlock, int block, uint8_t inline2)
{
    const uint8_t deferred = m_.readByte(taskBlock + TaskBlock::kOffDeferredWait);
    m_.writeByte(taskBlock + TaskBlock::kOffDeferredWait, 0);
    m_.writeByte(taskBlock + TaskBlock::kOffStat2, static_cast<uint8_t>(m_.readByte(taskBlock + TaskBlock::kOffStat2) & ~0x08));
    trace_.csp("transient 0A (timer): operation {:02X} TRB {:06X} -> timer wait: task block {:06X} waits on 04 until the "
               "timer expires",
               inline2, block, taskBlock);
    enableDispatching("transient 0A", "timer wait, via the task wait");
    taskWaitReturn(taskBlock, 0x04, 0x50, 0x00, "transient 0A timer wait");
    m_.writeByte(taskBlock + TaskBlock::kOffDeferredWait, deferred);
    return waitAndDispatch(taskBlock, "transient 0A timer wait");
}

// Operation 20.  The TRB gives the control byte (80
// post, 40 wait, 10 neither; 80 needs a privileged caller, machine check
// 25), the key at +1 (zero is machine check 29) and the interval (the
// interval read).  An entry of the
// same task and key is reused: a posting one has its pending element
// discarded first (the timer element purge), and it leaves queue 54 (the
// timer dequeue).  Otherwise a
// new 16-byte entry is assigned (the system queue space assign).
//
// A posting timer keeps the request's element: entry+5..7 names it, and it
// goes on system queue 29 (the system queue enqueue) with +13..15 naming the
// entry - the entry is the event control mask the ACE post uses at expiry -
// +19..21 the task to post, +22..23 event type 0100 unless the Q byte
// supplies one, +28 = C8 and +29..31 = 00 01 key.  The issuer is then
// posted 08 at once and the element stays with the timer.  A
// waiting timer (40) waits in the timer wait; control 10 does neither.
bool As36ControlStorageProcessor::registerNativeTimer(uint8_t inline2, int block, int taskBlock, int requestBlock)
{
    const uint8_t control = m_.readByte(block);
    const uint8_t key = m_.readByte(block + 1);
    const uint8_t q = m_.readByte(requestBlock + RequestBlock::kOffQByte);

    if ((control & kControlPost) != 0 && !RequestBlock::isPrivileged(m_, requestBlock))
        return refuse("transient 0A (timer): operation 20 TRB {:06X} control {:02X} asks for a post from an unprivileged "
                      "request block {:06X}, which is machine check 25 and is not modelled",
                      block, control, requestBlock);

    const int target = timerTargetTask(block, taskBlock, requestBlock);
    if (target == 0) {
        trace_.csp("transient 0A (timer): operation 20 TRB {:06X} control {:02X}, Q {:02X}: XR1 {:06X} is not a task block, "
                   "so the timer owner lookup answers zero and nothing is registered",
                   block, control, q, RequestBlock::readXr1Field(m_, requestBlock));
        return true;
    }
    if (key == 0)
        return refuse("transient 0A (timer): operation 20 TRB {:06X} key 00 is machine check 29 in the timer find, which is "
                      "not "
                      "modelled",
                      block);

    int entry = findTimerEntry(inline2, target, key);
    const bool replaced = entry != 0;
    if (replaced) {
        if ((m_.readByte(entry + kTimerEntryControl) & kControlPost) != 0)
            purgeTimerAces(entry, "transient 0A timer purge (replacement)");
        dequeueTimerEntry(entry, "transient 0A (timer)");
    }

    uint32_t interval = 0;
    if (!timerIntervalUnits(block, interval))
        return refuse("transient 0A (timer): operation 20 TRB {:06X} shape {:02X} {:02X}: representation {:X} is machine "
                      "check 24 in "
                      "the interval read, which is not modelled",
                      block, control, key, control & 0x0F);
    if ((control & (kControlPost | kControlWait | kControlNone)) == 0)
        return refuse("transient 0A (timer): operation 20 TRB {:06X} control {:02X} has none of 80, 40 or 10, which is "
                      "machine check "
                      "26 and is not modelled",
                      block, control);

    if (!replaced) {
        entry = heap_.allocate(kTimerEntryBytes, "timer queue entry");
        if (entry == 0)
            return refuse("transient 0A (timer): operation 20 TRB {:06X}: the system queue space cannot assign the 16-byte "
                          "timer entry (the system queue space assign)",
                          block);
        for (int i = 0; i < kTimerEntryBytes; i++) m_.writeByte(entry + i, 0);
    }
    m_.writeHalf(entry, kTimerEntryEyecatcher);
    m_.writeByte(entry + kTimerEntryControl, control);
    m_.writeByte(entry + kTimerEntrySubtype, 0);
    m_.writeByte(entry + kTimerEntryKey, key);

    int ace = 0;
    if ((control & kControlPost) != 0) {
        ace = aces_.allocate();
        if (ace == 0) {
            if (!replaced) freeTimerEntry(entry);
            return refuse("transient 0A (timer): operation 20 TRB {:06X}: the system queue space cannot assign the "
                          "request's 32-byte element",
                          block);
        }
        ActionControlElement::build(m_, ace, requestBlock, taskBlock, q);
        m_.writeAddr24(entry + kTimerEntryOwner, ace);
        m_.writeByte(ace + ActionControlElement::kOffFlags, 0xC8);
        m_.writeAddr24(ace + ActionControlElement::kOffTaskBlock, target);
        m_.writeAddr24(ace + ActionControlElement::kOffXr1, entry);
        if ((q & kQEventType) == 0) m_.writeHalf(ace + ActionControlElement::kOffEventType, kTimerEventType);
        m_.writeAddr24(ace + ActionControlElement::kOffXr1Copy, 0x000100 | key);
        queueOperation(GuestLowStorage::queueHeader(kTimerAceQueue), ace, ActionControlElement::kChainLastByte,
                       kSystemQueueFifo);
    } else {
        m_.writeAddr24(entry + kTimerEntryOwner, target);
    }
    insertTimerEntry(entry, interval);

    trace_.csp("transient 0A (timer): operation 20 registered TRB {:06X}, TB {:06X}, key {:02X}, control {:02X}, interval "
               "{} unit(s) (8.192 ms), {}; entry {:06X} on queue {} due at {:08X}{}",
               block, target, key, control, interval, replaced ? "replaced prior registration" : "new registration", entry,
               kTimerQueue, timerEntryDue(entry),
               ace != 0 ? fmt::format(", element {:06X} kept on queue {} for the expiry", ace, kTimerAceQueue)
                        : std::string());

    if ((control & kControlPost) != 0) {
        trace_.csp("transient 0A (timer): TRB {:06X} control {:02X} -> immediate post(TB {:06X}, 08)",
                   block, control, taskBlock);
        postTaskConditionsFromTransient(taskBlock, 0x08, "transient 0A immediate timer post");
        return true;
    }
    if ((control & kControlWait) != 0 && TaskBlock::isTaskBlock(m_, taskBlock)) return timerWait(taskBlock, block, inline2);
    trace_.csp("transient 0A (timer): TRB {:06X} control {:02X} -> no immediate post and no wait", block, control);
    return true;
}

// Operation 30: find the entry of this task and key.
//   34 (inline bit 04): entry+2 |= 40, then the timer wait - the issuer
//      waits for
//      the expiry, and the TRB is not written.
//   38 (inline bit 08): a posting entry's pending element is discarded
//      (the timer element purge), the entry leaves queue 54 (the timer
//      dequeue) and is freed, and the
//      remaining interval goes to the TRB.
//   30: the remaining interval (the remaining-interval read) goes to the
//      TRB; the timer runs on.
// With no entry the TRB gets zero.  The result is written by the timer-value formatter in
// the TRB's own representation.
bool As36ControlStorageProcessor::inquireNativeTimer(uint8_t inline2, int block, int taskBlock, int requestBlock)
{
    const uint8_t key = m_.readByte(block + 1);
    const uint8_t representation = static_cast<uint8_t>(m_.readByte(block) & 0x0F);
    const bool waits = (inline2 & kInlineWait) != 0;

    const int target = timerTargetTask(block, taskBlock, requestBlock);
    if (target == 0) {
        trace_.csp("transient 0A (timer): operation {:02X} TRB {:06X}: XR1 {:06X} is not a task block, so the timer owner "
                   "lookup answers "
                   "zero and the transient returns",
                   inline2, block, RequestBlock::readXr1Field(m_, requestBlock));
        return true;
    }
    if (key == 0)
        return refuse("transient 0A (timer): operation {:02X} TRB {:06X} key 00 is machine check 29 in the timer find, which is "
                      "not modelled",
                      inline2, block);

    const int entry = findTimerEntry(inline2, target, key);
    if (entry != 0 && waits) {
        m_.writeByte(entry + kTimerEntryControl, static_cast<uint8_t>(m_.readByte(entry + kTimerEntryControl) | kControlWait));
        trace_.csp("transient 0A (timer): operation {:02X} TRB {:06X}, TB {:06X}, key {:02X}: entry {:06X} control |= 40",
                   inline2, block, target, key, entry);
        if (!TaskBlock::isTaskBlock(m_, taskBlock)) return true;
        return timerWait(taskBlock, block, inline2);
    }
    if (!isTimerRepresentation(representation))
        return refuse("transient 0A (timer): operation {:02X} TRB {:06X} representation {:X} is machine check 18 in the "
                      "timer-value formatter, which is not modelled",
                      inline2, block, representation);

    uint32_t remaining = 0;
    std::string what;
    if (entry == 0) {
        what = "no matching registration";
    } else if ((inline2 & kInlineCancel) != 0) {
        if ((m_.readByte(entry + kTimerEntryControl) & kControlPost) != 0) purgeTimerAces(entry, "transient 0A timer purge (cancel)");
        remaining = dequeueTimerEntry(entry, "transient 0A (timer)");
        freeTimerEntry(entry);
        what = fmt::format("matching registration removed (entry {:06X} freed)", entry);
    } else {
        remaining = timerEntryRemaining(entry);
        what = fmt::format("matching registration left armed (entry {:06X})", entry);
    }
    writeTimerRepresentation(block, representation, remaining);

    const uint32_t seconds = timerUnitsToSeconds(remaining);
    trace_.csp("transient 0A (timer): operation {:02X} TRB {:06X}, TB {:06X}, key {:02X}: {}, remaining {} unit(s) -> {} at "
               "+2..+7; no guest task post",
               inline2, block, target, key, what, remaining,
               representation == 0x08 || representation == 0x01
                   ? fmt::format("zoned {:02}:{:02}:{:02}", seconds / 3600U, (seconds / 60U) % 60U, seconds % 60U)
                   : fmt::format("representation {:X} fullword {:08X}", representation,
                                 representation == 0x02 ? remaining : seconds));
    return true;
}

// The head of queue 54, when it is a guest timer entry.
int As36ControlStorageProcessor::timerQueueHead() const
{
    const int entry = m_.readAddr24(GuestLowStorage::queueHeader(kTimerQueue));
    if (entry <= 0 || entry + kTimerEntryBytes > m_.backingBytes()) return 0;
    return m_.readHalf(entry) == kTimerEntryEyecatcher ? entry : 0;
}

int As36ControlStorageProcessor::millisecondsUntilNextNativeTimer() const
{
    const int entry = timerQueueHead();
    if (entry == 0) return -1;
    const long long due = static_cast<long long>(timerEntryDue(entry)) * kUnitNanoseconds;
    const long long now = m_.clock.machineNanoseconds();
    if (due <= now) return 0;
    const long long milliseconds = (due - now + 999999LL) / 1000000LL;
    if (milliseconds >= static_cast<long long>(INT32_MAX)) return INT32_MAX;
    return static_cast<int>(std::max(1LL, milliseconds));
}

std::vector<As36ControlStorageProcessor::NativeTimerInfo> As36ControlStorageProcessor::nativeTimerState() const
{
    std::vector<NativeTimerInfo> result;
    const int header = GuestLowStorage::queueHeader(kTimerQueue);
    const long long now = m_.clock.machineNanoseconds();
    int entry = m_.readAddr24(header);
    for (int steps = 0; entry > 0 && steps < 4096; steps++) {
        if (entry + kTimerEntryBytes > m_.backingBytes() || m_.readHalf(entry) != kTimerEntryEyecatcher) break;
        NativeTimerInfo info;
        info.entry = entry;
        info.control = m_.readByte(entry + kTimerEntryControl);
        info.key = m_.readByte(entry + kTimerEntryKey);
        info.type = static_cast<uint8_t>(m_.readByte(entry + kTimerEntrySubtype) & 0x0F);
        info.taskBlock = timerEntryOwner(entry);
        info.ace = (info.control & kControlPost) != 0 ? m_.readAddr24(entry + kTimerEntryOwner) : 0;
        info.due = timerEntryDue(entry);
        info.remainingUnits = timerEntryRemaining(entry);
        const long long delta = static_cast<long long>(info.due) * kUnitNanoseconds - now;
        if (delta > 0) {
            const long long value = (delta + 999999LL) / 1000000LL;
            info.millisecondsUntilDue = value >= static_cast<long long>(INT32_MAX) ? INT32_MAX : static_cast<int>(value);
        }
        info.expiryDisposition = (info.control & kControlPost) != 0
                                     ? "one shot: ACE post, the kept element to the task"
                                     : (info.control & kControlWait) != 0 ? "one shot: post(TB, 04) ends the timer wait"
                                                                          : "one shot: unlinked, nothing posted";
        result.push_back(info);
        entry = m_.readAddr24(entry + kTimerEntryChainLast - 2);
    }
    return result;
}

// The timer interrupt handler looks only at the head of queue 54 and acts when the
// free-running timer has reached its due time; a guest entry's subtype is
// zero, so it takes the one-shot subtype-0 arm:
//   - control 80: the ACE post of (entry+5..7, 0, 29).  The element's event
//     control mask (ace+13..15) is the entry itself: while its +2..4 are
//     not zero they are cleared, +6 = 40, the element leaves queue 29 and,
//     its +28 bit 80 being set, is completed to the task at ace+19..21.
//   - then, re-reading +2: bit 40 posts the task at +5..7 with 04, ending
//     the timer wait.  A posting entry's +2 was just cleared, so it never does.
//   - the entry leaves queue 54 (the timer dequeue) and is freed.
bool As36ControlStorageProcessor::serviceDueNativeTimers(int& expired)
{
    expired = 0;
    bool guestTaskReadied = false;

    for (int guard = 0; guard < 4096; guard++) {
        const int entry = timerQueueHead();
        if (entry == 0 || timerCounter() < timerEntryDue(entry)) break;
        expired++;

        const uint8_t control = m_.readByte(entry + kTimerEntryControl);
        const uint8_t key = m_.readByte(entry + kTimerEntryKey);
        if ((control & kControlPost) != 0) {
            const int ace = m_.readAddr24(entry + kTimerEntryOwner);
            const int ecm = m_.readAddr24(ace + ActionControlElement::kOffXr1);
            if (m_.readAddr24(ecm + Ecm::kOffAceAddress) != 0) {
                const int tb = m_.readAddr24(ace + ActionControlElement::kOffTaskBlock);
                trace_.csp("native timer expiry: entry {:06X}, TB {:06X}, key {:02X}, control {:02X} -> ACE post(element "
                           "{:06X}, 0, {}), one shot",
                           entry, tb, key, control, ace, kTimerAceQueue);
                Ecm::post(m_, ecm, 0);
                queueOperation(GuestLowStorage::queueHeader(kTimerAceQueue), ace, ActionControlElement::kChainLastByte,
                               kDequeue);
                if ((m_.readByte(ace + ActionControlElement::kOffFlags) & ActionControlElement::kFlagsBase) != 0) {
                    const bool waiting = TaskBlock::isTaskBlock(m_, tb) && TaskBlock::isWaiting(m_, tb);
                    completeToTask(ace, 0, "native timer expiry");
                    if (waiting && !TaskBlock::isWaiting(m_, tb)) guestTaskReadied = true;
                }
            }
        }
        if ((m_.readByte(entry + kTimerEntryControl) & kControlWait) != 0) {
            const int tb = m_.readAddr24(entry + kTimerEntryOwner);
            trace_.csp("native timer expiry: entry {:06X}, control {:02X} -> post(TB {:06X}, 04), one shot", entry,
                       control, tb);
            if (postTaskConditionsFromTransient(tb, 0x04, "native timer expiry")) guestTaskReadied = true;
        }
        if ((control & (kControlPost | kControlWait)) == 0)
            trace_.csp("native timer expiry: entry {:06X}, key {:02X}, control {:02X} -> unlinked, nothing posted", entry, key,
                       control);
        dequeueTimerEntry(entry, "native timer expiry");
        freeTimerEntry(entry);
    }
    return guestTaskReadied;
}

}  // namespace sim36::processors::controlstorage
