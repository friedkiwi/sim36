### Changes

- Communications lines work on a 5363 or 5364 (SSP 5.1, `autoinstall r5.1`). SSP 5.1 for those machines carries the same SDLC line modules as R5.1 on the 5360, byte for byte apart from the SVC opcode, so SIM/36 answers its SVC 44 requests with the same MLCA model: `ENABLE` of an APPC subsystem opens the line, and over a snusnu link the XID exchange and the SNRM/UA reach the guest as on a 5360. On SSP 5.1, line 1 must first be set with `SETCOMM 1,NONSWTCH,NOCLOCK` and an IPL (docs/snusnu-link.md).

### Testing

- New gate `mlca_enable_5364`: the `mlca_enable` sequence on an SSP 5.1 volume on a 5364 (`SIM36_MLCA_5364_VOLUME`); skipped without it. A unit test fixes which models answer the MLCA form.
