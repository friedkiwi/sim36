### Features
- `set station <port.address> output tray <folder>` keeps each print job in a
  folder of its own, with the guest's data stream unchanged and a description
  (station, times, title, pages, paper). A job that is cut short is kept too.
- `set station <port.address> access gui|multiplex|listener|default` chooses how
  one display station is reached, and `set terminal gui on|off|default` the
  same for all others. The command line has no GUI terminals and serves `gui`
  stations through the multiplexer.
- `disconnect station <port.address>` hangs up on a station's client, and
  `reset station <port.address>` switches a display off and on with its client
  connected.
- `show terminal` lists the connected TN5250 clients, including those on the
  multiplexer's menu.

### Fixes
- A TN5250 client that reconnects while SSP is still ending the previous
  session gets its sign-on instead of a blank screen.

### Build
- The emulator core is the library `sim36core`, which has no terminal or user
  interface; the command line is `sim36cli` and the `sim36` program on top of
  it. The command line's output is unchanged.

### Testing
- Downloads are tested against a local server: cancelled while connecting and
  while stalled, continued afterwards, and refused when damaged. The
  installation's step engine is tested for cancellation in every kind of wait.
