### Features
- SSP's communications requests (SVC 44) are now answered by an SDLC line model taken from the Advanced/36's own
  line tasks. Line open, enable, open station, XID, SNRM, TEST, write, disconnect and terminate complete with the
  statuses a real line gives, and incoming traffic arrives in read blocks posted to the owning task.
- Every machine has communications line 1 by default, with nothing connected. It behaves as a line whose modem has
  no partner: `ENABLE` succeeds, and XID, SNRM and TEST time out after the IOP's retries (24 seconds).
- A line open now runs the SSP module `#CARW` first, as the Advanced/36 does, which files the line's descriptor on
  system queue 5F. Without it the APPC line task ended abnormally (MIC 8469), and `ENABLE` never enabled the line;
  now it enables the line and the subsystem shows as enabled.
  `set line1 none` removes the line. `show config`, `save config` and snapshots include the default line.
- A line with a snusnu attachment connects when SSP opens it (the first step of `ENABLE`) and disconnects when SSP
  detaches it. XIDs, TEST, link activation, PIUs and disconnects
  travel over the link, so the System/36 can reach partners on the snusnu network.
- New `comm` monitor command: shows each line's state, read blocks, pending requests and link counters.

### Changes
- Lines configured with `set line<n>` replace the volume's own line definitions, and a machine with no lines
  removes them.
- Snapshots are now version 36 and carry the lines' state; earlier snapshots are refused.
- New trace classes: `comm` (alias `svc44`), `comm-data`, `snusnu` and `snusnu-frames`. The SVC 44 trace moved
  from `disk` to `comm`.
- The console shows a line opening, the link going up or down, and refused connections, including the TLS
  library's message. Each is printed once per change, and repeats are summarised at most once a minute. The router
  token is never printed.

### Testing
- Unit tests for block decoding, the nothing-connected outcomes, the snusnu mapping through the in-process fake
  link, snapshot round trips, rate-limited messages and token redaction in the trace.
- `comm_enable` volume gate: on the default line, `STATUS COMM` shows the line, `ENABLE` opens it through `#CARW`,
  enables it as a secondary station, and `STATUS SUBSYS` shows the subsystem enabled and not communicating.
- Unit tests for the `#CARW` parameter block, its results and the line open's protocol byte.
