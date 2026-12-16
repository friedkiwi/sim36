### Features
- A communications line can be configured from the monitor: `set line1 sdlc` (lines 1 to 8, `set line<n> none`
  removes one) gives the machine a 2609 SDLC line, `show devices` lists it, and `save config` and snapshots keep
  it. SSP 7.5 sees the line: CNFIGSSP defines it without the "not defined by hardware" caution, `STATUS COMM` shows
  its hardware configuration, and `ENABLE` of an APPC subsystem on it gets past its configuration checks and opens
  the line. There is no line backend yet, so the open is refused and `ENABLE` reports a DLC open failure.

### Fixes
- On a volume whose own hardware table declares communications lines, SSP refused every line (`STATUS COMM`
  SYS-2196, `ENABLE` SYS-7914): the IPL now files each line's presence bits in low storage as the Advanced/36 does.
- A line-open request (SVC 44) that SIM/36 cannot serve was answered in a way SSP read as a successful open; it is
  now refused in the request's own result field.

### Changes
- Snapshots are now version 28; earlier snapshots are refused.
- The SVC 44 trace shows the decoded request block, its data, and the module that issued it.

### Testing
- Unit tests for the line's hardware record, the IPL's handling of it, configuration and snapshot round trips,
  and the SVC 44 refusal; a volume gate (`comm_line`) that configures line 1 and checks `STATUS COMM`.
