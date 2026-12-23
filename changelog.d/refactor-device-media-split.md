### Changes
- The diskette and tape drives now sit in a machine-owned media layer (`devices::MediaSet`), which also refers to the fixed-disk volume and the station host backends. The native control storage processor's devices borrow from it, so a later device layer can drive the same media without the SVC-level request code. Nothing the guest or the operator sees changes.

### Testing
- `tests/MediaSetTests.cpp` checks three things: the native devices see the machine's drives; a medium change made at the drive reaches the diskette's ready latch; and the drives outlive the devices over them.
