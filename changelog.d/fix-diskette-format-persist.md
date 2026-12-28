### Features
- `export diskette0 <file.imd> [--yes]` writes the diskette in the drive to an
  ImageDisk file, with its deleted-data marks and the changes a mounted `.IMD`
  keeps in memory. Before IPL it exports the attached diskette.

### Fixes
- SSP's `INIT` with `FORMAT` or `FORMAT2` works on the microcode machine
  (`set machine csp-type microcode`). It stopped with SYS-1684 and SYS-1671
  and called a good diskette defective, because reading a track back wrote it
  over main storage.
- The labels `INIT` writes on the microcode machine fill their whole track.
  Every label after the first was a copy of main storage, so SSP refused the
  diskette with SYS-2038 on the next use.
- A diskette formatted on the microcode machine stays formatted: the new
  layout is written to the image file. Before, it was gone at eject.
- Formatting a write-protected diskette on the microcode machine fails as it
  should, instead of seeming to work until the diskette is ejected.
- `show diskette0` shows the volume ID and owner that are on the diskette now, not
  the ones it had when it was inserted.

### Changes
- `eject diskette0`, `reset`, `quit` and attaching another diskette print a line
  when they discard formatted tracks or changes to a mounted `.IMD` that are
  only in memory, and `show diskette0` lists them as `unsaved`.
- Checkpoints of this version (55) do not load in older builds, nor older
  checkpoints in this one.

### Testing
- New unit tests format diskettes track by track: same and new layouts,
  unfinished formats, blank and protected diskettes, checkpoints and export.
- The 5362 install gate formats two diskettes, saves a library to each, ejects
  them and restores it.
