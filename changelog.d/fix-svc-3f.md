### Fixes

- SVC 3F, which SSP Release 2's spool writer issues once after a print file is written, now completes and returns to the next instruction instead of stopping the machine with "SVC 3F is not an implemented R-byte". `CATALOG ALL,F1` on an SSP R2 volume runs to completion. The other R-bytes from 37 to 3E are still refused, and no other release issues SVC 3F.
