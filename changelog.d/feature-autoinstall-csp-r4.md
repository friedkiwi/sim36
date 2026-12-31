### Features
- `autoinstall r4-csp` installs SSP Release 4 and the licensed programs of `r4` on a 5362 that runs IBM's own CSP
  microcode. It needs a 60M or 120M disk.

### Fixes
- On the microcode CSP SSP notices a changed diskette. Before, it could go on with the label of the one before and stop with
  SYS-1494, even with the right diskette in the drive.
- `autoinstall` no longer stops now and then at a message it knows, when the message came up a moment before its text.
