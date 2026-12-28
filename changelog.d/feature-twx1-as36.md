### Features
- TWX1 buses work on the Advanced/36 CSP too. SIM/36 has its own twinax work station controller there: it polls the bus, finds displays and printers by their answers, and does the field editing, error line, save and restore, 24 x 80 and 27 x 132 screens itself. An IPL waits for a console terminal, and terminals can be unplugged and plugged in again. `show stations` shows what is on the cable. See `docs/twinax-controller.md`.
### Fixes
- A display station that powers on at the wrong moment of a machine's event check is no longer ignored until the next power-on.
### Testing
- Unit tests drive the display station model through the new controller. The gates `twx1_as36_signon` and `twx1_as36_devices` sign on at twinax terminals, list on 27 x 132 and print the screen.
