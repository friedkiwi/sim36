### Fixes
- `type console` on the microcode 5362 types the characters in upper shift (`+`, `#`, `?` and the rest of the US digit row), which CNFIGSSP needs.
- The microcode 5362's diskette controller honours the read command's skip flag. Without it SSP hung when it looked for a file on some diskettes, such as the one CNFIGSSP needs for the communications feature.
