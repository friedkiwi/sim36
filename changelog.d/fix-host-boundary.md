### Build
- Operating-system specifics (image locks, durable flushes, 64-bit seeks, owner-only permissions, the temporary directory, whole-file replacement, calendar clocks and standard output buffering) now live behind small classes in src/Host; a new `host_boundary` gate fails the build's tests when a platform `#ifdef`, an OS header or a direct OS call appears anywhere else in src/.
