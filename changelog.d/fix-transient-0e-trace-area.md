### Fixes

- Control-storage transient 0E now answers SSP's trace requests the way the Advanced/36 does. It reads the `#SYSTRAC` trace control sector named by low storage `0A0F`. When that sector is missing it answers 01, and SSP then writes a fresh one and asks again. Otherwise the A6 request returns the stored trace settings, and the 66 (Release 1: 46) request installs them: the function trace ID table at `0250`, the main storage trace table, and the per-SVC trace flags. The trace status goes back to the sector. Before, A6 always answered "no trace" and 66 only cleared a few flag bits.
- SVC 1A (Log Trace Information) now writes a 32-byte entry into the main storage trace table when its function ID is enabled. It no longer stops the machine. SSP's default trace settings enable function 10, which `#SVAT` logs at every job start.

### Changes

- Snapshots now carry the native trace state. The checkpoint version is 27, so older snapshots no longer load.
