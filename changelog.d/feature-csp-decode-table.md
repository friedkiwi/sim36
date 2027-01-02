### Changes
- The microcode CSP runs faster: it looks instructions up in a table made once
  instead of decoding each one again, and prepares a trace record only while a
  trace, the history or a CSP event breakpoint is on.

### Testing
- A unit test compares the decode table with the decoder for all 65536
  instruction words.
