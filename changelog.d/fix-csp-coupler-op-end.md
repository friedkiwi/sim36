### Fixes
- With `set machine csp-type microcode`, the machine could stop with SRC 1C01
  while a display was being updated, most likely with several displays busy at
  once. The work station controller's answer was signalled to the system twice
  when the controller was held up by other displays.
