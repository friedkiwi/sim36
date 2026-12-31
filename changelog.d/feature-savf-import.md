### Features
- `savf import <file> <machine>` turns an Advanced/36 machine (`*M36`) in an OS/400 save file, compressed or not, into a disk image and a configuration, and loads it. `savf list` shows the machines in a save file and `savf inspect` the disk and stations of one. See `docs/savf.md`.

### Fixes
- On Linux, `create` and `autoinstall` overwrote a disk image that another emulator had attached. They refuse it now.
