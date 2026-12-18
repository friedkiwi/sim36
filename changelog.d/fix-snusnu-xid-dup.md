### Fixes
- A primary System/36 (SSP 7.5) calling an LLC partner over snusnu, such as
  OS/400 behind a router, no longer loses its link 24 seconds after contact.
  The partner's own XID command reached SSP as a second XID, so SSP sent two
  XIDs at once; the partner answered only one, and the other timed out and
  disconnected the station.  The line now answers the partner's XID command
  itself and gives it to SSP as the answer to its next XID.

### Testing
- Unit tests for a primary that gets a partner's XID command after its own
  XID, and before it.
