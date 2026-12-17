### Fixes

- On a System/36 (5360, 5362, 5363, 5364) a diskette change now makes the drive not ready until SSP recalibrates it, the way the diskette attachment's 'diskette ready' latch works. SSP learns of the change from that and reads the new volume label. Before, SSP kept the previous diskette's label: the R3 communications install asked for `COMMBASE` and then rejected the right diskette with SYS-1493 ("Volume ID PPOLPD is not equal to PACK param"). The Advanced/36 keeps its record 3 stamp check.
- A seek with a CHRNX cylinder byte of FF is a recalibrate and completes; it was refused as a cylinder past the end of the volume.
- A call through SVC 10 now hands the called module the caller's ARR and PSR, as the Advanced/36 supervisor does by copying the caller's request block. R3's `ENABLE` of an APPC subsystem stopped with a program check at IAR 0000 in `#IANZ`, which returns through the ARR it is entered with; it now opens the line.

### Testing

- New doctest for the not-ready latch after a diskette change, and new gate `call_transfer_registers` for the registers an SVC 10 callee inherits.
