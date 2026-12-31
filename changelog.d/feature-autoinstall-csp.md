### Features
- `autoinstall r5-csp` and `r5.1-csp` install SSP 5.0 and 5.1 on a 5362 that runs
  IBM's own CSP microcode: each runs the customer setup, reloads SSP from the 8-inch
  diskettes, adds the licensed programs and stops SSP. They
  need a 60M or 120M disk.
- `autoinstall list` shows only releases that install, and no longer has a
  status column.

### Testing
- The autoinstall workflow installs the `-csp` releases too, one of them on
  pull requests, and the new gate `autoinstall_csp_offline` installs `r5.1-csp`
  from a local copy of the media and IPLs it again in a new process.
