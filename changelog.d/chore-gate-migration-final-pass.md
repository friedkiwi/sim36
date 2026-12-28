### Build
- The SonarQube workflow runs the gates that still need the licensed SSP 7.5 volume (`ctest -L volume -LE autoinstall`) in a separate job, on pushes to main only. The main coverage job runs on autoinstall volumes alone. The licensed job prints no test output, deletes the image when it ends and hands over only its line counts, which are merged into the coverage report before the scan.

### Testing
- The end-to-end gates no longer send `end <printer>`: they rely on the printer ending each job when SSP's spool writer runs out of files.
- The unit tests that read back a trace (comm lines, MLCA, snusnu, diskette and microcode) now share `tests/TraceFile.h`. The tracer writes through a write-only stream and the test reads the file back through a separate one. Reading back through the same stream lost later lines on macOS.
- `docs/autoinstall.md`, "Volume gates", lists every gate with the releases it runs on, the `r5p` variant, the sign-on and content helpers, the end-to-end tiers, the nightly workflow, and the gates that still need the licensed volume, with the reason for each.
- `list_all_regression` lists on W2 again, now through a 27x132 client (`IBM-3477-FC`), instead of on the console.
