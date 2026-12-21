### Fixes
- When an SDLC primary station becomes inoperative while a write is outstanding, the write now ends with the timeout
  (21) and no timeout read follows, as on an Advanced/36.  SIM/36 used to post the timeout read as well, and to end the
  write that found the circuit gone with 42.  A station that goes inoperative with no write pending still posts the
  timeout read.

### Testing
- Unit tests for a primary's station inop with writes pending and with none.
