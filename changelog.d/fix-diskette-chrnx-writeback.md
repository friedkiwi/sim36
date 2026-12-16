### Fixes

- A diskette read, write or seek addressed by cylinder, head and record now reports the address of the next record back in the I/O block, as the Advanced/36's diskette driver does. SSP 5.1's `TOLIBR` builds each label read from that field, so it no longer asks for record 0 after the first `HDR1` and ends silently with nothing copied; it now walks the whole label track and copies the file from the product diskette.

### Testing

- Unit tests cover the next-record arithmetic for one- and two-sided media, the label cylinder and the data cylinders, and check that a read and a seek write back only the completion fields.
