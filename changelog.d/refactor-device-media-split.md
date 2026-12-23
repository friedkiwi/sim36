### Changes
- The diskette and tape drives, the fixed-disk volume and the station host backends now sit in a machine-owned media layer (`devices::MediaSet`) that the native control storage processor's devices borrow from, so a later device layer can drive the same media without the SVC-level request code. Nothing the guest or the operator sees changes.

### Testing
- `tests/MediaSetTests.cpp` checks that the native devices see the machine's drives, that a medium change made at the drive reaches the diskette's ready latch, and that the drives outlive the devices over them.
