### Fixes

- Tape image writes now go straight to the `.tap` file, and folder tapes are saved when the emulator quits, resets or loads a snapshot, so a guest's tape writes are no longer lost when the cartridge was never unloaded.
- Tape media the host will not let SIM/36 write is mounted read-only with a note, and the guest sees a write-protected cartridge instead of writes that fail later.
- A host read or write failure under the tape drive now completes the guest's request with a device error instead of stopping the emulator with the request half done.
- Saving a folder tape no longer deletes every `.dat` file in the folder first: new blobs and the manifest are written under new names, the manifest is swapped in atomically, and only blobs the old manifest named are removed afterwards.
- SIMH images written without the odd-length pad byte now mount, data after an end-of-medium marker is ignored, half gaps are skipped, and a record carrying the SIMH error flag reaches the guest as a data check with the tape left on the bad block rather than as a tape mark.
- Folder-tape manifests with block counts that do not fit an integer, or that the blob cannot hold, are refused before anything is allocated for them.
- Folder-tape blob paths containing `:` or a symbolic link in any component are refused, by both the simulator and `tools/tape-folder.py`.
- A folder tape whose last file was written without a closing tape mark no longer gains a tape mark when it is mounted again.
- A tape write that the medium does not complete is no longer reported to the guest as successful.

### Changes

- AWSTAPE `.aws` images are supported alongside SIMH `.tap`; the file name decides the framing.
- A missing tape path is refused instead of silently created as a blank tape; `tape load <path> new` and `attach tape0 <path> new` create one deliberately.
