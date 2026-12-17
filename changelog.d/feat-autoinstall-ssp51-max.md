### Features
- `autoinstall r5.1` is now the one SSP 5.1 installation and the most complete
  system `autoinstall` builds. It installs the 5.25-inch SSP 5.1 on a 5364 with
  BASIC, Query/36 and DisplayWrite/36 at R5 M1, and takes COBOL, MSRJE and
  display station pass-through, which that set lacks, from other bitsavers
  copies that run there. `autoinstall programs r5.1` and the end of the run
  list each program taken from outside the release's own set, with the
  reason, as a substitution.
- `autoinstall r5.1` installs every communications feature bitsavers has for
  5.1. It then uses CNFIGICF to write an SNA/SDLC line member `APPCLINE` and an
  APPC subsystem `APPCSUBS` in `#CNFGLIB`, set up for snusnu's `SNUSNU.PING` as
  snusnu's System/36 guide describes, and sets line 1 nonswitched with
  SETCOMM. It also saves an APPC ping program for BASIC, `APING`, in
  `#LIBRARY`. `docs/autoinstall.md` gives the steps after the installation
  and says what is still needed before the link works end to end.
- `set line<n> snusnu-cp` also takes a CP name without a NETID. The CP then
  joins the NETID that the concentrator assigns to the token.

### Changes
- The separate `51` release is gone; `r5.1` replaces it, with more programs.
- `autoinstall --check` on `r5.1` also starts DisplayWrite/36 (Work with
  documents), and loads `APING` in BASIC.

### Testing
- The `autoinstall_offline` gate installs `r5.1` by default. After the
  installation it IPLs the disk in a new session with no machine model set.
  It checks that the machine model comes from the disk and matches the model
  used for the installation. The autoinstall workflow runs the same check.
