### Fixes
- A printer that SSP's configuration names but the machine does not have (for
  example CNFIGSSP's printer at 1.0 on a machine whose printer is at 0.1) no
  longer stops the processor with a CHECK ("SVC 42 refused") when SSP prints
  to it.  The request now completes as "device not attached", as the work
  station controller reports a device address with nothing on it, and SSP
  tells the system operator, as it does for a printer that is switched off.

### Testing
- The IPL and sign-on gates (machine_lifecycle, station_power_cycle,
  station_multiplex, ipl_main_session, ipl_unattended_main_session) run on the
  autoinstall r5 volume as well as on the licensed SSP 7.5 one.  They share
  test/s36signon.py, which answers the system console's IPL sign-on (a fresh
  volume asks for the date and time even on an unattended IPL), R5's IPL
  OVERRIDES MENU and the display stations' sign-on, on r3, r4, r5, r5.1 and
  SSP 7.5.
- A new fixture, autoinstall_volume_r5p, reconfigures a copy of the r5 volume
  with CNFIGSSP for the shipped printer topology (printer at 0.1, displays at
  0.2..0.6) in about 15 seconds.  ipl_printer_rebuild (now on the usual
  volume selection) and history_regression run on it, with a new
  printer_topology gate: the printer at 0.1 in SSP's printer chain and spool
  writer, and the notice a display SSP has no work station for shows.
