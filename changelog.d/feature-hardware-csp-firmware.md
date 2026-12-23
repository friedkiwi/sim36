### Features
- New `firmware` command for the IPL ROS files that a future hardware control
  storage processor will load at power-on: `8264791.bin` (5362), `92X7338.bin`
  (5363, of which only the CSP half is used) and `S36ROS.CSP` (5364).
  `firmware status` shows what was found where and whether it is the bitsavers
  copy. `firmware fetch <model>` downloads the file from bitsavers and puts the
  intact file in the current folder; for the 5364 it extracts the file from
  the PC CODE 01 diskette inside `S36-5.25.zip`. `firmware extract <model>
  <file>` does the same from a copy you hold. `set firmware <model> <path>`
  configures the file's path, and `save config` keeps it. Nothing is
  downloaded unless you ask: from a script, a missing file is an error that
  says where to get it and where to put it. See docs/firmware.md.

### Testing
- `firmware_local` (label `media`) checks the extraction against local copies
  of the bitsavers files named by `SIM36_FIRMWARE_MEDIA`; it is skipped
  without them.
