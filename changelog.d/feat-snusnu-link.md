### Features
- Communications lines (`set line<n> sdlc`) can be carried by a snusnu SNA
  network concentrator:
  `set line<n> snusnu-token env:NAME|file:PATH` (the public concentrator by
  default, or `set line<n> snusnu <url>` for another), `snusnu-ca-file`,
  `snusnu-cp` and `snusnu-partner`.  The emulator acts as a
  small snusnu router for the System/36, publishes its CP and LU, and carries
  XIDs, link activation, PIUs and disconnects over circuits to other routers
  and to the concentrator's services.  The guest-side line model is not wired
  yet; see docs/snusnu-link.md.
- A router token typed with `set line<n> snusnu-token` is never shown, saved,
  snapshotted, put in a panic dump, logged or kept in the console history;
  `show config` and `save config` show only an `env:` or `file:` source.

### Changes
- A communications line's host side replaces its free-form backend setting:
  `set line<n> snusnu off` detaches the link and keeps the line, and
  `show devices` lists each line with what is connected to it.
- Checkpoint version 34: a communications line is saved as its number and
  protocol only; its snusnu settings and credential stay with the session.
  Earlier checkpoints are refused, as before.

### Build
- New dependencies: libcurl (WebSocket client; Schannel on Windows, OpenSSL
  with Apple trust evaluation on macOS, OpenSSL with the distribution's
  certificate store on Linux) and protobuf with its compiler.  The snusnu
  protocol definitions are vendored under `proto/snusnu`.
- The Windows static build may now depend on crypt32, secur32, iphlpapi and
  dbghelp (all part of Windows).
- `scripts/changelog.sh` accepts a `### Features` heading, listed first.

### Testing
- Unit tests for the snusnu wire encoding, the router protocol against a
  scripted concentrator (welcome, route snapshot, circuit open, XID, link
  ready, PIU, close), credit accounting, reconnect epochs, credential
  redaction and the in-process fake line.
- `snusnu_qa` gate: builds the snusnu QA concentrator, runs it on
  127.0.0.1:18081 and completes an APING with `SNUSNU.PING` through the
  real libcurl link, including after an idle spell; skipped without Go or a
  snusnu checkout.
