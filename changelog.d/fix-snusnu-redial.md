### Fixes
- A snusnu line now survives a lost concentrator connection (a concentrator
  restart, a network outage) the way a leased line survives a modem drop.
  Before, SSP was told the partner had disconnected, ended the line and
  disabled the APPC subsystem (`SYS-5649 No SSP-ICF subsystems enabled`), so
  the operator had to `ENABLE` and `STRTGRP` again.  Now the station hears
  nothing more: after the IOP's retries (a primary, 24 s) or its inactivity
  timer (a secondary, 30 s) the line is reported inoperative, SSP posts
  `SYS-8457` "Connection failure" with its retry option, and the subsystem
  stays enabled.  The link reconnects meanwhile, and answering 0 places the
  call again; `STRTGRP` then restarts the session group.
- `ENABLE` while the concentrator is unreachable no longer leaves a primary's
  XID waiting for a connection: the XID is retried every 3 s like an IOP
  retry, places the call as soon as the link is back, and otherwise ends in
  the same recoverable `SYS-8457`, not a silent detach.

### Changes
- A circuit the concentrator resets because the partner's link went (local
  link, remote link, route gone) is treated as a lost carrier too, not as the
  partner's disconnect.  A partner that closes its circuit is still a
  disconnect (DISC or RD).

### Testing
- New volume gate `snusnu_redial` (needs `SIM36_COMMS_VOLUME` and a QA
  concentrator): `ENABLE` with the concentrator down, a concentrator restart
  under a started session group, and a long outage with an operator retry
  during it; each recovers to a started group with an active session, and
  the subsystems never leave the enabled state.
