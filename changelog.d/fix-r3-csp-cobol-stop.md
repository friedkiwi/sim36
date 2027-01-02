### Fixes
- Microcode CSP: the interrupt levels have IBM's order, level 1 first and
  level 5, the supervisor calls, last. It was the reverse. A supervisor call
  that came in the middle of the timer's handler could make the handler change
  a byte of an unrelated program. On r3-csp the COBOL compiler then stopped,
  rarely, with SRC 0083.

### Testing
- The order of all pairs of the microcode CSP's interrupt levels, and a
  supervisor call that comes while the timer's handler reads a pointer.
