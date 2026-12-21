// Milestone 5, task creation family: declarations pasted into the private
// section of As36ControlStorageProcessor.  Task creation (the asynchronous
// transfer's task builder), SVC 31/32 and the control-block factory, SVC 12
// and 13, the task work area allocator (SVC 33/34/35), SVC 36, SVC 26 and
// the control storage transient bodies.

    // ---- the geometry of one task-creation allocation -------------------------
    // A task block is 160 bytes: ten 16-byte units added to the request
    // block's length, and the cursor over the same allocation steps by 160
    // before anything else is built in it.  One allocation holds, in order:
    //   [ task block 160 ][ ACE 32, iff Q bit 7 ][ SM block 64, iff SMF ][ request block ]
    static constexpr int kTaskBlockBytes = 160;
    static constexpr int kTaskBlockUnits = kTaskBlockBytes / GuestHeap::kGranularity;
    // Q bit 7, "return control to the requesting program", adds two units
    // and an action control element is built in them.
    static constexpr int kReturnAceUnits = ActionControlElement::kSize / GuestHeap::kGranularity;
    // tb+29..31: the chain a created task is linked on; the head is
    // tb+29..31 of the task block at guest 0x0F00, so head and link are the
    // same field of two different task blocks.
    static constexpr int kTbChildChainLast = 31;
    // tb+13 = 250, the same byte a long wait sets, so a task starts life
    // marked the way a long waiter is.
    static constexpr int kTbLongWaitMark = 13;
    // tb+4 | tb+5 as one halfword: the new task is WAITING (0x80) on
    // program-not-ready (TB_STAT2 bit 0x40, kWaitProgramNotReady in the
    // dispatch family), which is why it does not run before its module is in
    // storage; the loader's readiness post clears it.
    static constexpr uint16_t kNewTaskState = (0x80 << 8) | 0x40;
    // tb+32 = 0x60: TB_STAT bits 0x40 and 0x20 are not identified; the
    // constant is transcribed rather than interpreted.
    static constexpr uint8_t kNewTaskStatus = 0x60;
    // A synthetic Q-byte meaning "this attach came from inside the
    // supervisor": do not report the identifier back in WR5, and give the
    // task priority floor 0xF0.
    static constexpr uint8_t kInternalAttachQByte = 0xFE;
    static constexpr uint8_t kInternalAttachPriority = 0xF0;
    // The task priority queue insert: priority, system request, sort key at
    // displacement 7.
    static constexpr uint8_t kTaskPriorityFlags = 0xC7;
    // rb+47, written zero by the request block builder.
    static constexpr int kRequestBlockTransientMark = 47;

    // The task identifier counter: host state on the machine, host state
    // here.  Identifiers allocated this way are always even.
    int taskIdCounter_ = 0;
    // The request block that was current when a task was created; written
    // and never read back, kept because the store is real.
    int requestBlockBeforeAttach_ = 0;
    // The system measurement facility's state bit, native controller state
    // kept outside guest low storage; task creation reads it to decide the
    // shape of every subsequently created task.
    bool systemMeasurementEnabled_ = false;

public:
    // Transient 3E's 80-byte guest copy of a display's TFRM36 transfer
    // plist: +0 the auto-sign-on byte, +1 the ideographic flag, +8 the S/36
    // user, +16 menu, +24 library, +32 procedure, +40 the OS/400 user, all
    // EBCDIC blank-filled, then thirty binary zeros.  `user` is the name the
    // station's session announced; blanks are dropped and it is upper-cased.
    static std::vector<uint8_t> tfrm36GuestPayload(const std::string& user, bool autoSignOn);

    bool systemMeasurementEnabled() const { return systemMeasurementEnabled_; }
    // Apply the state-changing half of native action 0x1A (the system
    // measurement facility's size/stop actions).
    bool applySystemMeasurementAction(uint8_t action, const std::string& call);

