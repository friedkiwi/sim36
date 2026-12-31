### Fixes
- On the microcode CSP the display station carries out Read Field Immediate, which SSP Release 3 and 4 read their input fields with.
- On the microcode CSP the display station answers two polls busy after it is sent data, instead of one. The customer setup and SSP of Release 3 stopped with SRC A1C2 or A1C1 before.
- On the microcode CSP a 256-byte read ID of the 21ED fixed disk no longer ends clean, as a test in the microcode of SSP Release 2 wants. Release 2 stopped at the IPL from a 60M disk with C927 and SYS-0019.
- On the microcode CSP the deleted labels of a flat 8-inch diskette image read back with their deleted-data mark, as on the native CSP. SSP Release 2 refused its own program diskettes with SYS-2038 before.

### Features
- `autoinstall r2-csp` and `r3-csp` install SSP Release 2 and 3 on the 5362 with IBM's own microcode, with the licensed programs of `r2` and `r3`.
