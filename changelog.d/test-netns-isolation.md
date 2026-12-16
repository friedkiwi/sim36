### Testing
- On Linux, the tests that bind fixed ports (2300 for the multiplexer, 2301..2306 for the stations, and others) now
  run each in a private network namespace when the host allows unprivileged user namespaces, so `ctest -j N` and
  several test suites on one machine no longer collide on a port.  Elsewhere (macOS, Windows, restricted Linux) they
  stay serialised on the `sim36_station_ports` resource lock.  Configuring prints the mode;
  `SIM36_TEST_NETNS=AUTO|ON|OFF` overrides it.  RUNNING.md describes both modes.
- New tests declare `BINDS_PORTS` (isolated or serialised) or `NEEDS_NETWORK` (never isolated, labelled `network`)
  through `sim36_add_test()`.
- The unit tests, `config_transcripts`, `task_dispatcher`, `action_controller` and `resource_svcs` bind fixed ports
  but were not serialised with the other port gates; they now are, or run isolated.
- Every test gets a private `TMPDIR` under the build directory, emptied at the start of each run, so temporary files
  (including the STARTREK gate's private volume copy left behind by an interrupted run) no longer pile up in `/tmp`
  or meet another test's files.
