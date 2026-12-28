### Fixes
- Commands typed at the monitor while another command was still running (a long
  `save snapshot`, for example) now run in turn.  They used to pile up as extra
  lines in the prompt's edit line, and only the first of them ran, at the next
  Enter.
