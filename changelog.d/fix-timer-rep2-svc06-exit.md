### Fixes

- Timer transient 0A operation 40 now answers every representation the Advanced/36 time formatter handles: 2 (the time of day in 8.192 ms timer units as a binary fullword at TRB+4..+7), 4 (whole seconds since midnight as a binary fullword), and 1 and 8 (zoned HHMMSS). Before, only representation 8 worked and the machine stopped with "representation 2 is not implemented" when CNFIGICF saved an SNA/SDLC line member on SSP 7.5 or when the Release 5 disk IPL reached #MSRR.
