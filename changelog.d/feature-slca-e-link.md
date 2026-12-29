### Fixes
- `type console` on the microcode 5362 types the characters in upper shift (`+`, `#`, `?` and the rest of the US digit row), which CNFIGSSP needs.
- The microcode 5362's diskette controller honours the read command's skip flag. Without it SSP hung when it looked for a file on some diskettes, such as the one CNFIGSSP needs for the communications feature.
- **5362: SSP features install.** A disk search over more than 255 sectors told SSP a place twice as far into the directory as the one it had found, so installing the communications feature put modules out of order and stopped with SYS-0334. Libraries changed that way on the microcode 5362 by an earlier version stay out of order; install SSP again.
