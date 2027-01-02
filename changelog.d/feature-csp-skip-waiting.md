### Features
- `wait idle` works on the microcode CSP. It answers once the guest has had
  nothing to do for 30 seconds of its own time, which takes well under a second.

### Changes
- The microcode CSP skips the loops in which it only waits. Guest timing is the
  same to the instruction, and checkpoints keep their format.
- An idle microcode machine no longer uses a whole processor. After 30 idle
  seconds of guest time it runs in real time, and its time of day no longer
  races ahead. A key, a client or a command is taken at once. `step` and
  `autoinstall` run at full speed as before.

### Testing
- Unit tests run a microcode CSP that skips its waiting loops in step with one
  that does not, with each kind of event at every place in the loop.
- `test/benchmark.py` lets the microcode CSP come to rest before its `idle` step.
