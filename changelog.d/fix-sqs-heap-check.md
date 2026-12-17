### Fixes

- Long SSP jobs ran several times slower than they should: after every system queue space assign and free, the emulator re-checked the whole heap and copied its ownership journal. It now checks only what the operation changed when the heap was consistent before it, and falls back to the full check otherwise, so the invariant history is the same. Installing SSP 5.1 with all its licensed programs went from about 36 minutes to about 5.

### Testing

- A randomized test runs thousands of assigns, partial frees and frees and checks that the per-operation check and the full check agree, including on a bad free.