private:
    int attachNewTask(int pb, int callerTb, int callerRb, uint8_t q, const std::string& call, int& rb);
    int allocateTaskId(const std::string& call);
    int systemMeasurementBlockUnits(const std::string& call);
    void buildRequestBlock(int rb, int units, int pb, int tb, int callerRb);

    // ---- SVC 31, 32 and the control-block factory -----------------------------
    bool attachTask(SvcRequest& req);
    bool attachTaskFailed(SvcRequest& req, int failure, bool waitRequested);
    bool detachTask(SvcRequest& req);
    int buildControlBlock(uint8_t type, uint8_t flags, int arg3, int arg4, int taskBlock, int entry,
                          const std::string& call, int& failureCode);

    // ---- SVC 12 and 13 ----------------------------------------------------------
    // pb+8 bits the region grower requires before it will expand a region.
    static constexpr uint8_t kGrowableFlags = 0x50;
    bool getPage(SvcRequest& req);
    bool maintainUserAreaPages(SvcRequest& req);
    static const char* userAreaFunction(uint8_t f);

    // ---- the task work area allocator: SVC 33, 34, 35 ---------------------------
    int allocateTaskWorkArea(int sectors, std::string& why);
    bool takeTaskWorkArea(int sectors, int& relative, std::string& why);
    bool freeTaskWorkArea(int relative, int sectors, std::string& why);
    bool returnTaskWorkArea(int relative, int sectors, std::string& why);
    bool taskWorkAreaHeapHasSpace();
    // nutwl / nudtwl: a swap area from the task work area heap, or from the
    // stand-in extent before SSP has given the heap any free space.
    int allocateSwapArea(int sectors, std::string& why);
    void freeSwapArea(int relative, int sectors, const std::string& call);
    void unchainTaskWorkAreaElement(int header, int element);
    bool taskWorkAreaAllocate(SvcRequest& req);
    bool taskWorkAreaFree(SvcRequest& req);
    bool workSpaceMaintenance(SvcRequest& req);

    // ---- SVC 36 -----------------------------------------------------------------
    // Q-byte bit 2: on = receive error, off = transmit error.
    static constexpr uint8_t kSmfcReceiveError = 0x20;
    bool smfc(SvcRequest& req);

    // ---- SVC 26, Prepare Print Buffer ----------------------------------------------
    // The printer IOB fields, as the handler and its helpers place them.
    static constexpr int kIobpFlags = 7;
    static constexpr uint8_t kIobpFlagSpooled = 0x02;
    static constexpr int kIobpBuffer = 13;
    static constexpr int kIobpLength = 16;
    static constexpr int kIobpUnitBlock = 21;
    static constexpr int kIobpFormsLength = 24;
    static constexpr int kIobpCurrentLine = 25;
    static constexpr int kIobpControl = 26;
    static constexpr uint8_t kIobpCtlPrint = 0x40;
    static constexpr uint8_t kIobpCtl2ByteBeginScan = 0x10;
    static constexpr uint8_t kIobpCtl2ByteMode = 0x08;
    static constexpr uint8_t kIobpCtlScanOutputs = 0x16;
    static constexpr int kIobpSkipBefore = 27;
    static constexpr int kIobpSpaceBefore = 28;
    static constexpr int kIobpSkipAfter = 29;
    static constexpr int kIobpSpaceAfter = 30;
    static constexpr int kIobpFormFeedsBefore = 31;
    static constexpr int kIobpFormFeedsAfter = 32;
    static constexpr int kPubFormsLength = 69;
    static constexpr int kPubCurrentLine = 70;
    // The SCS control codes.
    static constexpr uint8_t kScsFormFeed = 0x0C;
    static constexpr uint8_t kScsCarriageReturn = 0x0D;
    static constexpr uint8_t kScsPresentationPosition = 0x34;
    static constexpr uint8_t kScsPositionVertical = 0xC4;
    static constexpr uint8_t kScsPositionHorizontal = 0xC8;
    static constexpr uint8_t kScsShiftOut = 0x0E;
    static constexpr uint8_t kScsShiftIn = 0x0F;
    static constexpr uint8_t kScsBlank = 0x40;
    static constexpr uint8_t kScsGraphicError = 0xFF;
    static constexpr int kBlankRunThreshold = 3;
    // The first six bytes of the print buffer are the room the leading
    // control codes are inserted into (SA21-9436 3-114's worked example).
    static constexpr int kPrintBufferDataOffset = 6;
    // The SSP Ideographic feature indicator: guest 0x808 bit 0x80.
    static constexpr int kScaDsspf = 0x0808;
    static constexpr uint8_t kScaMkkkf = 0x80;

    // The work area the print-buffer scan and its helpers share.
    struct PrintWork {
        machine::MachineState& m;
        int buffer;
        int read, write;
        int forms, line, blankRun = 0, formFeeds = 0;
        uint8_t lastCode = 0;

        PrintWork(machine::MachineState& state, int bufferAt, int formsLength, int currentLine)
            : m(state), buffer(bufferAt), read(bufferAt), write(bufferAt), forms(formsLength), line(currentLine) {}

        void emit(uint8_t b) { m.writeByte(write++, b); }
        void emitCarriageReturn()
        {
            lastCode = kScsCarriageReturn;
            emit(kScsCarriageReturn);
        }
        void insertSkip()
        {
            lastCode = kScsPresentationPosition;
            emit(kScsPresentationPosition);
            emit(kScsPositionVertical);
            emit(static_cast<uint8_t>(line));
        }
        // A run of more than three blanks has already been COPIED to the
        // output by the loop, so the flush rewinds over them before writing
        // the three-byte position code.
        void flushBlankRun()
        {
            if (blankRun > kBlankRunThreshold) {
                write -= blankRun;
                emit(kScsPresentationPosition);
                emit(kScsPositionHorizontal);
                emit(static_cast<uint8_t>(blankRun));
            }
            blankRun = 0;
        }
        void skipSpace(int skip, int space);
    };
    bool preparePrintBuffer(SvcRequest& req);
    bool scanData(int iob, PrintWork& work, int length, bool ideographic, bool spooled, uint8_t& control);
    bool refuseDirectIdeographic(int iob, bool spooled);

    // ---- the control storage transient bodies ------------------------------------
    bool transientTransferM36(uint8_t function, uint8_t subFunction, int xr1, int requestBlock);
    std::vector<uint8_t> buildTfrm36GuestPayload(int unit, bool autoSignOn);
    bool transientIplControl(int requestBlock);
    bool transientStorageCleanup(int xr1, int xr2, int requestBlock);
    bool transientTimer(uint8_t inline2, int xr2, int taskBlock, int requestBlock);
    bool transientTraceStatus(int xr2);
    bool transientDeviceInquiry(uint8_t inline2, uint8_t inline3, int requestBlock);
    bool transientTimeOfDay(int xr1);
    bool transientLoadControl(int xr2);
    bool loadControlChain(int block, uint8_t control);
    bool readControlStorage(int block, uint8_t control);
    void resolveArea(int entry, uint8_t control);
    static bool loadControlArea(int key, int& sector, int& plus8);
    bool transientControlStorageModule(uint8_t id);
    bool resolveThreeByteAddress(int value, int& real);
    void writeZonedTwoDigits(int address, int value);
    void writePackedTwoDigits(int address, int value);

    // Transient 03's block: bit 0x08 the block is a chain of 90-byte
    // entries, bit 0x10 resolve this entry.
    static constexpr uint8_t kLoaderChained = 0x08, kLoaderResolve = 0x10;
    // Bits 0x08 and 0x80 together are a control storage read on a System/36
    // (#MSIPL's task table query, SSP R4 and R5 only).
    static constexpr uint8_t kLoaderReadControlStorage = 0x88;
    static constexpr int kLoaderNotFound = 0xFF0000;
    static constexpr int kLoaderChainStride = 90;
    // A bound the machine does not have: the links are guest data.
    static constexpr int kLoaderChainMaxEntries = 256;
    // Bit 0x800000 of a three-byte guest address: the low sixteen bits are
    // task-translated.
    static constexpr int kThreeByteTranslated = 0x800000;
    // The keyboard translate table family, FB10..FBEF, keyed by guest 0x097F.
    static constexpr int kKeyboardTableFirst = 0xFB10, kKeyboardTableLast = 0xFB10 + 223;
    static constexpr int kKeyboardTableSelector = 0x097F;

    // ---- transient 0A, the timer transient (As36Timer.cpp) ---------------------------
    // A guest timer is a 16-byte 'TQ' entry on system queue 54, in due
    // order; a posting one keeps its element on system queue 29.  All of a
    // timer's state is in those guest blocks.
    static constexpr uint8_t kTimerQueue = 54;
    static constexpr uint8_t kTimerAceQueue = 29;
    static constexpr int kTimerEntryBytes = 16;
    static constexpr uint16_t kTimerEntryEyecatcher = 0xE3D8;   // 'TQ'
    static constexpr int kTimerEntryControl = 2, kTimerEntrySubtype = 3, kTimerEntryKey = 4, kTimerEntryOwner = 5;
    static constexpr int kTimerEntryChainLast = 11, kTimerEntryDue = 12;
    static constexpr uint8_t kTimerEntryQueued = 0x80;
    static constexpr uint16_t kTimerEventType = 0x0100;
    bool timerDateOnly(int block, int requestBlock, const machine::GuestClock::Civil& now);
    bool formatTimerValue(uint8_t inline2, int block, const machine::GuestClock::Civil& now);
    void writeTimerDate(int block, const machine::GuestClock::Civil& now);
    void writeTimerRepresentation(int block, uint8_t representation, uint32_t units);
    static bool isTimerRepresentation(uint8_t representation);
    static uint32_t timerUnitsToSeconds(uint32_t units);
    static uint32_t timeOfDayTimerUnits(const machine::GuestClock::Civil& now);
    uint32_t timerCounter() const;
    uint32_t timerEntryDue(int entry) const;
    uint32_t timerEntryRemaining(int entry) const;
    bool timerIntervalUnits(int block, uint32_t& units);
    int timerTargetTask(int block, int taskBlock, int requestBlock);
    int timerEntryOwner(int entry) const;
    int findTimerEntry(uint8_t inline2, int tb, uint8_t key);
    void purgeTimerAces(int entry, const std::string& call);
    void insertTimerEntry(int entry, uint32_t interval);
    uint32_t dequeueTimerEntry(int entry, const std::string& call);
    void freeTimerEntry(int entry);
    void releaseQueueSpaceElement(int ace);
    void releaseTimerEntryAtTaskEnd(int entry, const std::string& call);
    bool timerWait(int taskBlock, int block, uint8_t inline2);
    bool registerNativeTimer(uint8_t inline2, int block, int taskBlock, int requestBlock);
    bool inquireNativeTimer(uint8_t inline2, int block, int taskBlock, int requestBlock);
    int timerQueueHead() const;
    bool setTimeOfDayFromTransient(int block);

