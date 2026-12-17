### Changes

- `autoinstall r1` to `r4` now install the licensed programs that SSP used to refuse after a diskette change. On a System/36 the drive now reports a changed diskette as not ready until it is recalibrated, which is how SSP sees each new diskette.
  - `r1` installs 4 programs: help text, utilities, RPG II and extended SSP (feature 6000).
  - `r2` installs 5 programs: help text, utilities, RPG II, extended SSP and tape (feature 6000), and communications with X.25 and extended communications (feature 6001).
  - `r3` installs all 10 programs, communications included.
  - `r4` installs all 6 programs.
- `r1` now runs as a 5360 and `r2` as a 5362, the machines those releases ran on: R1's microcode is the 5360 DIAG24 set, and R2's DSKT02 is the 5362 set. As an Advanced/36 their diskette drive reported changes the way the Advanced/36 does, which these releases do not expect.
- `r4` uses the damaged SSP volume 13 as known damage. The apply installs online problem determination from that volume; SSP reports SYS-2520 "#ONLPD --Invalid directory entry in this file", `autoinstall` answers 2, and the run goes on without it. R4 communications stays skipped because it needs PD3.COMM, which is on the same damaged volume.
- At "IPL from disk" at the end of the apply, R4 reports SYS-2847 "Other tasks are running..." although STATUS USERS shows no user job. `autoinstall` answers 2 (go to the end of the step); SSP returns to the MAIN menu, as R1 to R3 do at this point, and `autoinstall` IPLs from there. Which task SSP counts is still unknown.

### Testing

- Ran `autoinstall r1`, `r2`, `r3` and `r4` with `--check`, end to end.
