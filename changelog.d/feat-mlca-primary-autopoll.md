### Features
- A System/36 on a 5360, 5362 or (with the 5364 line support) 5364, SSP R5 or 5.1, can now be the SDLC primary over a snusnu link, which is how an
  `autoinstall r5.1` system reaches `SNUSNU.PING`: `ENABLE APPCSUBS,#CNFGLIB,1` and `STRTGRP PING` start the
  session group (XID, SNRM/UA, the SNASVCMG BIND, CNOS and the user session BIND).  The 5360 line model now walks
  SSP's poll list during MLCA autopoll (`8800`/`8900`) the way the adapter's microcode does: a queued transmit ends
  autopoll and hands the station back to SSP, a contacted station is polled with RR, and any other answer goes to a
  receive IOB.  The station at the far end of the line is the link's: it carries XID and TEST, answers SNRM with UA,
  answers polls with the partner's PIUs, and asks for a disconnect when the partner ends the call.
- A transmit whose buffer is an offset into an SNA task's work area (the `IS` block's `+5` bit 40) now sends that
  data on the 5360 too; before, the CNOS Attach went out as zeros.
- Known limit: APING on SSP 5.1 ends with return code 80C1 ("mapped conversation not allowed"): SSP-ICF base, which carries
  the mapped-conversation overlay `$IRMAP`, is in no bitsavers 5.1 set.

### Testing
- New gate `mlca_primary`: an `autoinstall r5.1` disk (a 5364; a 5360 R5.1 disk also works) (`SIM36_MLCA_PRIMARY_VOLUME`, or installed from
  `SIM36_AUTOINSTALL_MEDIA`) against a local QA concentrator: ENABLE, STRTGRP PING and an active APPC session.
