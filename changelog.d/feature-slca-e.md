### Features
- `set machine csp-attachments slca-e` gives the 5362 on the microcode CSP its communications line card (SLCA-E). Nothing can be connected to the line yet, and the setup diskette's option 1000 stops at the card's test of start-stop characters. A Reload with option 1000 stops with an error panel. Machines without the setting are unchanged.
### Testing
- The model of the line card passes 16 of IBM's own wrap tests, and IBM's SDLC primary and secondary modules exchange data with an SDLC station over it, with lost and damaged frames. The gate reads the modules from a DSKT02 diskette (`SIM36_DSKT02`) and is skipped without one.
- `selftest_5362_line` IPLs the 5362's setup diskette with the line card fitted.
