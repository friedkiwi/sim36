### Changes

- `autoinstall` now gives a complete system. After SSP it runs CNFIGSSP and installs every licensed program that bitsavers has for the release and CNFIGSSP can install. Then it ends the run with STOP SYSTEM, powers the machine off and reports that the disk is ready for IPL.
  - On `51` that is 14 programs: utilities, RPG II, COBOL, BASIC, DisplayWrite/36 with its dictionary, Query/36, PC Support/36, tape and communications. On `r5` and `r5.1` it is the R5 set.
  - Programs that cannot be installed are skipped, and the reason is given in the definition, in `autoinstall programs <release>` and in the summary at the end.
  - R1 to R4 install SSP only for now. CNFIGSSP refuses the R1 and R2 product diskettes (SYS-2038), and R3 and R4 stop on SYS-1494 with the right diskette in the drive.
- `autoinstall list` has a new column counting the programs each release installs and skips. `autoinstall programs <release>` lists them.
- `autoinstall --check` uses the installed programs before the shutdown: SEU, RPGC and the compiled program, Query/36, IDDU and BASIC.
- A release definition can declare known media damage: an exact SSP message and text that a damaged volume causes. `autoinstall` goes past only that message and lists it as a workaround. R1's damaged volume 2 uses this for the missing SYS-5676 text at STOP SYSTEM.

### Testing

- Step-engine tests cover:
  - the licensed-program volume keys and requests, including the SYS-1493, SYS-1494 and SYS-1485 answers;
  - the guards against a diskette SSP keeps refusing and an answered request that does not go on;
  - a program CNFIGSSP never offers or never reports installed;
  - declared and undeclared damage;
  - the power off.
- The `autoinstall_offline` gate and the `autoinstall` workflow now install the licensed programs and run `--check`. They pass only on the final "done:" line.
