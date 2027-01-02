// Action control element allocation and queueing.
//
// Every delayed SVC - the contiguous range R 0x40 to 0x52, which is every
// device path plus the transient scheduler, task work area access and the
// loader - becomes an ACE queued to a system queue header.  So this is how
// all System/36 I/O is represented, not a corner of the design.
//
// The queues are singly-linked lists of 24-bit guest addresses.  Header n
// lives at guest 0xB03 + 4n; the chain link is ACE+2, which is why a freshly
// built element has it zeroed.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <vector>

#include "Machine/MachineState.h"
#include "Monitor/Tracer.h"
#include "Processors/ControlStorage/GuestHeap.h"

namespace sim36::processors::controlstorage {

class ActionControlElementQueue {
public:
    // Queue header n is at this address plus 4n.
    static constexpr int kQueueHeaderBase = 0xB03;
    static constexpr int kQueueHeaderStride = 4;
    // Attribute bits of a checkpointed ECM provenance record.
    static constexpr int kRecordMultipleWait = 1;
    static constexpr int kRecordIssueCopy = 2;

    // Checkpoint state: the private-arena fields Next/Free are vestigial (the
    // heap owns placement and reuse) and are kept so an older snapshot still
    // loads.
    struct CheckpointState {
        int next = 0;
        std::vector<int> free;
        std::vector<int> allocated;
        // Triples of ACE, resolved real ECM address, and attribute bits:
        // 1 = the ECM's multiple-wait attribute at submission, 2 = the mask
        // is a device request's issue-time copy (see rememberEcm).  The ACE
        // itself keeps the architected (possibly translated) XR1 field.
        std::vector<int> realEcmRecords;
    };

    // ACEs are allocated out of THE SYSTEM QUEUE SPACE: an ACE is an ordinary
    // 32-byte system queue space assignment whose guest address is handed to
    // the caller.  (A private arena would overlap the pool: a guest task that
    // dequeues a completion element and frees it with SVC 07 - the architected
    // thing to do with an area that came out of the system queue space -
    // would then put arena storage on the pool's free lists.)
    ActionControlElementQueue(machine::MachineState& m, GuestHeap& heap, monitor::Tracer& trace)
        : m_(m), heap_(heap), trace_(trace) {}

    CheckpointState captureCheckpoint() const;
    // False (with `why` set) when the checkpoint is invalid.
    bool restoreCheckpoint(const CheckpointState& s, std::string& why);

    // A new control-processor IPL rebuilds the system queue space, so every
    // element this allocator was holding is gone with it.
    void reset()
    {
        allocated_.clear();
        realEcmByAce_.clear();
        ecmMultipleWaitByAce_.clear();
        ecmIssueCopyByAce_.clear();
    }

    static int headerAddress(int headerNumber) { return kQueueHeaderBase + headerNumber * kQueueHeaderStride; }

    // Allocate a 32-byte element in guest storage, ZERO-FILLED before it is
    // handed back.  The pool reuses freed areas, so an uncleared reused
    // element would carry the previous element's fields - including its saved
    // XR2 at ace+16, which a partial producer that does not rewrite it would
    // then hand to a woken waiter.  Zero is the value a real producer leaves
    // there.  Returns 0 when the pool cannot supply one.
    int allocate();

    // Take charge of an element built inside a larger allocation: the return
    // element of a new task.  release() then frees its 32 bytes of it.
    void adopt(int ace);

    void release(int ace);
    // Free an element taken off a complete event queue, whoever built it:
    // SSP assigns elements of its own with SVC 06 and queues them there with
    // SVC 0E.
    void discard(int element);
    // True when this allocator handed the element out and still holds it.
    bool owns(int ace) const { return allocated_.count(ace) != 0; }

    // SVC 4C: build an element from the current task and queue it.  Q bit 2
    // asks for the address back - stored into the event control mask XR1
    // points at, and returned in XR2.  Returns 0 when no element could be
    // allocated.
    int buildAndQueue(int rb, int tb, uint8_t qByte, uint8_t headerNumber);

    // Resolve an ACE's ECM while its issuing ATR context is selected and
    // retain the real address for every later host operation.  A zero ECM is
    // valid and means that the action deliberately has no mask.
    //
    // A delayed device call (R 40..4B, not 4C) given a translated IOB does
    // not keep the IOB as its mask: the SVC handler assigns a system-storage
    // copy of the IOB's head from system queue space, memcpys it and points
    // ace+13 at the copy.  Every later mask read is a real read of that copy
    // (by the ACE post and by the event-wait check), so
    // the multiple-wait attribute the wait sees is the one the IOB had at
    // issue.  `deviceRequest` records that; SVC 4C keeps the raw field.
    bool rememberEcm(int ace, int ecmField, bool deviceRequest = false);
    // A device request's mask names its element (+2) and is not complete (+6)
    // from before the device has it.  SSP finds the element there to give a
    // pending request to another task, as when DisplayWrite/36's Help ends.
    // A wait for the request must not see the last one's completion.
    // Not for a translated IOB: the machine does this in its own copy.
    void linkEcm(int ace);
    bool ecmAddress(int ace, int& realEcm) const;
    bool ecmMultipleWaitEligible(int ace) const;
    // True when the element's mask is a device request's issue-time copy,
    // which no later ATR file can reinterpret.
    bool ecmIsIssueCopy(int ace) const;

    // The two-arm FIFO insert.  A stored link is the successor's OWN address,
    // not its address plus the link offset: the queue scan, the queue search
    // and the IPL's own writes of the task block's plain address into headers
    // 37 and 39 all read links that way.
    void enqueue(uint8_t headerNumber, int ace);

    std::vector<int> elements(uint8_t headerNumber);

    // Complete a request: post through the event control mask the ACE names,
    // then unlink.  The mask's 7th byte becomes hex 4n.
    bool post(int ace, int completionCode);

    void dump(int ace);

private:
    machine::MachineState& m_;
    GuestHeap& heap_;
    monitor::Tracer& trace_;
    // Live elements, and the pool allocation each one came from.  The id is
    // what lets release() tell an element the guest has already freed from
    // one the pool has since re-assigned.
    std::map<int, long long> allocated_;
    std::map<int, int> realEcmByAce_;
    std::map<int, bool> ecmMultipleWaitByAce_;
    std::map<int, bool> ecmIssueCopyByAce_;
};

}  // namespace sim36::processors::controlstorage
