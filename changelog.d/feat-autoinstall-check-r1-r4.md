### Changes

- `autoinstall r1` to `r4 --check` now use the licensed programs each release installs, as they did only on `r5`, `r5.1` and `51` before:
  - all four: SEU enters an RPG II member in a new library SIM36CHK, RPGC compiles it and OCL loads and runs it, and SDA starts;
  - `r3` also: SEU enters a COBOL member, COBOLC compiles it without diagnostics and it runs; Query/36 (`QRY`), IDDU (`IDDUDFN`) and DisplayWrite/36 (`TEXTDOC`) start;
  - `r4` also: IDDU (`IDDUDFN`) starts.
  - The forms come from each release's own panels: SEU has no COBOL member type before R5, so the COBOL member is source (S) saved with subtype 33 (COB); the IDDU and DW/36 menus are help menus, so the checks start the procedures behind them.

### Testing

- Ran `autoinstall r1`, `r2`, `r3` and `r4 --offline --yes --check`, end to end.
- A unit test pins the commands each release's checks type.
