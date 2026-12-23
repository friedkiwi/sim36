### Features
- The microcode CSP (`set machine csp-type microcode`) gets the monitor's
  debugging tools through the verbs the MSP already has, with a leading `cs`
  for control storage: `dis cs`, `dump cs`, `poke cs`, `findmem cs`,
  `watch cs`, `break cs`, `savemain cs` and `loadfile cs`, in 16-bit words.
  A control storage breakpoint stops the CSP before the instruction, and
  `step` and `start` go on past it; a control storage watchpoint reports
  each store and runs on, as `watch` does. `show csp` now shows the
  levels, the local storage registers, the interrupt requests and enables
  and the error bytes, and `set csp lsr<nn>|mar|bar <hex>` changes them.
  On the native CSP the `cs` forms refuse with a message that says why.
- `watch list` lists the watchpoints, as `help` already said it did.
- Completion of `set machine csp-type` offers `microcode`.

### Fixes
- On the microcode CSP an MSP breakpoint now stops the machine; before, the
  MSP stopped and the microcode ran on. `start` no longer starts the MSP
  itself on the microcode CSP: the microcode does. `stop` there reports the
  CSP's state.
- `savemain` resolves a relative path against the command file's folder,
  as `loadfile` and `snapshot` do. `watch off` ignores case.
