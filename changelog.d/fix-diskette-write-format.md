### Fixes

- After SSP wrote a data set to a diskette (`SAVE`, `FROMLIBR`), the next `TOLIBR`, `RESTORE` or `FROMLIBR` on that diskette stopped with `SYS-2038 Incorrect diskette vol label for this system`. SSP deletes the unused data-set labels with one write-control-record request (D6) whose count, 26, means "to the end of the track". The drive treated it as 27 records taken one after another from the buffer, so whatever followed the one deleted label in main storage was written over the rest of the label track, including the whole of head 1. The drive now writes that one label to every record from R to the end of the track and completes with 44, end of track, as the Advanced/36's diskette driver does.
- A request for one of the alternate cylinders 75 and 76 now completes without doing anything, and a 1024-byte request that runs past the last record of cylinder 74 completes with 42, end of volume, as the Advanced/36's driver does.
- `dsktwrite` now issues a plain write (D5) rather than a write-control-record request.
- Changing diskettes with `diskette eject` and `diskette insert` while SSP is running no longer leaves the drive failing every request. Before, the next job on the new diskette got "permanent error" until something recalibrated the drive, which SSP's `INIT` never does, so it stopped. The drive now handles a change the way the Advanced/36's driver does. Between jobs the request just runs on the new diskette. Within a job, SSP has written a stamp to label record 3, and the drive compares it with record 3 of the diskette now in the drive. The same diskette put back carries on. A different one gets completion 43 until the right diskette is back or the job ends.

### Changes

- The diskette drive formats. SSP's `INIT ...,FORMAT` and `INIT ...,FORMAT2` work on any diskette, blank or not. As in the Advanced/36's driver, the format request for the first data track formats the whole diskette. A format that changes the data-sector size rewrites the image in the new layout and resizes the file.
- A zero-filled image whose length matches a diskette layout (for example 1255168 bytes for an 8-inch 2D diskette, or 1258496 for a 5 1/4-inch one) mounts as an unformatted diskette. Reads and writes on it find no record until it is formatted.
- A one-sided Diskette 1 formatted with 512-byte sectors (8 sectors a track, the layout `INIT ...,FORMAT2` gives it) is recognised by its image length.

### Testing

- Unit tests cover the media-change stamp, the control-record write that caused SYS-2038, the format sequence for a blank diskette and for a change of sector size, one-sided formats, out-of-sequence format requests, the alternate cylinders and the end-of-volume test, and mounting unformatted images.
- A new volume gate, `diskette_round_trip`, has SSP 7.5 format a zero-filled 8-inch image with `INIT ...,FORMAT2`, write a library member and a disk file to it, and read both back with `TOLIBR` and `RESTORE`. The gate also changes to a second blank diskette and formats it. If `SIM36_DISKETTE` names an IBM-written diskette image, the gate repeats the round trip on a copy of it.
