### Features
- On the microcode CSP every configured display works, not only the console:
  each is a twinax terminal that IBM's work station controller code finds and
  drives, on ports 0 to 3, and a TN5250 client reaches it through the
  multiplexer or the station's own listener. The terminals are switched on
  from power-on, so the 5362 customer setup diskettes find them too;
  `remove station` takes one away. A station on port 4 to 7, which the 5362
  does not have, is named at IPL and not offered to clients. A TWX1 cable there
  is named too and not plugged in.
- The configured printers are twinax printers on the microcode CSP: the setup
  diskettes find them, SSP prints on them, and the output goes to the console,
  a file, text or PDF jobs or a TN5250 printer client. A TN5250 printer
  without a client is switched on and not ready.

### Fixes
- `show stations` works on the microcode CSP.
- A printer's `file` output works again after a failed write, such as a full
  disk that has space again, and a stream sent again writes only what is
  missing. The monitor names the failure once, and `show stations` shows
  `cannot write`. This and the next three hold for both CSP types.
- `load snapshot` of a machine in the middle of a `txtout` or `pdfout` job no
  longer writes a job file with the unfinished output.
- A TN5250 printer client always gets its startup response before print data.
- A print job ends also when the stream that ends it was refused at first.
- On the microcode CSP the customer setup's work station checkout prints each
  printer's address instead of ending in CSU-5200: a 2-byte write to the
  control mode register no longer changes the program mode register.

### Changes
- On the microcode CSP `save snapshot` no longer asks to detach the clients of
  the displays first; a snapshot carries every display's screen. It refuses
  while a client's input has not reached its terminal, and while a TN5250
  printer client is in the middle of a job.
