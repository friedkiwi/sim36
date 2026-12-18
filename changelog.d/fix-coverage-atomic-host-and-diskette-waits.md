### Fixes
- `wait idle` no longer reports the guest idle while a station has just taken
  a key (or another host event has woken the machine) and the guest has not
  yet run: a command file that waits for idle after typing now sees the
  result of the key, not the screen from before it.

### Build
- Coverage builds count the multi-threaded host code (`src/Host`) with atomic
  gcov counters, so a long run such as the autoinstall that builds a gate
  volume no longer produces negative branch counts that stop the coverage
  report and the SonarQube analysis.

### Testing
- The diskette round-trip and write-protect gates wait after each Enter until
  SSP has taken the input (the host's next read) before reading the screen,
  so they no longer read a stale screen on a slow or loaded host.  The round
  trip runs in the SonarQube coverage run again.
