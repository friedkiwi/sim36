### Fixes
- With a twinax bus given to TWX1, the bus's own stations no longer report "per-station listener disabled", and no longer open their TN5250 ports when the terminal multiplex is off.
- `ipl` names the TWX1 endpoint as the console, not W1, when bus 0 is given to TWX1.

### Changes
- `show diskette0` and `attach diskette0` describe the diskette only. The read and write counts of the microcode CSP's diskette card are now in `trace disk`, on a line after each command; the native CSP already traces each transfer there.
