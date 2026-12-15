### Fixes

- A TN5250 client's negative response, Cancel Invite acknowledgement, Test Request or Help-in-error record no longer replaces a keystroke the guest has not read yet, and a negative response is no longer mistaken for a keystroke; only Put/Get or No-op records carrying a cursor and AID are input.
- A console Save Screen now completes whether or not a TN5250 client mirrors the console, and no longer hangs when that client disconnects during the save: the console answers it from its own display.
- A client attaching to the console mid-session receives one image of the current screen, unlocked only when the guest has a read outstanding, instead of a replay of the last 64 records, and live output can no longer interleave with that image.
- A client that stops reading can no longer block the emulator: writes give up after 5 seconds and close that session. TCP keepalive is enabled on client connections.
- A connection that does not finish Telnet negotiation within 30 seconds is dropped, and a new client may replace a station session that never finished negotiating instead of being refused.
- The guest loop no longer sleeps at every preemption point while a client is negotiating; it yields at most once every 5 milliseconds.
- Station listeners are re-pointed to the chassis before a machine is destroyed, and a listener thread can no longer reach a machine that is being torn down.
- Oversized client records and sub-negotiations close the session instead of growing without limit, socket waits use poll instead of select, and the station multiplexer accepts at most 32 clients on its selector menu at once.
- When a machine is reset, re-IPLed or released, attached displays are cleared with the keyboard locked, and keys typed on the old screen are discarded instead of reaching the next session.

### Changes

- On Windows, listeners use SO_EXCLUSIVEADDRUSE instead of SO_REUSEADDR, a failed WSAStartup is reported, and an access-denied or address-in-use bind names `netsh int ipv4 show excludedportrange protocol=tcp`.
- A listener that cannot bind is now an error in command files and piped input; at the interactive prompt it remains a warning.
