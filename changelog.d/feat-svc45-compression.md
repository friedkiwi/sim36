### Features
- SVC 45, diskette data compression, is now modelled from the Advanced/36's own implementation. SSP can restore
  compressed diskette files to the disk and save disk files to diskette compressed. Before this, SIM/36 declined the
  request, and installing IDDU from the SSP 5.1 diskettes stopped in `RESTFLDR #USERDCT` with SYS-9101.
- `docs/installing-ssp-5.1.md` has a new section on installing IDDU.

### Changes
- Snapshots are now version 37. They carry the state of an SVC 45 request that is waiting for the next diskette
  sector. Earlier snapshots are refused.
- The `disk` trace shows each SVC 45 request, the diskette and disk requests it makes, and its completion code.

### Testing
- Unit tests for the compressed record format, built from the decoded rules: literals, blank runs and repeats, the
  63-byte limit near the end of a piece, the 01 record, many-piece round trips, a record that continues on the next
  request, the leading sector, end of volume, the completion codes and the snapshot state.
- The `ssp51_install` gate now also installs IDDU with a second CNFIGSSP pass and runs it after the IPL.
