### Changes
- `start`, `step` and `ipl`, the machine's power-on reset, its trace and dump describers and its main-storage backing size now go through the control processor's own contract instead of the native model's, so a control processor of another kind can run a machine without falling back to native-only paths. The machine's media layer now also owns the fixed-disk volume and the station host backends the machine creates. Nothing the guest or the operator sees changes on the native model.
- On a control processor other than the native model, the panic dump writes its generic sections (main storage, registers, check history, device state, media, stations) and one line naming what it leaves out, and the monitor commands that issue a supervisor call themselves (`read disk0`, `read diskette0`, `write diskette0`, `test tape-svc`, `write`, `wsformat`, `call svc`, `call svc 04`) refuse by name before writing anything.

### Testing
- `tests/MediaSetTests.cpp` checks that an owned volume is the set's disk and that releasing the station backends leaves no attachment behind; `tests/ConfigTests.cpp` checks the backing size per control processor kind.
