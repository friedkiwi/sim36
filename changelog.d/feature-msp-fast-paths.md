### Changes
- The main storage processor runs faster, on both control storage processors:
  compiles, program runs and sorts take less host time. Nothing the guest sees
  changes.

### Testing
- New unit tests run every storage instruction of the main storage processor
  with its operands as whole fields and byte by byte, and compare the results.
