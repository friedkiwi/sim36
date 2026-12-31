### Fixes
- `autoinstall` no longer waits in vain for SYS-5677 at the end when a job is still ending during STOP SYSTEM. It now
  presses Enter when the console's message-waiting indicator is on, not at a fixed moment.
