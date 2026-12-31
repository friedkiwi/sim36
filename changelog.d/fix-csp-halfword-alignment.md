### Fixes
- BASIC programs run on the microcode CSP (`set machine csp-type microcode`).
  Before, even a one-line program could stop the machine at `RUN` with
  SRC 0090.
