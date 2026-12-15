### Fixes

- A post from a device, a timer or a monitor command no longer reloads the current task's registers from its request block. Five post functions (device present, work station present, router element, native SSP call, job-task wake) did so unconditionally. When the target was not dispatched, a task that was still running was rewound to its last supervisor call and repeated work it had already done.
- A dispatch while the machine is stopped for a reason other than the idle wait (for example `stop`, or a monitor command issued while stopped) now saves the outgoing task's registers before it switches. Before, it switched without saving them, and that task later resumed from stale registers.
- A monitor command that issues a supervisor call while the machine is parked at its idle wait (`wswrite`, `wsread`, the media commands) no longer overwrites the parked task's saved registers with the monitor's arguments. The arguments pass through the parked task's request block only for the length of the call, and its saved registers are put back afterwards.
- `step` on a machine parked at its idle wait no longer runs registers that belong to no task. Like `start`, it resumes only when host work dispatches a task.

### Changes

- The control storage processor now tracks which task owns the main storage processor's registers: none (the idle park), a running task, or a task whose registers are saved in its request block while the control processor works for it. Registers move only at a supervisor call's entry and exit, at the host driver's preemption point, on resume from the idle park and before the monitor resumes the guest. A post readies its task and leaves the switch to the next of these points.
- Reloading registers over a running task, or saving them into any request block but the running task's, is now a control processor machine check. The stop reason begins `machine check: register ownership:` and names the call site.
- New gate `register_ownership` (label `gate`): it fails if any code outside the register-owner code moves registers between the main storage processor and a request block. `register_ownership_self_test` proves the gate catches such a call.
- Snapshot files are now version 26. Besides the images of displaced system transients, they record the register owner and any dispatch still pending at a host boundary, in place of the idle-wait latch. Version 25 files are refused.
