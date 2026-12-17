### Changes

- `save config` writes only the settings that differ from a fresh session. A machine left at its defaults saves the single line `# all settings are at their defaults`. Replaying the file as a startup file, or with `do` in a fresh session, rebuilds the same definition. Model-dependent values are compared with what the saved model gives: a hosted model's host description is written only when it differs from the model's own. `attach` lines are always written; a `set disk0|diskette0|tape0` mode only when it is not the default.
- Stations are saved as changes to the default seven-station set: `set station default`, a `remove station` for each default station that is gone, then only the station settings that differ. A default station set writes no station lines.
- New command `set station default`: replaces the station set with the built-in seven stations.
- A storage size kept through `set machine model auto` now replays (as a model that takes it, the size, and `set machine model auto`) instead of failing the saved file.
- A snusnu line switched off with `set line<n> snusnu off` keeps its settings in the saved file.

### Fixes

- `set station 0.0 role printer` no longer crashes the monitor (the IPL still refuses a printer at 0.0).
- Copying a machine definition now keeps `set autoinstall cache`.

### Testing

- Unit tests per category, and a round-trip property test: random command sequences, rendered, replayed into a fresh session both as a startup file and interactively, give the same definition.
