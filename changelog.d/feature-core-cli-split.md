### Changes
- The core can check a whole configuration, naming the field of each problem,
  and apply it in one step, for the coming GUI. The command line's messages
  are unchanged.

### Build
- The emulator core is the library `sim36core`, which has no terminal or user
  interface; the command line is `sim36cli` and the `sim36` program on top of
  it. The command line's output is unchanged.

### Testing
- The message of every refused `set` value, and of every problem the IPL
  reports in a definition, is now checked word for word.
