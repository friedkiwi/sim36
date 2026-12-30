### Build
- The emulator core is the library `sim36core`, which has no terminal or user
  interface; the command line is `sim36cli` and the `sim36` program on top of
  it. The command line's output is unchanged.

### Testing
- Downloads are tested against a local server: cancelled while connecting and
  while stalled, continued afterwards, and refused when damaged. The
  installation's step engine is tested for cancellation in every kind of wait.
