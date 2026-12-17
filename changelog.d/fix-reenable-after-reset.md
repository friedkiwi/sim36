### Fixes

- On an Advanced/36, a communications line could be opened only once per IPL. After `DISABLE` (or after the subsystem ended because the partner dropped the connection, as a snusnu circuit reset does), the next `ENABLE` failed with `SYS-1916 DLC open failure 43`. The line's detach now runs SSP's `#CARW` again to release the line, as the real machine does, so `ENABLE` works again without an IPL.

### Changes

- Snapshots are now version 39, because they carry a line's `#CARW` descriptor and any release that is still running. Older snapshots are refused.

### Testing

- Unit tests for the `#CARW` release on detach: the release block, an open that waits for the release, a release that cannot be posted, re-enabling after the partner resets the circuit (with the fake link), and snapshots.
- `comm_enable` now disables the subsystem and enables it again, and checks that the line opens a second time.
