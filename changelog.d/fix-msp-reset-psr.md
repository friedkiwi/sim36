### Fixes
- Resetting the main storage processor leaves the program status register
  Equal (hex 01), as on the hardware, instead of hex 00. SSP does not see the
  difference, because its first request block loads the same value.