public:
    // A read-only view of one queue-54 timer entry.
    struct NativeTimerInfo {
        int entry = 0, ace = 0, taskBlock = 0;
        uint8_t key = 0, control = 0, type = 0;
        uint32_t due = 0, remainingUnits = 0;
        int millisecondsUntilDue = 0;
        std::string expiryDisposition;
    };
    // Milliseconds until the head of queue 54 is due: -1 when the queue is
    // empty, 0 when it is due now.
    int millisecondsUntilNextNativeTimer() const;
    std::vector<NativeTimerInfo> nativeTimerState() const;
    // Run every due timer entry through nutislih's expiry; true when it made
    // an SSP task runnable.
    bool serviceDueNativeTimers(int& expired);

    // Set when the guest has asked for a pseudo IPL, with the source its
    // request named.  The machine is stopped at that point; taking the
    // restart is the operator's move.
    bool pseudoIplRequested() const { return pseudoIplRequested_; }
    const std::string& pseudoIplSource() const { return pseudoIplSource_; }

    // The native system trace that transient 0E (nutr1svc) drives and SVC 1A
    // (nulogsvc) logs into.  Each field is the NuEmul member it models, all
    // zero until a trace request sets them (only the trace routines write
    // them).  The trace control area itself is the #SYSTRAC disk sector
    // whose 1-based address is in low storage 0A0F.
    struct NativeTrace {
        uint8_t status = 0;               // NuEmul+0x422
        uint8_t options = 0;              // NuEmul+0x423: block +02 & F8, low 3 bits kept
        uint8_t flags = 0;                // NuEmul+0x5F0 bits 01/02/04: block +02 bits 08/80/20
        std::array<uint8_t, 96> svcFlags{};   // NuEmul+0x5F8: one byte per SVC, bit 01
        int next = 0;                     // NuEmul+0x3FA: the next table entry (real address)
        int end = 0;                      // NuEmul+0x3FD: the last byte of the table
        int start = 0;                    // NuEmul+0x41F: where the table wraps to
        int tableSectors = 0;         // NuEmul+0x410: block +12, the table size in sectors
        int diskSector = 0;               // NuEmul+0x411: block +37..39
        int diskSpan = 0;                 // NuEmul+0x414
        int diskWritten = 0;              // NuEmul+0x418
    };
    const NativeTrace& nativeTrace() const { return nativeTrace_; }
    // The checkpoint record of NativeTrace, as integers.
    std::vector<int> captureNativeTrace() const;
    bool restoreNativeTrace(const std::vector<int>& v, std::string& failure);

private:
    NativeTrace nativeTrace_;
    bool traceAreaSector(int& sector);
    bool pseudoIplRequested_ = false;
    std::string pseudoIplSource_;
