### Fixes
- A client that picked a display station SSP was never configured with (for example 0.2 on a volume whose SSP
  configuration has only W1 and a printer) used to be left frozen on the multiplexer's selector screen with the
  keyboard locked, because the guest builds no terminal unit block for that address and so never writes to it.
  Once IPL has built the work-station topology, the client is now shown a panel saying the station is not
  configured in SSP and naming the display stations that are, and the monitor prints the same, once per client.
