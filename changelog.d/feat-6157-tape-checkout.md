### Features
- The microcode CSP's 5362 runs its customer setup checkout on the 60 MB
  machine with a 6157 tape, including the checkout's tape test. The new
  `tape wrap on|off` plugs the 6157's wrap connector in place of the drive,
  as that checkout asks. The 60 MB and two-drive machines' customized disks
  IPL to the same stop as the 30 MB one (SRC 0015, no SSP yet).

### Fixes
- Snapshots now carry a tape that is one image file (`.tap`, `.aws`); before,
  only folder tapes were archived and a restored machine had an empty drive.
  The microcode CSP's checkpoint also keeps the cartridge's position.
  Checkpoint version 51.

### Testing
- `selftest_5362_tape` (labels `firmware` and `slow`) answers the whole
  setup on the 60 MB machine with a tape and runs the tape checkout to the
  end; same media as `selftest_5362_setup`, about five and a half minutes.
