#include "Processors/ControlStorage/ActionControlElementQueue.h"

#include <fmt/format.h>

#include "Host/OperatorIo.h"
#include "Processors/ControlStorage/ActionControlElement.h"

namespace sim36::processors::controlstorage {

ActionControlElementQueue::CheckpointState ActionControlElementQueue::captureCheckpoint() const
{
    CheckpointState s;
    for (const auto& kv : allocated_) s.allocated.push_back(kv.first);   // std::map iterates sorted
    for (const auto& kv : realEcmByAce_) {
        s.realEcmRecords.push_back(kv.first);
        s.realEcmRecords.push_back(kv.second);
        int attributes = 0;
        if (ecmMultipleWaitEligible(kv.first)) attributes |= kRecordMultipleWait;
        if (ecmIsIssueCopy(kv.first)) attributes |= kRecordIssueCopy;
        s.realEcmRecords.push_back(attributes);
    }
    return s;
}

bool ActionControlElementQueue::restoreCheckpoint(const CheckpointState& s, std::string& why)
{
    allocated_.clear();
    realEcmByAce_.clear();
    ecmMultipleWaitByAce_.clear();
    ecmIssueCopyByAce_.clear();
    for (int a : s.allocated) {
        if (allocated_.count(a) != 0) {
            why = "duplicate allocated ACE in checkpoint";
            return false;
        }
        // The heap is restored from its own checkpoint, so the pool knows
        // which allocation each live element belongs to.
        allocated_[a] = heap_.liveAllocationAt(a, ActionControlElement::kSize);
    }
    if (s.realEcmRecords.size() % 3 != 0) {
        why = "truncated ACE/ECM provenance vector in checkpoint";
        return false;
    }
    for (std::size_t i = 0; i < s.realEcmRecords.size(); i += 3) {
        int ace = s.realEcmRecords[i];
        int ecm = s.realEcmRecords[i + 1];
        int attributes = s.realEcmRecords[i + 2];
        if (allocated_.count(ace) == 0) {
            why = "ECM provenance names an unallocated ACE";
            return false;
        }
        if (ecm < 0 || (ecm != 0 && ecm > m_.backingBytes() - Ecm::kSize)) {
            why = "ECM provenance names unaddressable storage";
            return false;
        }
        if (!realEcmByAce_.emplace(ace, ecm).second) {
            why = "duplicate ACE in ECM provenance";
            return false;
        }
        if ((attributes & ~(kRecordMultipleWait | kRecordIssueCopy)) != 0) {
            why = "invalid attribute bits in ECM provenance";
            return false;
        }
        ecmMultipleWaitByAce_[ace] = (attributes & kRecordMultipleWait) != 0;
        ecmIssueCopyByAce_[ace] = (attributes & kRecordIssueCopy) != 0;
    }
    why.clear();
    return true;
}

int ActionControlElementQueue::allocate()
{
    // 32 bytes out of the system queue space.  The native pool's allocation
    // does not return null, but this pool is smaller than the native one and
    // can refuse; report it rather than hand back an address the pool does
    // not own.
    int a = heap_.allocate(ActionControlElement::kSize, "ACE");
    if (a == 0) {
        trace_.ace("ACE build: the system queue space cannot assign 32 bytes for an ACE");
        return 0;
    }
    for (int i = 0; i < ActionControlElement::kSize; i++) m_.writeByte(a + i, 0);
    long long allocation = heap_.liveAllocationAt(a, ActionControlElement::kSize);
    auto it = allocated_.find(a);
    if (it != allocated_.end()) {
        // The pool cannot assign an area that is already assigned, so this
        // address is here twice only because the GUEST freed the earlier
        // element with SVC 07 and this allocator was still holding it.  The
        // record is stale, not a collision: hand it over to the new
        // allocation.  (An equal id would mean the pool assigned live
        // storage, which is the corruption case.)
        long long previous = it->second;
        if (previous == allocation) {
            trace_.ace("ACE allocator refused live element {:04X}; pool ownership is corrupt", a);
            return 0;
        }
        trace_.ace("ACE {:04X} was freed out of the system queue space by the guest "
                   "(allocation #{}); ACE build re-assigns it as #{}",
                   a, previous, allocation);
    }
    allocated_[a] = allocation;
    realEcmByAce_.erase(a);
    ecmMultipleWaitByAce_.erase(a);
    ecmIssueCopyByAce_.erase(a);
    return a;
}

void ActionControlElementQueue::adopt(int ace)
{
    allocated_[ace] = heap_.liveAllocationAt(ace, ActionControlElement::kSize);
}

void ActionControlElementQueue::release(int ace)
{
    if (ace == 0) return;
    // A queued/completing ACE remains allocated until its one consumer
    // releases it.  Several synchronous controller paths can nest, so
    // admitting duplicate or foreign releases would let a live complete-queue
    // element be allocated and overwritten.  The real pool cannot do that;
    // enforce the same ownership invariant here.
    auto it = allocated_.find(ace);
    if (it == allocated_.end()) {
        trace_.ace("ACE release ignored for {:04X}: not owned or already released", ace);
        return;
    }
    long long allocation = it->second;
    allocated_.erase(it);
    // Not posted: the mask must not name an element that is gone.
    if (const auto ecm = realEcmByAce_.find(ace);
        ecm != realEcmByAce_.end() && ecm->second != 0 && m_.readAddr24(ecm->second + Ecm::kOffAceAddress) == ace)
        m_.writeAddr24(ecm->second + Ecm::kOffAceAddress, 0);
    realEcmByAce_.erase(ace);
    ecmMultipleWaitByAce_.erase(ace);
    ecmIssueCopyByAce_.erase(ace);

    // An element handed to the guest on a complete-event queue is the guest's
    // to free, and SSP does exactly that: a sign-on job dequeues the
    // work-station completion element and issues SVC 07 free of 32 bytes
    // against it.  When that has happened the pool no longer holds our
    // allocation, and freeing again would either be a double free or, worse,
    // hand back an area the pool has since re-assigned.  The allocation id,
    // not the address, is what tells the two apart.
    if (heap_.liveAllocationAt(ace, ActionControlElement::kSize) != allocation) {
        trace_.ace("ACE {:04X}: allocation #{} already freed from the system queue space; not freed again",
                   ace, allocation);
        return;
    }
    heap_.free(ace, ActionControlElement::kSize, "ACE");
}

void ActionControlElementQueue::discard(int element)
{
    if (owns(element))
        release(element);
    else if (heap_.liveAllocationAt(element, ActionControlElement::kSize) != 0)
        heap_.free(element, ActionControlElement::kSize, "element built by the guest");
}

int ActionControlElementQueue::buildAndQueue(int rb, int tb, uint8_t qByte, uint8_t headerNumber)
{
    int ace = allocate();
    if (ace == 0) return 0;

    ActionControlElement::build(m_, ace, rb, tb, qByte);
    int ecmField = RequestBlock::readXr1Field(m_, rb);
    if (!rememberEcm(ace, ecmField)) {
        trace_.ace("ACE build: cannot resolve ECM {:06X} for ACE {:04X}", ecmField, ace);
        release(ace);
        return 0;
    }
    trace_.ace("built {:04X} from rb={:04X} tb={:04X} q={:02X} xr1={:06X} xr2={:06X}",
               ace, rb, tb, qByte, RequestBlock::readXr1Field(m_, rb), RequestBlock::readXr2Field(m_, rb));

    // Q bit 3: put a different task block address in the ACE, from XR2.
    ActionControlElement::applyTaskAssociation(m_, ace, qByte);

    // Q bit 5: the event type the waiter will match arrives in WR6 and is
    // stored at +22 (the post-by-ID reads it; the ACE build itself zeroes the
    // halfword).  The
    // spool writer builds its general-post element this way with type 0010.
    if ((qByte & 0x04) != 0) {
        uint16_t type = RequestBlock::readWr(m_, rb, 6);
        m_.writeHalf(ace + ActionControlElement::kOffEventType, type);
        trace_.ace("  event type {:04X} from WR6 stored at +22 (Q bit 5)", type);
    }

    // Q bit 2: hand the address back through the event control mask and XR2.
    if ((qByte & 0x20) != 0) {
        int ecm = 0;
        if (!ecmAddress(ace, ecm) || ecm == 0) {
            trace_.ace("  cannot return address {:06X}: ACE {:04X} has no addressable ECM", ace, ace);
            release(ace);
            return 0;
        }
        m_.writeAddr24(ecm + Ecm::kOffAceAddress, ace);
        RequestBlock::writeXr2(m_, rb, ace);
        trace_.ace("  address {:06X} stored at ecm {:06X}+2 and returned in XR2", ace, ecm);
    }

    enqueue(headerNumber, ace);
    return ace;
}

bool ActionControlElementQueue::rememberEcm(int ace, int ecmField, bool deviceRequest)
{
    if (allocated_.count(ace) == 0) return false;
    int ecm = 0;
    if (ecmField != 0 && !m_.resolveGuest24(ecmField, false, ecm)) return false;
    if (ecm != 0 && (ecm < 0 || ecm > m_.backingBytes() - Ecm::kSize)) return false;
    realEcmByAce_[ace] = ecm;
    ecmMultipleWaitByAce_[ace] = ecm != 0 && (m_.readByte(ecm + Ecm::kOffMultiWait) & 0x80) != 0;
    ecmIssueCopyByAce_[ace] = deviceRequest && (ecmField & 0x800000) != 0;
    return true;
}

void ActionControlElementQueue::linkEcm(int ace)
{
    int ecm = 0;
    if (ecmIsIssueCopy(ace) || !ecmAddress(ace, ecm) || ecm == 0) return;
    m_.writeAddr24(ecm + Ecm::kOffAceAddress, ace);
    m_.writeByte(ecm + Ecm::kOffCompletion, 0);
    trace_.ace("  ace {:04X} linked at ecm {:06X}+2", ace, ecm);
}

bool ActionControlElementQueue::ecmAddress(int ace, int& realEcm) const
{
    auto retained = realEcmByAce_.find(ace);
    if (retained != realEcmByAce_.end()) {
        realEcm = retained->second;
        return true;
    }

    // Synthetic/internal ACE producers predate provenance and use real
    // addresses.  Never reinterpret a translated address through whatever
    // unrelated ATR file happens to be live later.
    int field = m_.readAddr24(ace + ActionControlElement::kOffXr1);
    if ((field & 0x800000) != 0 || field > m_.backingBytes() - Ecm::kSize) return false;
    realEcm = field;
    return true;
}

bool ActionControlElementQueue::ecmMultipleWaitEligible(int ace) const
{
    auto retained = ecmMultipleWaitByAce_.find(ace);
    return retained != ecmMultipleWaitByAce_.end() && retained->second;
}

bool ActionControlElementQueue::ecmIsIssueCopy(int ace) const
{
    auto retained = ecmIssueCopyByAce_.find(ace);
    return retained != ecmIssueCopyByAce_.end() && retained->second;
}

void ActionControlElementQueue::enqueue(uint8_t headerNumber, int ace)
{
    int header = headerAddress(headerNumber) - 2;   // the 3-byte value's first byte
    int head = m_.readAddr24(header);
    m_.writeAddr24(ace + ActionControlElement::kOffChainLink, 0);
    if (head == 0) {
        m_.writeAddr24(header, ace);
        trace_.ace("queued {:04X} to header {:02X} at {:04X} (was empty)", ace, headerNumber, header);
        return;
    }
    // Walk to the tail: FIFO, so a new element goes last.
    int at = head, guard = 0;
    while (guard++ < 4096) {
        int next = m_.readAddr24(at + ActionControlElement::kOffChainLink);
        if (next == 0) break;
        at = next;
    }
    m_.writeAddr24(at + ActionControlElement::kOffChainLink, ace);
    trace_.ace("queued {:04X} to header {:02X} behind {:04X}", ace, headerNumber, at);
}

std::vector<int> ActionControlElementQueue::elements(uint8_t headerNumber)
{
    std::vector<int> list;
    int at = m_.readAddr24(headerAddress(headerNumber) - 2);
    int guard = 0;
    while (at != 0 && guard++ < 4096) {
        list.push_back(at);
        at = m_.readAddr24(at + ActionControlElement::kOffChainLink);
    }
    return list;
}

bool ActionControlElementQueue::post(int ace, int completionCode)
{
    int ecm = 0;
    if (!ecmAddress(ace, ecm)) {
        trace_.ace("posted {:04X} with missing translated-ECM provenance; request rejected", ace);
        return false;
    }
    if (ecm != 0) {
        Ecm::post(m_, ecm, completionCode);
        trace_.ace("posted {:04X} -> ecm {:06X}+6 = {:02X}", ace, ecm, 0x40 | (completionCode & 0x0F));
    } else {
        trace_.ace("posted {:04X} with no event control mask; request ignored", ace);
    }
    return true;
}

void ActionControlElementQueue::dump(int ace)
{
    host::print("ACE {:04X}\n", ace);
    host::print("  +00 eyecatcher   {:04X} {}\n", m_.readHalf(ace),
               m_.readHalf(ace) == ActionControlElement::kEyecatcher ? "(AC)" : "(not AC)");
    host::print("  +02 chain link   {:06X}\n", m_.readAddr24(ace + ActionControlElement::kOffChainLink));
    host::print("  +05 tb byte 7    {:02X}\n", m_.readByte(ace + ActionControlElement::kOffTbByte7));
    host::print("  +06 rb counter   {:04X}\n", m_.readHalf(ace + ActionControlElement::kOffRbCounter));
    host::print("  +08 queue header {:02X}\n", m_.readByte(ace + ActionControlElement::kOffInlineParm1));
    host::print("  +13 XR1 / ecm    {:06X}\n", m_.readAddr24(ace + ActionControlElement::kOffXr1));
    host::print("  +16 XR2          {:06X}\n", m_.readAddr24(ace + ActionControlElement::kOffXr2));
    host::print("  +19 task block   {:06X}\n", m_.readAddr24(ace + ActionControlElement::kOffTaskBlock));
    host::print("  +28 flags        {:02X}\n", m_.readByte(ace + ActionControlElement::kOffFlags));
}

}  // namespace sim36::processors::controlstorage
