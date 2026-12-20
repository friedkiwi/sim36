### Fixes
- On the System/36 models (5360, 5362, 5363, 5364; SSP R1 to 5.1), a privileged
  SVC from a task that is not privileged now ends the task with error 06, as the
  CSP microcode does, rather than being serviced. SVC 50 stays open to any task,
  but a request from an unprivileged task now gets error 37 (MIC 0055) unless it
  is for transient 0A.
- On the System/36 models, SVC 53 is now refused as an invalid R byte, as it is
  in every microcode release.
- On the System/36 models, every device SVC now starts its action control element
  with the microcode's event type (40: 8000, 41: 4000, 42: 2000, 43: 1000,
  44: 0800, 46: 0200; zero for the others), or with WR6 when Q bit 5 is on.
  Before, only 42, 43 and 44 were typed, and only 44 took WR6.

### Changes
- On the System/36 models, the SVC dispatch class shown in traces and by the
  monitor follows the microcode's table: SVC 09 is overlapped, 0F and 3F are
  immediate. The Advanced/36 keeps its own classes and none of its behaviour changes.
- On the System/36 models, an SVC 0F direct-area word outside the modelled area
  now stops with a message saying the control storage there is not modelled. The
  old message named an Advanced/36 error.

### Testing
- Unit tests for the System/36 SVC table (privilege, validity, class and device
  event types), with the Advanced/36 behaviour pinned beside it.
