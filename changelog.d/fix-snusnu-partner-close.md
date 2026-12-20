### Fixes
- When a partner ends an SDLC call on purpose (OS/400 drops the connection
  after its last session ends), SSP no longer gives up a primary's line and
  its SSP-ICF subsystem (`SYS-5649`).  The guest's disconnect after the RD
  is now good, and so is its next open station, as on the Advanced/36; SSP
  then calls the partner back at once and keeps the line when the partner
  answers.  Before, they were answered "line not available" (42) and
  "station in use" (23).

### Changes
- A secondary's station is inactive after a DISC, an inoperative station or
  its own disconnect until the next enable, and a disconnect on it is
  rejected (41), as on the Advanced/36.  Writes after a partner's RD, and
  writes pending at a DISC or at the guest's own disconnect, end with 41.

### Testing
- New volume gate `snusnu_partner_close` (needs `SIM36_COMMS_VOLUME` and a
  QA concentrator) and test tool `sim36_snusnu_partner`, a scripted
  secondary partner that hangs up and answers the next call: two hang-ups
  each recovered by SSP's own call back, then a partner that stays away.
