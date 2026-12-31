### Features
- `autoinstall r5.1-csp` installs SSP 5.1 on a 5362 that runs IBM's own CSP
  microcode: it runs the customer setup, reloads SSP from the 8-inch
  diskettes, adds the licensed programs and stops SSP. It needs a 60M or 120M disk. `autoinstall list`
  also shows `r2-csp` to `r5-csp`, which are blocked until their installation
  is confirmed.

### Testing
- The autoinstall workflow installs the `-csp` releases too, one of them on
  pull requests, and the new gate `autoinstall_csp_offline` installs `r5.1-csp`
  from a local copy of the media and IPLs it again in a new process.
