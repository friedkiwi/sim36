### Fixes
- `autoinstall r1` without `--check` no longer stops at its last steps with a storage protection check. Sys Req on an
  idle console now opens console mode at once on every release; it used to do nothing until the next key, and on
  Release 1 it ended the machine.

### Testing
- The nightly run also installs Releases 1 and 2 without `--check`, the way a user does.
- The STOP SYSTEM part of `compress_condense_regression` waits for console mode before it types the command.
