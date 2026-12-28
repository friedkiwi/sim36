### Features
- SSP 5.1, from its 8-inch volumes (5727-SS1 R5 M1), now installs on a 5362 that runs IBM's own microcode. Do the customer setup, then a Reload from the SSP diskettes (panel function 2), then an IPL from the disk (function 1). That IPL reaches SSP's IPL sign-on panel, and signing on reaches the main menu, where commands run. `images/ssp-install-5362.sim` is the command file, and docs/hardware-csp.md section 21 gives the route.
- On the modelled control panel, digits keyed with `panel enter` before `panel press load` become the IPL option for that Load, as with the real panel's Input keys. This lets a machine set up with the setup's option 1000 IPL from disk with 0000.
- With `trace disk` on, the diskette card also logs the end of each command: the controller's result bytes and how much of the transfer was not moved.

### Fixes
- The data storage attachment repeats a few moved bytes over a whole in-step disk write, as the microcode fills unused VTOC slots and the history file. A disk generated on the microcode 5362 now has a clean VTOC, and SSP's first IPL procedure no longer stops on it.
- `vtoc` finds the volume label wherever the volume has it (sector 6500 on a 30 MB volume generated on a 5362).
- The twinax display station carries out the two searches (next null, next attribute), addresses a 2000-position presentation space (the screen and its message line) and takes Write Control Data's second byte. SSP's IPL sign-on now accepts a full time field, and the console keeps working after it. Checkpoints are now version 53, and 54 with the 27 x 132 positions and the disk attachment's repeated-write count.
- The microcode CSP's fixed disk and data storage attachment now behave the way SSP's install expects:
  - a disk command moves only as many sectors as its count register says;
  - after the command, the registers name the last sector moved;
  - a transfer started again without reloading the counters continues;
  - a scan that misses keeps its search arguments;
  - a scan in step with the serializer leaves main storage alone.
- The microcode CSP's byte load with a stepped address register, and the bus coupler's end-of-operation for main-storage blocks from the work station controller, now match the microcode's use. Before, the Reload stopped with SRC 0015 at its first SVC, and the sign-on panel failed with 1C01 after Enter.

### Testing
- New gate `ssp_install_5362` (labels firmware;slow). It runs the setup, the Reload through SSP volumes 01, 02, 05, 06 and 07, the disk IPL, the first sign-on to SSP's main menu, and one harmless command, from checkpoints. It checks machine state only. It is skipped without the 5362 ROS, the setup diskettes and `SIM36_SSP_MEDIA`.
