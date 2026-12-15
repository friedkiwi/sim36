### Fixes
- Legacy INI definitions refuse out-of-range ports (a listen port of 70000 used
  to wrap to 4464), malformed numbers, and boolean typos such as `ture`, which
  used to read as "no"; `signon_router_key` must be hexadecimal and fit 24 bits.
- Number errors name the value instead of printing .NET runtime text such as
  "Input string was not in a correct format."
- Configuration errors and traces no longer point at documents that are not in
  the repository.

### Changes
- `sim36 --version` prints the version, which comes from `vcpkg.json` alone.

### Build
- Warnings are errors only with `SIM36_WARNINGS_AS_ERRORS=ON` (the presets and
  CI turn it on); `SIM36_SANITIZE` builds with sanitizers, and a
  `linux-sanitize` preset and CI job run ASan and UBSan.
- Python is needed only for the Python-driven gates, not to build.
- CI: job timeouts, cancelled superseded pull-request runs, documentation-only
  changes skip the builds, a vcpkg binary cache saved only from main, pinned
  action versions, read-only permissions, and macOS in the release.
- Release notes are gathered from `changelog.d/` fragments by
  `scripts/changelog.sh` into `CHANGELOG.md`.

### Testing
- The configuration surface is checked against golden transcripts
  (`test/config-transcripts.sh`) instead of the retired reference emulator; the
  other reference differentials became volume gates (`config_volume`,
  `volume_inspection`), a decoder unit test, or were retired where existing
  gates cover them.
- ctest labels `unit`, `gate`, `volume` and `media` select a tier (`ctest -L gate`).
- Gates that bind the default station ports share one resource lock; station
  drivers kill their emulators on any exit.
