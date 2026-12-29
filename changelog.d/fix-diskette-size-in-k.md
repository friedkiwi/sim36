### Fixes
- The console's media list gives a diskette's size in K (1232K, not 1M), and for an ImageDisk capture it is the diskette's size, not the file's.
- On the microcode CSP a TN5250 client of the console could stay locked (X) with its cursor outside the input field, since no screen it got unlocked the keyboard. A 27x132 screen was sent without the parameter byte of Clear Unit Alternate, which a client refuses.
