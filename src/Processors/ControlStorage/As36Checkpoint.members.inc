    // ---- native state with no guest-storage representation -------------------
    //
    // Ordinary loader, heap and translation-file residency is rebuilt from
    // the guest image; these are the controller and dispatcher latches that
    // cannot be.  The struct is the checkpoint file's record, field for
    // field, so its shape does not change without the file version.
public:
    struct CheckpointState {
        std::vector<int> pendingDeviceAcePairs;
        std::vector<int> pendingAsyncChildren;
        std::vector<int> nativeTransferContinuations;
        bool redispatch = false;
        int phase2SvatJobTask = 0;
        bool phase2SvatDispatched = false;
        int taskIdCounter = 0, requestBlockBeforeAttach = 0;
        bool systemMeasurementEnabled = false;
        int transferredTub = 0, pendingTransferredTub = 0;
        bool transferredAutoSignOn = false, pendingTransferAutoSignOn = false;
        bool lastTransferPostedGuestWork = false;
        int wsDeviceStatusPending = 0, wsDeviceStatusDelivered = 0;
        // The SVC 0B action-controller status words and the per-mask
        // coverage counters, 7 ints per mask.
        uint64_t actionStatusLow = 0, actionStatusHigh = 0;
        std::vector<int> actionCoverage;
        // Experiment counters the reference records; SIM/36 carries no
        // experiment, so they are always zero here and keep the file shape.
        int sessionContentPopulated = 0, clssMapGateSet = 0, wddqWriteForced = 0;
        int expAutoMapped = 0, expGrounded = 0;
        std::vector<int> wsPresentPairs;
        // task, logical block displacement, byte count, byte values.  This
        // is the controller-to-workspace handoff waiting for the task's SVC
        // 2F and has no guest-memory representation yet.
        std::vector<int> deferredWsInput;
        std::vector<int> directAreaWords;
        std::vector<int> taskWorkAreaFree;
        std::vector<int> workSpaces;
        std::vector<int> heap;
        std::vector<int> ptt;
        int moduleStorageNext = 0;
        int currentTransientProgramBlock = 0;
        // Per displaced block: pb, sector, sectors, byte count, bytes.
        std::vector<int> displacedTransientImages;
        std::vector<int> moduleStoragePairs, workSpaceStoragePairs, workSpaceStoragePages;
        std::vector<int> moduleStorageSizePairs;
        std::vector<int> moduleStorageFree;
        std::vector<int> loadedMemberData;
        std::vector<std::string> loadedMemberNames;
        ActionControlElementQueue::CheckpointState aces;
        // Who owns the MSP's registers (LiveOwnerState: 0 idle, 1 running,
        // 2 saved) and the owner's request block.  Idle is nudspchA's
        // no-task park: a restored machine resumes through it, not from
        // registers that belong to no task.  A dispatch a host post asked
        // for and the driver has not yet honoured is carried with it.
        int liveOwnerState = 1;
        int liveOwnerRequestBlock = 0;
        bool hostDispatchPending = false;
        // Native (transient 0A) timer registrations; the timestamps are
        // machine time, which the checkpoint also carries, so a restored
        // timer keeps its remaining interval.
        struct NativeTimer {
            int taskBlock = 0, requestBlock = 0, trb = 0;
            uint8_t key = 0, control = 0;
            uint32_t interval = 0;
            long long registeredTimestamp = 0, dueTimestamp = 0, expirationCount = 0;
        };
        std::vector<NativeTimer> nativeTimers;
        // The native system trace (transient 0E / SVC 1A), captureNativeTrace order.
        std::vector<int> nativeTrace;
    };

    // Capture the native state.  False with a reason when a checkpoint is
    // not possible here (inside the native dispatcher).
    bool captureCheckpoint(CheckpointState& out, std::string& failure);
    // Restore it.  False with a reason on a malformed record; the state is
    // then partially restored, as the reference's exception left it.
    bool restoreCheckpoint(const CheckpointState& s, std::string& failure);
    // Restore the volatile memory of a native checkpoint.  An early IPL
    // checkpoint can predate the guest's own task structures, so the native
    // execution owner is carried explicitly and no guest structure is
    // invented.
    bool restoreCheckpointMemory(const std::vector<uint8_t>& main, int currentTask, int currentRequest,
                                 std::string& failure);

private:
    std::vector<int> captureActionCoverage() const;
    void restoreActionCoverage(const std::vector<int>& v);
    static std::vector<int> capturePairs(const std::map<int, int>& from);
    static bool restorePairs(std::map<int, int>& into, const std::vector<int>& pairs, const std::string& what,
                             std::string& failure);
    static std::vector<int> capturePageMaps(const std::map<int, std::vector<int>>& from);
    static bool restorePageMaps(std::map<int, std::vector<int>>& into, const std::vector<int>& data,
                                const std::string& what, std::string& failure);
    static std::vector<int> captureRanges(const std::vector<std::pair<int, int>>& from);
