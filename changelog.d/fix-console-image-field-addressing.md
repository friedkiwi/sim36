### Fixes
- Reconnecting a TN5250 client to the console (W1) through the multiplexer, or returning from Help on the console,
  could leave a strict 5250 client such as em34xx with a garbled screen: labels missing and every input field packed
  against the one before it, so typed input reached the wrong field (SIGN ON answered SYS-5520 Invalid user ID).
  The console's screen image now addresses every field and every run of text with its own Set Buffer Address, as the
  guest's own panels do, instead of running the whole screen straight through each Start of Field.
