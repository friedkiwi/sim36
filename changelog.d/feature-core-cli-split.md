### Features
- `set station <port.address> output tray <folder>` keeps each print job in a
  folder of its own, with the guest's data stream unchanged and a description
  (station, times, title, pages, paper). A job that is cut short is kept too.

### Build
- The emulator core is the library `sim36core`, which has no terminal or user
  interface; the command line is `sim36cli` and the `sim36` program on top of
  it. The command line's output is unchanged.
