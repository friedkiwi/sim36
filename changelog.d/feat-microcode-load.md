### Fixes
- Loading the functional microcode during SSP generation no longer fails with
  `SYS-3913` on the System/36 system unit models (`5360`, `5360-s3`, `5362`,
  `5363`, `5364`). SSP links and copies the microcode from its diskette onto
  the fixed disk, as on a real machine, and the generation completes. Before,
  the unresolved references overflowed SSP's error list on Release 1 to 4, and
  SSP 5.1 looped for ever after linking `DSKT12`.

### Changes
- A System/36 system unit model now keeps a control storage load-module
  directory on the fixed disk (sectors 48 to 87). The first IPL writes the
  directory a machine has before SSP is installed, on a volume whose sectors
  there are blank. SSP generation then writes the rest. The Advanced/36 models
  are unchanged.
- On those models the IPL marks the machine's attachments in the map that
  SSP's microcode link reads at main storage `0E00`, the system disk area
  locator (transient 03) answers from the directory, and transient 18 finds the
  module its direct area word names and completes. Each IPL sets the direct
  area 2 transient words from the directory again. Direct area word 41 now returns the
  directory's sector on every model, and a write to it is refused.

### Testing
- New `microcode_load` gate (label `media`): generates Release 3 as a `5360`,
  Release 4 as a `5362` and SSP 5.1 as a `5364` with the functional
  microcode loaded, then IPLs each generated disk. It needs
  `SIM36_RELEASE_MEDIA`, the directory holding the release media, and is
  skipped without it.
- New doctests cover the directory format, the baseline directory, the
  attachment map for each model, direct area word 41, the transient 03 lookup
  and its fallback, and transient 18.
