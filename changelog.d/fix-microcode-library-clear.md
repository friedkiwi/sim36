### Fixes
- On the microcode CSP the SSP install wrote wrong data into library space that
  it should have cleared. CNFIGSSP then showed wrong work stations, and no
  system printer was assigned. A disk installed on the microcode CSP before this
  fix keeps the wrong data: install SSP again.
