### Fixes
- Bit 0 of the program mode register now disables task dispatching when it is
  on, as the System/36 Functions Reference says. SIM/36 had it the other way
  round, so another task could take over in the middle of a section that SSP
  had protected. Each task now also keeps its own setting while another task
  runs.

### Changes
- Checkpoints saved by earlier builds cannot be restored, because the saved
  program mode register now means something different.
