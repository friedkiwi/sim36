### Fixes
- BLDLIBR and FROMLIBR from tape work on SSP Release 5. R5 opens the tape
  with commands 13, 14 and 16 carrying modifier 00 where SSP 7.5 uses 03;
  the tape model refused those and posted a processor CHECK. The tape
  commands whose control-storage routines never read the modifier (01, 13,
  14, 16, 19, 1B and 27) now accept any value, as the hardware does.

### Changes
- `tools/build-startrek-tape.py --without-recl` writes the STARTREK library
  without RECL on its `// COPY` statements, for SSP releases before 6.

### Testing
- `startrek_acceptance` runs on the autoinstall r5 volume (falling back to
  the licensed volume), with the machine's printer and display stations
  matching each volume's SSP configuration. Unit tests cover R5's tape open
  sequence and the modifier rules.
