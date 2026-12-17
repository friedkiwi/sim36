### Features
- `autoinstall r5.1` is now the one SSP 5.1 installation and the most complete
  system `autoinstall` builds. It installs the 8-inch SSP 5.1 on a 5360 and
  takes each licensed program from whichever bitsavers copy runs there.
  DisplayWrite/36 and its English dictionary now come from the 5.25-inch 5.1
  set, where they are at R5 M1. `autoinstall programs r5.1` and the end of the
  run list each program taken from outside the release's own set, with the
  reason, as a substitution.
- `autoinstall r5.1` installs every communications feature bitsavers has. It
  then uses CNFIGICF to write an SNA/SDLC line member `APPCLINE` and an APPC
  subsystem `APPCSUBS` in `#CNFGLIB`, set up for snusnu's `SNUSNU.PING` as
  snusnu's System/36 guide describes, and sets line 1 nonswitched with
  SETCOMM. `docs/autoinstall.md` gives the steps
  after the installation: the token, `ENABLE` and `STRTGRP`.
- `set line<n> snusnu-cp` also takes a CP name without a NETID. The CP then
  joins the NETID that the concentrator assigns to the token.

### Changes
- The separate 5.25-inch `51` release (5363/5364) is gone. `51` is now another
  name for `r5.1`, and `autoinstall list` shows the alias.
- `autoinstall --check` on `r5.1` also starts DisplayWrite/36 (Work with
  documents).

### Testing
- The `autoinstall_offline` gate installs `r5.1` by default and accepts an
  alias. After the installation it IPLs the disk in a new session with no
  machine model set. It checks that the machine model comes from the disk and
  matches the model used for the installation. The autoinstall workflow runs
  the same check.
