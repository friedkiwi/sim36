### Fixes

- When SSP powers the system off, every display station, including a TN5250 client mirroring the console, is now cleared with a Clear Unit and left keyboard-locked. Its connection stays open, so the next `ipl` presents the same client. Before, clients kept showing SSP's last panel.
- A TN5250 printer whose client connects after the IPL walks the station list but before SSP reads the configuration (for example `ipl pause`, then lp5250d, then `start`) is now in that Read Current Configuration. Before, it was left out and CNFIGSSP reported "SYSTEM PRINTER does not exist on system".
- The decoded display's Roll command now reads its top and bottom operands as 1-based line numbers, as the 5494 Functions Reference (SC30-3533, ROLL command) defines them. It rejects the documented parameter errors (a top line of zero, a bottom line past the last line, a top line not above the bottom one, a count larger than the area) without changing the screen.
