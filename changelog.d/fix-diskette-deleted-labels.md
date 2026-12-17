### Fixes

- CNFIGSSP no longer refuses the Release 1 and Release 2 program diskettes with `SYS-2038 Incorrect diskette vol label for this system`. SSP's own volume 9 was refused the same way. A deleted label on the label cylinder carries a deleted-data address mark, and the read data command (D1) does not read a record with that mark (SA21-9243-4 8-8). The drive returned those records as data. On the R1 and R2 diskettes, head 1 of cylinder 0 is all deleted labels. The second half of each 256-byte record holds the duplicator's leftover bytes. SSP took those bytes for a foreign label. Now D1 on the label cylinder stops at a record that carries the mark. It completes 44, end of track, with the next address and residual that the Advanced/36's driver posts. A flat image has no address marks, so on 8-inch media the record's leading `D` stands for the mark. On every 8-inch label cylinder in the ImageDisk captures of the releases, the two agree. 5.25-inch captures record their deleted labels without the mark, and the drive reads those as before.

### Changes

- `autoinstall r1` installs additional help text, DFU, WSU, SEU, SDA and RPG II. Its extended SSP feature is skipped for the same reason as R2's features (below).
- `autoinstall r2` installs RPG II. Several programs are skipped, each with its reason. These are the additional help text, the utilities and the two feature diskettes. SSP does not see the diskette change when a data set runs on onto the next SSP diskette (SYS-1486), or when the feature diskette goes in (SYS-1493, then SYS-1494). R3 and R4 show the same with their program diskettes.
- R1 and R2 do not stop for the IPL after CNFIGSSP. They show "IPL from disk" and return to the MAIN menu, so `autoinstall` IPLs from there.
- Release 1 and 2 BLDLIBR ask whether to install the SEU format source members. `autoinstall` answers Y. A release definition can now answer a question that a procedure writes into the rolling Input-Output display, but only while it is the last line written.

### Testing

- Unit tests cover D1 on deleted labels:
  - a head-0 deleted label ends the read 44 with the address of head 1;
  - a Release 2 head-1 record is never read as data;
  - a multi-record read stops at the first deleted label;
  - D2 still reads deleted records;
  - 5.25-inch media are unchanged.
- A step-engine test checks that a question in the rolling display is answered once.
