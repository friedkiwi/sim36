### Fixes

- Installing licensed programs from several diskettes no longer stops at the second diskette with `SYS-2176 Diskette drive is not ready` that no retry clears. After a diskette change, the drive reported "diskette changed" on every request, so SSP could not continue with the new diskette. Now only the first request after a change reports it, as on the Advanced/36, and SSP retries on the new diskette by itself. CNFIGSSP now installs the utilities and RPG II from the SSP 5.1 media.

### Changes

- `docs/installing-ssp-5.1.md` now covers installing DFU, WSU, SEU, SDA and RPG II with CNFIGSSP, and compiling and running an RPG II program.

### Testing

- The `ssp51_install` media gate continues after `CATALOG`. It installs the utilities and RPG II, IPLs again, and compiles and runs an RPG II program that prints `HELLO`. It now also needs `S36UTIL1.IMD`, `S36UTIL2.IMD` and `S36RPGII.IMD` from the archive. The gate's output appears as it runs, with the elapsed time of each step, so a stall shows where it stopped.
