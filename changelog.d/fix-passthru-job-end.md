### Fixes
- After a display station pass-through session ended, the next command typed
  on that display was refused with `SYS-5538`, and the display kept running
  the pass-through program.  SSP's pass-through program registers a task
  termination exit, #WPAS, that takes the display out of pass-through mode,
  and SIM/36 ended the task without running it.  Task termination now saves
  the task's registers in the exit block and transfers to the exit program,
  as the Advanced/36 does.  When the exit program ends the task again, the
  block is freed and the task ends normally.

### Testing
- Unit tests cover an armed termination exit, a disarmed exit block being
  freed, an exit limited to abnormal termination, and a task that ends again
  inside its running exit.
