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

### Changes
- On the microcode CSP `save snapshot` no longer asks to detach the clients of
  the displays first; a snapshot carries every display's screen. It refuses
  while a client's input has not reached its terminal, and while a TN5250
  printer client is in the middle of a job.
