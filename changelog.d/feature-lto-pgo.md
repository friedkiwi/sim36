### Build
- The release binaries are built with link-time optimisation. On Linux the
  emulator then needs some 13% less processor time, and the program is 7%
  smaller. `-DSIM36_LTO=ON` does the same for other builds.
