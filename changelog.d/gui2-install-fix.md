### Fixes
- A Windows program built with MinGW creates new disk and diskette images and
  exports print jobs again; both ended with "Invalid argument".

### Testing
- The host-boundary gate refuses the exclusive "x" mode of `fopen`, which the
  C runtime of a MinGW build does not have.
