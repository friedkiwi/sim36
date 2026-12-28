### Fixes
- A TN5250 client that negotiates the 27x132 terminal types `IBM-3477-FC` or
  `IBM-3477-FG` is now recognised as a display.  These types are in RFC 1205's
  list but were missing from SIM/36's, so a printer endpoint accepted them as
  an unknown type instead of refusing them as a display.

### Changes
- When SSP switches a display station to 27x132 (Clear Unit Alternate) and the
  client negotiated a 24x80 terminal type such as `IBM-3179-2`, the monitor now
  says so once per session and names the fixes: connect with a 27x132 type, or
  give the station a 24x80 device code in CNFIGSSP.  The data stream still goes
  to the client unchanged.  `show stations` shows each client's screen size and
  counts these requests.  RUNNING.md explains how SSP picks the screen size.

### Testing
- The test client `tn5250drive` has a 27x132 mode.  With `IBM-3477-FC`,
  `IBM-3477-FG` or `IBM-3180-2` it takes Clear Unit Alternate onto a 27x132
  screen.  A 24x80 type refuses the command and counts it.  The new gate
  `wide_listing_regression` (r5) lists a library on W2, a 3180 Model 2, at
  27x132.  W3, an `IBM-3179-2`, runs the same listing, and the gate checks that
  the operator is told.
