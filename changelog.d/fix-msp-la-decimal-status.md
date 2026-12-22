### Fixes
- Three main storage processor instructions now follow the System/36 Functions
  Reference: `LA` with a Q-byte of 00 loads XR2 instead of nothing; `AZ`, `SZ`
  and `ZAZ` leave decimal overflow on until a program tests it; and a decimal
  sum that is zero as stored, such as 999 + 1 in three digits, reports Equal.
