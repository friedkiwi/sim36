### Testing
- The LISTLIBR, diskette round-trip, diskette write-protect and
  COMPRESS/CONDENSE gates now run on the r5 volume autoinstall builds, so
  they no longer need the licensed SSP 7.5 volume. Each gate builds its own
  library on the guest first: a source member and a procedure entered with
  SEU, and a disk file. COMPRESS/CONDENSE now types STOP SYSTEM the same way
  autoinstall does, instead of at a fixed screen position.
