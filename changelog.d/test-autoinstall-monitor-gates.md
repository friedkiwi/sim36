### Changes
- `wsconfig set` finds the work station's configuration record through the
  volume's own system configuration record, so it works on volumes built by
  `autoinstall` (R1 through SSP 5.1) as well as on SSP 7.5, and it takes any
  configured display station ID rather than only W1 to W7.  It reports where
  the record is, refuses a station the volume does not configure, and says so
  when the volume cannot be written.

### Testing
- The `live_monitor`, `snapshot` and `wsc_config` gates run on autoinstall
  volumes (r5, r5.1, r4, r3) as well as on the licensed volume.  They read
  the SIGN ON panel's fields and the WSC record's location at run time, and
  compare runs with each other instead of pinning instruction counts, an IAR
  or a sector: `snapshot` checks that a checkpoint reloaded in the same
  process and one loaded by a new process both continue exactly like a
  machine that was never saved.
- New unit tests cover finding the WSC table on both volume layouts and
  refusing volumes without one.
