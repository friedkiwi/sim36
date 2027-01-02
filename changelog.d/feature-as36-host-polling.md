### Changes
- The `advanced36` control storage processor looks for keys, client
  connections, monitor commands and communications line events only when there
  are some, and no longer after every few instructions.  SSP's own work takes
  less processor time.

### Testing
- Unit tests for the flag that stands for these events: each terminal event
  raises it, none is lost when it arrives during a look, and a guest that only
  computes still takes keys, commands and `stop`.
- The SSP 7.5 gate and the sign-on helper read console lines that follow the
  prompt on the same line.
