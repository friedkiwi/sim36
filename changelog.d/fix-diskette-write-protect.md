### Fixes
- A diskette attached read-only no longer stops the machine when SSP writes to it. The drive now
  presents it as a write-protected diskette. Reads work, and each write completes with the drive's
  write-protect status (45), so SSP shows its own message (SYS-1468 for SAVE, SYS-2042
  for DELETE, SYS-2081 for INIT) with its retry, end-job-step and cancel options.

### Changes
- `set diskette0 readonly|writable` now applies to the next diskette inserted while the machine runs.
  `diskette` shows "read-only: the guest sees a write-protected diskette" and counts the writes the
  drive refused.
