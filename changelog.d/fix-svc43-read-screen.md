### Fixes
- Pressing Print on a display station now prints the screen on the system
  printer.  SSP reads the screen with work station command 62 (Read Screen),
  which SIM/36 knew but did not carry out, so the processor stopped with a
  CHECK.  The controller now asks the terminal for its screen (the 5250 Read
  Screen command, RFC 1205 opcode 08) and hands SSP the image, as the
  Advanced/36 microcode does; the system console answers from its own screen.

### Testing
- New gate `print_key_screen`: on the autoinstall r5 volume (or the licensed
  volume) a display signs on, presses Print at MAIN, and the MAIN menu comes
  out on the printer at 1.0.  The test TN5250 client now answers Read Screen
  and sends Print as lib5250 does (cursor and AID only).
