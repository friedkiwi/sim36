### Features
- The microcode CSP (`set machine csp-type microcode`) gets the monitor's
  debugging tools through the verbs the MSP already has, with a leading `cs`
  for control storage: `dis cs`, `dump cs`, `poke cs`, `findmem cs`,
  `watch cs`, `break cs`, `savemain cs` and `loadfile cs`, in 16-bit words.
  A control storage breakpoint stops the CSP before the instruction, a
  control storage watchpoint after the instruction that stores into the
  range; `step` and `start` go on past either. `show csp` now shows the
  levels, the local storage registers, the interrupt requests and enables
  and the error bytes, and `set csp lsr<nn>|mar|bar <hex>` changes them.
  On the native CSP the `cs` forms refuse with a message that says why.
- `watch list` lists the watchpoints, as `help` already said it did.

### Fixes
- On the microcode CSP an MSP breakpoint now stops the machine; before, the
  MSP stopped and the microcode ran on. `start` no longer starts the MSP
  itself on the microcode CSP: the microcode does.
