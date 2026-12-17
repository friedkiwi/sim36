### Changes

- A partner's XID3 that arrives over a snusnu link now carries link fields for the System/36's SDLC line: the ABM bit is cleared, the partner's maximum BTU is capped at the largest information field the concentrator carries (at most 16384), and its I-frame window is capped at 7 (modulo 8). An XID3 from an LLC2 partner, such as an IBM i behind a snusnu router, no longer tells SSP the line is in ABM or that it may run modulo 128. An XID3 from another System/36 is unchanged. See docs/snusnu-link.md.
- The routes the System/36 publishes to the concentrator are marked native-only, so a snusnu router opens a native circuit to it (an LLC guest dialing the System/36 gets its link on one native circuit) instead of a session-profile circuit that SIM/36 refuses.

### Build

- The vendored snusnu protocol definitions are updated to snusnu `5b2fa8a`, which adds `RouteExport.native_only`.

### Testing

- Unit tests check that every published route is native-only, that an ABM XID3 with a large BTU and window reaches the line with ABM cleared and both clamped, and that a System/36 XID3 crosses byte for byte.
