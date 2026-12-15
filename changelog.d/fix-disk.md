### Fixes

- A fixed-disk sector the host cannot read or write now completes with 41, permanent I/O error. Before, a failed read gave the guest a zero sector (a scan could hand it uninitialised bytes) and a failed write completed as if it had succeeded.
- A fixed-disk read checks its guest buffer before it reads the volume.
- A fixed-disk image that is not a whole number of 256-byte sectors is refused with a message naming the partial sector. Before, the trailing bytes were silently ignored.
- `tools/imd2flat.py` refuses sectors that ImageDisk recorded with a data error unless `--allow-bad` is given. It also refuses truncated sector maps, repeated sector ids, repeated or missing tracks and gaps in the cylinders, and it warns about deleted-data marks.

### Changes

- Disk and diskette images are locked on the image file itself for as long as they are attached: exclusive when writable, shared for read-only and overlay attaches. The operating system releases the lock on any exit, including a crash or Ctrl-C. Two emulators can no longer write one image, and neither can read one that another emulator is writing. The `<image>.lock` sidecar file is gone; a leftover one from an older build blocks nothing and can be deleted.
- Fixed-disk and diskette writes are flushed to stable storage (fsync) when the image is detached or ejected.
