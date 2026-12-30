### Fixes
- On the native control storage processor a second `ipl` in the same session reaches the sign-on display again. Before, main storage kept what the last run had left in it, so SSP and the emulator took stale control blocks for their own, and the IPL stopped with a storage protection check. `ipl` after `stop`, after SSP's POWER OFF and after `load snapshot` did not reach sign-on either; only `reset` before `ipl` helped. An IPL now starts from the state of a new machine: main storage, the control storage processor, the device models and the communications lines are all as they are at power-on. Media, attached terminals and printers, breakpoints, watches, traces, printer output settings, the overlay's writes and the time of day stay.
- An `ipl` with a print job open ends that job, as `reset` does, so the next run's output does not join it.

### Testing
- New unit tests (`tests/SecondIplTests.cpp`) compare the complete machine record after an IPL of a used machine with a new machine's, and check what an IPL keeps. The `machine_lifecycle` gate now IPLs one machine a second and a third time with a signed-on display, and once more after POWER OFF.
