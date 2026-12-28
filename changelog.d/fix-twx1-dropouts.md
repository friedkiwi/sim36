### Features
- The panic dump holds the microcode CSP's registers and control storage, its recorded instructions, and the last connects and hang-ups of each TWX1 terminal.

### Fixes
- A TWX1 terminal that answered more than half a second late was unplugged, which halted the 5362 customer setup with SRC A1C2. It now has 5 seconds.

### Changes
- A TWX1 terminal that connects or hangs up is reported on the console with the reason, without `trace ws`.
