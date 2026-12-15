### Fixes

- A snapshot of a machine whose fixed disk is attached `overlay` now carries the guest's disk writes: the saved image is the file with the overlay's sectors laid over it, and the disk is restored as an overlay of that image. Before, the guest's writes since attach were lost.
- A snapshot taken while the guest waits at its idle event wait now resumes after it is loaded: the idle-wait latch is saved, and `start` on a machine stopped there re-enters the idle park instead of running stale registers. The same applies to `stop` followed by `start` on a running machine.
- The transient program block in use and the native (CPTC) timers are now saved in a snapshot. A restored timer keeps its remaining interval, so a cancel after a restore no longer reports 00:00:00.
- A snapshot load that fails no longer destroys the running machine: the checkpoint is restored into a trial machine first, and the current machine is released only when that succeeds.
- `snapshot save` is refused while the machine is running.
- `wait idle` no longer reads the guest thread's instruction counter without synchronisation.
- Building the panic dump's runtime record no longer leaves a temporary file behind when the record cannot be written.
- A snapshot now keeps the terminal multiplex setting, so loading one made with `set terminal multiplex off` no longer opens the multiplexer port.

### Changes

- The guest has one clock. Machine time is the host's monotonic time since the machine started, carried across a snapshot. The guest's time of day is machine time plus a guest epoch that starts at the host's local time. SVC 2E, transient 37 operation 05 and transient 0A operation 40 read it, and native timers count in machine time. The SVC 2E, transient 37 and transient 0A traces now name the guest clock instead of the host's local clock.
- Transient 37 operation 04, which the guest issues when the operator confirms a new date and time (for example on the attended IPL panel), now sets the guest's date and time. It moves only the guest epoch, so armed timers keep their remaining time. A two-digit year below 40 is read as 20yy.
- Snapshot files are now version 24, and earlier versions are refused. The error names the version this build reads and says that checkpoints do not migrate.
- Scheduler.h no longer claims that runs are deterministic. No device posts to that queue, and guest time follows the host's monotonic clock.
