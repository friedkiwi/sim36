### Fixes
- The line type that SETCOMM sets now survives. Before, running a program
  with a large work space, such as Query/36, could reset line 1 to NONE.
  `STATUS COMM` then showed NONE, and `ENABLE` answered SYS-7914 "Line is not
  configured on the system". The cause: a program's swap area and SSP's own
  records could be given the same task work area sectors. SSP keeps its copy
  of the line configuration in those sectors, and clearing the swap area
  wiped it. Swap areas now come from the same task work area allocation as
  SSP's own requests, as on the real machine.

### Testing
- `autoinstall --check` on `r5.1` runs `STATUS COMM` after the licensed
  program checks and requires line 1 to still be NONSWITCHED.
- The `autoinstall_offline` gate IPLs the installed disk twice more when
  the release set a line type, runs Query/36, and requires `STATUS COMM` to
  show NONSWITCHED each time.
