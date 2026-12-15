### Fixes

- Windows paths now survive the monitor command line: a backslash outside quotes escapes only a backslash, a quote, `;` or whitespace and is kept before any other character, so `snapshot load C:\Users\op\a.snap`, `tape load`, `diskette insert`, `attach`, `do` and `panic` receive the path as typed. Inside double quotes a backslash escapes only `\` and `"`, as `save config` writes them; inside single quotes nothing is special, which keeps UNC paths such as `'\\server\share\a.img'` intact. `help` now prints these rules.
- Bad numeric arguments to monitor commands (`dump`, `set`, `sector`, `diskread`, `poke`, `patch`, `step`, `watch`, `xferid`, `ace`, `iob`, the task and work station diagnostics) are refused with a message that names the argument and the range it accepts, for example `iar value '10000' is not a hexadecimal number from 0 to FFFF`, instead of messages such as "Could not find any recognizable digits." or "Value was either too large or too small for an Int32.".
- `sector` past the end of the volume now says `sector N is outside the volume: sectors run from 0 to M`; an over-long diskette record write and a fixed-disk volume too large for low storage are reported in one plain sentence each instead of with "Parameter name: … Actual value was …" lines.
- `set psr` now says when the hardware's PSR rules change the loaded value: exactly one of bits 5, 6 and 7 (high, low, equal) stays on, so `set psr 03` reports `psr = 0001 (03 loaded as 01: bit 7 (equal) on forces bits 5 (high) and 6 (low) off)` instead of silently reading back 01.

### Changes

- `set` refuses values wider than the register: the PSR and the PACT prefixes (`pxr1`, `pxr2`, `pdir`, `piar`) take 0 to FF, the other registers 0 to FFFF.
- `patch` with a missing operand says which one (`patch mem: missing value`).
