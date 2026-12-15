### Fixes

- SVC 50 no longer reports a control storage transient as done when it did not run: a transient with no body, an error-stub entry, an identifier above 40, or a body that refuses the request (including an unresolvable parameter address) now stops the machine with a reason that names the transient, its inline parameters and its XR1/XR2 blocks. SVC 18 does the same for a queued transient. The SSP 7.5 IPL calls transient 0E, which has no body yet, so an IPL now stops there with that reason instead of continuing on an unanswered parameter block.
- A storage reference outside main storage made by the control storage processor while servicing an SVC or XFER now stops the machine with a machine check naming the call, instead of being discarded at the next instruction.
- Add Zoned Decimal and Subtract Zoned Decimal are exact for every operand length the Q-byte encodes (up to 31 and 16 digits); operands of 19 digits or more no longer overflow the host integer arithmetic. Edit's status byte no longer depends on that arithmetic either.
- Loading a private-core module checks the whole private core against the end of main storage before clearing it, so a corrupt program-block page count can no longer write past guest storage.
- A ready list (system queue 40) whose chain runs outside storage or never ends is now a machine check that stops the machine, instead of a task post or wait silently leaving the task off or on the list.

### Changes

- The main storage processor no longer formats every instruction's text when instruction tracing is off, decodes into a fixed buffer instead of allocating, dispatches on the operation instead of comparing mnemonic strings, and resolves the issuing member of an SVC only while tracing or where the call records it. A tight instruction loop runs roughly two and a half times faster; trace output is unchanged.
- Trace and diagnostic messages describe the emulator's behaviour instead of naming a retired development tool.
