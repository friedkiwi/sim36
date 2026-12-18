### Build
- Coverage builds (`SIM36_COVERAGE`, used by the SonarQube workflow) now
  update the gcov counters for the host's threaded code (`src/Host`)
  atomically.  Before, station threads running the same code lost
  increments, and gcovr stopped the coverage report on the negative branch
  counts that resulted.  The rest of the emulator runs on the guest thread
  only and keeps plain counters: making every counter atomic made the
  coverage build about four times slower.

### Testing
- The diskette write-protect and diskette round-trip gates now wait for the
  guest to ask for input again before they read a command's result.  Before,
  on a slow (coverage) build or a loaded machine, they could read the
  screen from before the command as its end, and fail.  The SonarQube
  workflow runs `diskette_round_trip` again.
