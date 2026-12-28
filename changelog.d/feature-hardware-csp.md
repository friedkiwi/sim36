### Features
- A 5362 can run IBM's own control storage microcode instead of SIM/36's
  native control storage processor: `set machine csp-type microcode`. The
  native one stays the default. The microcode machine has the 5362's control
  panel, its 30, 60 or 120 MB fixed disks, the diskette drive, a 6157 tape and
  a twinax system console. IBM's ROS and diskettes are not part of SIM/36; you
  supply them. See docs/hardware-csp.md.
- On the microcode machine, the 5362's customer setup diskettes run from
  power-on through the whole Configure-Customize program, with or without the
  tape checkout. `images/selftest-5362.sim` is a template, and
  docs/hardware-csp.md section 19 says how to run it.
- SSP 5.1 installs on the microcode machine from its 8-inch volumes (5727-SS1
  R5 M1): the customer setup, a Reload from the SSP diskettes (panel function
  2), then an IPL from the disk (function 1) and sign-on to SSP's main menu.
  `images/ssp-install-5362.sim` is the command file, and docs/hardware-csp.md
  section 21 gives the route.
- The microcode machine's console shows SSP's 24 x 80 and 27 x 132 screens, in
  `show console screen` and on a TN5250 client. Connect the client with a 27 x 132
  terminal type (`IBM-3477-FG`, for example) to see the wide ones.
- New firmware commands for the IPL ROS files: `8264791.bin` (5362),
  `92X7338.bin` (5363) and `S36ROS.CSP` (5364); only the 5362 runs so far.
  `show firmware` shows what was found where and whether it is the bitsavers
  copy, `fetch firmware <model>` downloads the file into the current folder,
  and `extract firmware <model> <file>` takes it from a copy you hold. `set
  firmware <model> <path>` configures its path. Nothing is downloaded unless
  you ask. See docs/firmware.md.
- `set panel data <hex>` before `press panel load` keys the IPL option on the
  modelled 5362 panel, and `set machine ipl-option <hex4>` sets the one used at
  power-on. `set tape0 wrap on|off` plugs the 6157's wrap connector in place of the
  drive, as the tape checkout asks.
- The monitor's debugging tools work on control storage through the verbs main
  storage already has, with a leading `cs`: `dis cs`, `dump cs`, `poke cs`,
  `findmem cs`, `watch cs`, `break cs`, `save cs` and `load cs`. `show
  csp` shows the microcode processor's registers and `set csp` changes them;
  `trace ws` logs the console's twinax messages. The native machine refuses the
  `cs` forms with a message that says why.
- Media can be inspected without a machine: `vtoc diskette0`, `show diskette0 files`,
  `show diskette0 map`, `show diskette0 modules` and `extract diskette0`, `show lib cs [id]` for
  the fixed disk's control storage library, and `dis cs module <name|id>`.
  `vtoc`, `show lib`, `show disk0 sector`, `vtoc tape0` and `show tape0 files` also work before IPL now. See
  docs/microcode.md, "Inspecting the media".
- `show snapshot <file>` and `dump snapshot <file>` inspect a checkpoint without restoring it,
  and `extract snapshot <file> disk0|diskette0|tape0|tape0.file <out> [--yes]`
  writes one of its media to a host file. Both work on native and microcode
  checkpoints.
- ImageDisk captures attach directly as diskettes, with their deleted-data
  marks. Attached read-write, one changes only in memory.

### Fixes
- Snapshots now carry a tape that is one image file (`.tap`, `.aws`). Before,
  only folder tapes were archived, and a restored machine had an empty drive.
- `vtoc` finds the volume label wherever the volume has it, not only where a
  native volume keeps it.
- `save main` resolves a relative path against the command file's folder, as
  `load main` and `load snapshot` do. `watch off` ignores case, and `watch list`
  lists the watchpoints, as `help` already said it did.

### Changes
- Checkpoints are now version 54. Checkpoints saved by earlier versions do not
  load.

### Testing
- New gates for the microcode machine: `csp_ros_5362`, `selftest_5362`,
  `selftest_5362_setup`, `selftest_5362_tape` and `ssp_install_5362` (label
  `firmware`), and `firmware_local`. They are skipped without the
  5362 ROS and the diskettes they need, and check machine state only.
