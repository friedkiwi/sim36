### Features
- `autoinstall check <release>` runs the licensed-program checks of `autoinstall --check` on a system that release
  already installed, without installing anything: it IPLs disk0 (an overlay is fine), answers the IPL sign-on, and
  runs the success check, the program checks and STOP SYSTEM.

### Changes
- `autoinstall r5 --check` and `autoinstall r5.1 --check` now also compile and run a COBOL member with COBOLC, and on
  `r5` open a new DisplayWrite/36 document, as `r5.1` already did.  The check library SIM36CHK gets 40 blocks there.

### Build
- A nightly workflow builds the r3, r4, r5 and r5.1 volumes from the cached bitsavers media and runs the end-to-end
  gates pull requests leave out.  Pull requests run the `e2e-pr` tier, pushes to main also `e2e-main`.

### Testing
- New end-to-end gates on autoinstall volumes: an RPG II report program entered with SEU, compiled, run and read back
  from the printer (and a BASIC program on 5.1); `panic` during an RPGC compile; the licensed-program checks on the
  installed volume; sign-on, a command and STOP SYSTEM on r3, r4, r5 and r5.1; and the MLCA link-level gate on the
  r5.1 fixture's volume.
