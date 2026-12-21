    // ---- Register ownership (As36LiveOwner.cpp) ---------------------------------
    //
    // The MSP has one register set and every task's save area is its request
    // block.  Exactly one of three things is true at any moment, and every
    // transition says which:
    //   Idle         nothing is live: the dispatcher's no-task park, the MSP is
    //                stopped and its registers belong to no task;
    //   Running(rb)  rb's task owns the live registers, which are newer than
    //                rb's save area;
    //   Saved(rb)    rb is current but its registers are spilled to rb: the
    //                control processor is working on its behalf (a supervisor
    //                call between its entry spill and closing reload, an
    //                assist, a level-5 entry, a host dispatch boundary).
    // saveRegisters and restoreRegisters are private to this file: the gate
    // test/register-ownership.sh fails on a call anywhere else.  A save into
    // anything but the running owner's block, or a load over a running owner,
    // is a control processor machine check.
public:
    enum class LiveOwnerState : uint8_t { Idle = 0, Running = 1, Saved = 2 };
    struct LiveOwner {
        LiveOwnerState state = LiveOwnerState::Running;
        int requestBlock = 0;
    };
    LiveOwner liveOwner() const { return liveOwner_; }
    static const char* liveOwnerName(LiveOwnerState s);
    std::string describeLiveOwner() const;
    // The MSP is parked at the dispatcher's no-task exit: derived from the owner.
    bool idleEventWait() const { return liveOwner_.state == LiveOwnerState::Idle && !ownerCheckStopped_; }
    // A post outside a supervisor call readied a task and asked for the
    // dispatcher; the host driver honours it at its next boundary.
    bool hostDispatchPending() const { return hostDispatchPending_; }
    // The host boundaries.  prepareResumeFromIdle is the idle park's: it
    // dispatches whatever host work readied and loads its registers, and
    // answers false when nothing can run.  dispatchAtHostBoundary is the
    // preemption point's, and the monitor's before it resumes the guest: a
    // pending dispatch switches context (spilling the running task first);
    // at the park it behaves as prepareResumeFromIdle.
    bool prepareResumeFromIdle(const std::string& call);
    bool dispatchAtHostBoundary(const std::string& call);
    // A supervisor call the monitor issues on the current task's behalf
    // (`wswrite`, `wsread`, the media commands), with its arguments in the
    // live MSP registers.  Over a running owner it is an ordinary call.  At
    // the idle park no task's registers are live: the arguments travel
    // through the parked task's request block for the length of the call
    // and its save area is put back afterwards, so the call leaves the
    // parked task as it found it.  The results are loaded into the MSP in
    // both cases.
    bool monitorSupervisorCall(SvcRequest& req);

private:
    LiveOwner liveOwner_;
    bool hostDispatchPending_ = false;
    // The no-task exit was taken inside the current supervisor context: the
    // owner becomes Idle when that context closes, unless a later dispatch
    // in the same context selects a task.
    bool parkPending_ = false;
    // An ownership or queue machine check stopped the machine outside a
    // supervisor call: not an idle park a later event may resume.
    bool ownerCheckStopped_ = false;
    // monitorSupervisorCall is running a call at the idle park.
    bool monitorCallAtPark_ = false;

    void saveRegisters(int rb);
    void restoreRegisters(int rb);
    // A request block's register save area and stamped call, rb+7..39, as
    // bytes: a copy taken and put back around work that must leave a
    // parked task's image as it was.
    static constexpr int kSaveAreaFirst = 7, kSaveAreaEnd = 40;
    using SaveAreaImage = std::array<uint8_t, kSaveAreaEnd - kSaveAreaFirst>;
    SaveAreaImage saveAreaImage(int rb) const;
    void putSaveAreaImage(int rb, const SaveAreaImage& image);
    // The machine check an ownership violation raises.  False always.
    bool ownershipCheck(const std::string& what, const std::string& site);
    // Spill the running owner's registers and hold them in its block
    // (Running -> Saved).  Idle and Saved are left as they are.
    bool enterSupervisorContext(const std::string& site);
    // Close a supervisor context: load the current block (Saved -> Running),
    // or settle a no-task exit taken inside it (-> Idle).
    bool leaveSupervisorContext(const std::string& site);
    // A supervisor context that failed before it changed anything: the live
    // registers were never given up, so they are the owner's again.
    void abandonSupervisorContext(const std::string& site);
    // Copy the running owner's registers into its block without giving them
    // up (an interpreter escape that publishes its image).
    bool publishRegisters(const std::string& site);
    // The one task switch: make tb / rb current.  A running outgoing task is
    // spilled first; the incoming block is Saved until the boundary that
    // called the dispatcher loads it.
    bool switchContext(int tb, int rb, const std::string& why);
    // Same-task context change inside a supervisor context: make tb / rb
    // current and bring rb's register image into the MSP so the native code
    // that follows (a transfer inheriting index and work registers) reads it.
    // Never over a running owner.
    bool enterSavedContext(int tb, int rb, const std::string& why);
    // Repoint the current request block inside a supervisor context, with no
    // register image to move (a transfer's new frame, a return, an attach).
    void repointSavedContext(int tb, int rb, const std::string& why);
    // The dispatcher's no-task exit: stop the MSP and park when the context closes.
    void parkAtNoTaskExit(const std::string& reason);
    // Take the owner the IPL or a checkpoint establishes.
    void setLiveOwner(LiveOwnerState state, int rb);
    friend struct LiveOwnerTestAccess;
