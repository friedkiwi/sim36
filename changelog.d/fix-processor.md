### Fixes

- SVC 50 no longer reports a control storage transient as done when it did not run: a transient with no body, an error-stub entry, an identifier above 40, or a body that refuses the request (including an unresolvable parameter address) now stops the machine with a reason that names the transient, its inline parameters and its XR1/XR2 blocks. SVC 18 does the same for a queued transient.
- Every control storage transient call SSP 7.5 makes during IPL, sign-on, CNFIGSSP, the regression gates and STARTREK now has an explicit body, so the strict SVC 50 refusal stops only on a shape nothing has modelled:
  - Transient 0E answers #MSTR's two trace-status requests (A6 and 66) with "no trace active", clearing exactly the bytes and bits the caller reads back.
  - Transient 0A operation 00 writes the current date at TRB+8..+13 for a privileged caller, as the native routine does before it dispatches. An unprivileged caller is refused.
  - Transient 0A operation 20 accepts the type-4 timer shapes 84 nn (#CCJS, #CPSC), with the immediate task post, and 44 nn ($FRE0). The interval is in seconds. For 44, the caller waits until expiry posts it with 04.
  - Transient 0A operation 38 cancels a timer of any key, so it covers #CPSC's 08 02 as well as #CPTC's 08 01.
  - Transient 3F returns WR4 = 0000 without touching its blocks. That is the native routine's exit for a unit with no native device object.
- A transient 37 operation 04 whose block is not a packed date and time is now refused instead of declined silently.
- A storage reference outside main storage made by the control storage processor while servicing an SVC or XFER now stops the machine with a machine check naming the call, instead of being discarded at the next instruction.
- Add Zoned Decimal and Subtract Zoned Decimal are exact for every operand length the Q-byte encodes (up to 31 and 16 digits); operands of 19 digits or more no longer overflow the host integer arithmetic. Edit's status byte no longer depends on that arithmetic either.
- Loading a private-core module checks the whole private core against the end of main storage before clearing it, so a corrupt program-block page count can no longer write past guest storage.
- A ready list (system queue 40) whose chain runs outside storage or never ends is now a machine check that stops the machine, instead of a task post or wait silently leaving the task off or on the list.

### Changes

- The main storage processor no longer formats every instruction's text when instruction tracing is off, decodes into a fixed buffer instead of allocating, dispatches on the operation instead of comparing mnemonic strings, and resolves the issuing member of an SVC only while tracing or where the call records it. A tight instruction loop runs roughly two and a half times faster; trace output is unchanged.
- Trace and diagnostic messages describe the emulator's behaviour instead of naming a retired development tool.
