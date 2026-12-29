### Features
- **5362: a communications line over snusnu on the microcode CSP.** With `set machine csp-attachments slca-e` and line 1 configured (`set line1 snusnu ...`), IBM's own line microcode talks to the partner, as a primary or a secondary station; SIM/36 finds out which from what SSP does. While the line is open and the link is not down the machine runs in real time. Loading a snapshot ends a call, as a dropped line does ([docs/snusnu-link.md](docs/snusnu-link.md)).

### Fixes
- `type console` on the microcode 5362 types the characters in upper shift (`+`, `#`, `?` and the rest of the US digit row), which CNFIGSSP needs.
- The microcode 5362's diskette controller honours the read command's skip flag. Without it SSP hung when it looked for a file on some diskettes, such as the one CNFIGSSP needs for the communications feature.
- **5362: SSP features install.** A disk search over more than 255 sectors told SSP a place twice as far into the directory as the one it had found, so installing the communications feature put modules out of order and stopped with SYS-0334. Libraries changed that way on the microcode 5362 by an earlier version stay out of order; install SSP again.

### Testing
- New gate `slca_link_5362`: SSP on the microcode 5362 over a local QA concentrator, as primary and as secondary. It is skipped without its disk image (`SIM36_SLCA_DISK`).
