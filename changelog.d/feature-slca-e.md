### Features
- `set machine csp-attachments slca-e` gives the 5362 on the microcode CSP its communications line card (SLCA-E). The setup diskette tests the card and lists the line. Nothing can be connected to the line yet. Machines without the setting are unchanged.
### Testing
- The model of the line card passes all of IBM's own wrap tests that need no connector, and IBM's SDLC primary and secondary modules exchange data with an SDLC station over it, with lost and damaged frames. The gate reads the modules from a DSKT02 diskette (`SIM36_DSKT02`) and is skipped without one.
- `selftest_5362_line` IPLs the 5362's setup diskette with the line card fitted, and `selftest_5362_line_setup` runs the whole setup with it.
