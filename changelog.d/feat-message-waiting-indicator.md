### Features
- The message-waiting indicator works. When SSP queues a message for a display's message log, for example SYS-5677
  after STOP SYSTEM is typed in a menu session, the controller now carries out the Set Message Waiting command that
  SSP stages in the unit block. A 5250 client sees its message-waiting light come on (RFC 1205 Turn On / Turn Off
  Message Light). The monitor's console log shows `MESSAGE WAITING ON` / `OFF`, and `console show` reports when the
  indicator is lit. A client that attaches while the indicator is on is told about it.
- `console sysreq` and `console attn` press the console's Sys Req and Attn keys from the monitor. They are delivered
  the same way as a 5250 client's keys, so console mode can now be reached without a client.

### Changes
- `autoinstall` waits for SYS-5677 again before powering off. It presses Sys Req, enters STOP SYSTEM, and reads
  SYS-5677 in console mode.
- The `csp` trace for SVC 0B action 2D (R3's 29) now follows the controller past its scan: `wsdcbchk` selects each
  display unit block with a staged message-waiting command, `wsissu05` issues command 33 or 43, the response clears the
  staging, and `wspostts` releases the 08B2 lock and posts 2000. The `actions` report names the 2D disposition
  `modelled: wsentry scan, wsdcbchk message-waiting commands`.
- Snapshots do not keep the indicator. A restored machine shows it off until SSP next lights it.

### Testing
- New `stop_system_message_waiting` volume gate. On the console's MAIN menu, STOP SYSTEM lights the 5250 client's
  message-waiting light, the `csp` trace shows `wsdcbchk` issuing command 33, and `console show` reports it. It runs on
  an autoinstall r5 volume when there is one, else on `SIM36_VOLUME`.
- `action_controller` also checks the 2D consumer's trace. New unit tests cover the console and TN5250 indicator,
  re-sending it to a client that attaches later, the console's Sys Req and Attn keys, and the release definitions'
  shutdown.
