### Features
- `show comm` marks the control-point name of a snusnu line `(autodetected)` when it came from the System/36's XID3. A name set with `snusnu-cp` has no label.

### Changes
- **A snusnu line calls `SNUSNU.PING` unless told otherwise.** `snusnu-partner` now defaults to the concentrator's APING service, and `default` returns to it. A line configured without a partner used to answer calls only; if the System/36 is its primary station it now calls `SNUSNU.PING`, and is busy to other callers meanwhile. `set line<n> snusnu-partner none` keeps a line that only answers, and `save config` now saves it. Secondary stations are unaffected ([docs/snusnu-link.md](docs/snusnu-link.md)).
- The documentation says what `SNUSNU.SVC`, snusnu's network node server, does for a System/36.
