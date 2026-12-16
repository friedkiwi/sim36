### Fixes

- A freshly generated SSP 5.1 volume no longer stops at its first IPL from disk. Since the emulator began stopping on control-storage transients it could not service, the first IPL stopped with `SVC 50: transient 18 (nuerio): no body here`. Transients 0F, 10, 18, 1F, 23, 29, 2B and 35 now complete without changing anything, which is all the Advanced/36 does for them.

### Changes

- `docs/installing-ssp-5.1.md` matches what current SIM/36 shows. It now answers N to "Load functional microcode?", so generation needs no microcode diskette and ends without `SYS-3913` errors. It also covers the generation sign-on panel, the converter's label-track warnings and signing on to the new system.

### Testing

- New media gate `ssp51_install` follows the SSP 5.1 install guide from the bitsavers diskettes to a signed-on `CATALOG`. It needs `SIM36_SSP51_MEDIA`, the directory `S36-5.25.zip` was extracted into, and is skipped without it.
