### Fixes

- On the 5360 and 5362 models (SSP R3 to R5.1), `ENABLE` of an APPC subsystem now opens the communications line. SSP's line modules on these machines drive the multiline communications adapter (MLCA) themselves, with adapter commands the line model did not know, so the line stayed closed while `STATUS SUBSYS` said `Enabled`. The adapter's SDLC commands are now answered as a nonswitched modem with nothing behind it answers them: the enable completes, receives wait, `DISABLE` turns the line off, and `comm` shows the line's held IOBs.

### Features

- Over a snusnu link, a 5360 or 5362 line plays the primary station for the System/36: the partner's XID reaches SSP, SSP's XID3 answer goes back, the partner's link ready arrives as SNRM, and after SSP's UA the PIUs pass both ways. A primary System/36 over a link, and BSC, X.21, X.25 and autocall lines, are not modelled yet (their enable ends with a controller check).

### Changes

- `trace comm` decodes an MLCA request (`MLCA 80C0 (control) line 1 (+18=16) protocol +07=02 station +0C=01 ...`) and its completion; `comm-data` adds each frame. Snapshots are version 44 and older ones do not load.

### Testing

- Unit tests for the MLCA form with synthetic IOBs: enable and disable, held receives, the stop order, a primary's idle detect, controller checks, snapshots, and the SDLC frames a secondary exchanges over a fake link.
- New gate `mlca_enable` (label `media`): IPLs an R5 or R5.1 volume with communications configured (`SIM36_MLCA_VOLUME`), enables the APPC subsystem and, with the snusnu QA concentrator and the probe, checks XID, SNRM and UA over the link. `SNUSNU_QA_CONCENTRATOR` can name a prebuilt concentrator.
