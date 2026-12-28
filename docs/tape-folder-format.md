# SIMH and AWSTAPE tapes and the legacy folder format

SIM/36 uses the SIMH `.tap` format for ordinary tape media, and also reads and
writes AWSTAPE `.aws` images. Either is mounted directly and supports reads,
writes, tape marks, forward and reverse spacing, overwrite-at-head semantics
and saved-position restore; no conversion step is required.

A directory selects the legacy folder backend.  A regular file is a
single-file image whose name decides the framing:

- **SIMH** (any name but `.aws`): four-byte little-endian record markers and
  trailers, one padding byte after an odd-length record, and a zero marker
  for a tape mark.  Images written without the padding byte are recognised
  and written back the same way.  `FFFFFFFF` (end of medium) is the logical
  end of the tape: anything after it is ignored and the next write replaces
  it.  Erase gaps (`FFFFFFFE`) and half gaps (`FFFEFFFF`) are skipped.  A
  record carrying the SIMH error flag (`80000000`) is read by the guest as a
  data check, with the tape left on the bad block.
- **AWSTAPE** (`.aws`, any case): every record is one or more chunks, each
  behind a six-byte header (u16 LE chunk length, u16 LE previous chunk
  length, flag byte 1, flag byte 2).  Flag `80` opens a record, `20` closes it
  and `40` is a tape mark.  There is no padding and no trailer; the end of the
  file is the end of data.

Writes to an image go straight to the file: the image is truncated at the
head and the new record appended, so stopping the emulator, or a host crash,
loses at most the block being written.  A blank file is a valid empty tape.

A missing path is refused unless a new tape is asked for, so a mistyped name
cannot silently become an empty tape.  `new` creates a blank image in the
form its name gives; `create tape0` writes a fresh labeled volume, creating the
file when it is missing.  A file (or folder) the host will not let SIM/36
write is mounted read-only, with a note saying so, and the guest sees a
write-protected cartridge.

```text
attach tape0 /media/save.tap rw
attach tape0 /media/scratch.aws new
attach tape0 /media/restore.tap ro
attach tape0 /media/blank.tap new
create tape0 /media/new.tap TEST01 SIM36
```

`create tape0` defaults to a single-file image for a missing path. To
deliberately create a legacy folder tape, create the directory first and give
that directory to `create tape0` with `--yes`.

Standard System/36 IPL tapes can be attached directly. For a cold reload onto
an empty disk, `ipl-source tape` makes the control processor require the first
labeled data set to be `#IPLBOOT`, copy the first 4 KB of its data to main
storage, and rewind. The same setting tells the running phase 1 to continue
the reload through SVC 46; `ipl-type attend` exposes the generation prompts.
Both the compact two-label IPL group
(`HDR1/HDR2`, data, `EOF1/EOF2`) used by real media and ordinary four-label
SSP datasets are accepted.

```text
set machine ipl-source tape
set machine ipl-type attend
attach disk0 /media/empty-system.img
attach tape0 /media/system-save.tap ro
ipl
```

There is one IPL-source selection because the control-processor bootstrap and
the source used by phase 1 are two stages of one physical panel operation. A
disk IPL reads phase 1 from fixed disk; diskette and tape IPL read the first
4 KB of `#IPLBOOT` from that removable medium and continue the reload there.

## Legacy folder tapes and `tape-folder.py`

The original representation stores a tape as a directory so its filemarks,
block boundaries, and labels remain inspectable outside the emulator. The
emulator and the standard-library-only
[`tools/tape-folder.py`](../tools/tape-folder.py) utility share format
identifier `s36-folder-tape`, version 1.

### Physical model

A folder contains `manifest.json` and one blob for each tape file:

```text
example-tape/
  manifest.json
  0001.dat
  0002.dat
```

A *tape file* is the run of blocks between two physical tape marks.  Every
entry in the manifest ends with one implicit tape mark.  Therefore an entry
with zero blocks represents a tape mark immediately after the preceding mark,
and two such entries represent consecutive marks.  The one exception is a
last tape file written without a closing mark: its entry carries
`"closed": false`, so the tape reads back exactly as written (blocks, then end
of data, with no mark).  Only the last entry may be open; `closed` is omitted
when it is true.  A standard-labeled dataset
normally occupies three tape files: header labels, data, and trailer labels.
The blank-volume initializer emits a VOL1 label file followed by an empty tape
file, giving the two consecutive tape marks required for a labeled empty tape.

Each blob is the exact concatenation of that tape file's blocks.  A uniform
file declares `blockLength` and `blockCount`; a variable file declares the
ordered `blockLengths` array and `blockCount`.  There are no host framing bytes
in a blob.  The manifest's `kind`, `recordFormat`, and `recordLength` fields are
descriptive.  The bytes and block-length declarations are authoritative.

Decoded `labels` are a checked convenience mirror.  Standard label records are
80-byte EBCDIC CP037 blocks.  Verification decodes their actual bytes and
requires the JSON mirror to match.  The tool authors only the verified VOL1
layout (identifier at 0, six-byte volume ID at 4, access byte at 10, and
14-byte owner at 37).  It deliberately does not offer HDR/EOF authoring while
the guest-specific fields needed by SSP remain under discovery.

### Common operations

Create and inspect a blank labeled volume:

```sh
tools/tape-folder.py init /tmp/tape --volume-id TEST01 --owner SIM36
tools/tape-folder.py verify /tmp/tape
tools/tape-folder.py list /tmp/tape
tools/tape-folder.py labels /tmp/tape
```

The inspection commands are read-only: they do not rewrite the manifest,
blobs, or modification times.  `verify` checks the format/version, exact
sequence order, portable relative blob paths (no `..`, no `:`, no symbolic
link in any component), missing and duplicate blobs, bounded positive block
lengths, block counts no larger than the blob, blob byte counts, VOL1/volume agreement, and
decoded label groups.  Orphan `.dat` files produce a warning; use
`--reject-orphans` to make them an error.

The simulator repeats the safety-critical checks when mounting: exact format
version, contiguous sequences, traversal-free blob paths with no `:` and no
symbolic link in any component, integer counts and lengths that fit an `int`,
block counts no larger than the blob, bounded block lengths, exact blob sizes,
an open (`"closed": false`) entry only at the end, and label mirrors matching
the actual EBCDIC bytes.  Malformed media is rejected at `attach tape0`, before
guest I/O can reach a truncated block.

When the simulator writes a folder tape (at unload, at teardown, and before
a snapshot archives it) it never deletes anything the manifest does not name.
A tape file whose blocks are an existing blob, unchanged, keeps that blob;
every other file is written to a blob name the current manifest does not use,
the new manifest is written under a temporary name and renamed over
`manifest.json`, and only then are the blobs the old manifest alone named
deleted.  A crash at any point leaves either the old tape or the new one, at
worst with a stray blob that `verify` reports as an orphan.  Rewritten blobs
may therefore carry names such as `0002-1.dat`.

Unpack, edit, and repack:

```sh
tools/tape-folder.py unpack /tmp/tape /tmp/tape-work
# Edit tape-work/tape.json and files/0001/block-000001.bin.
# Update that block's length and SHA-256 in tape.json after changing bytes.
tools/tape-folder.py pack /tmp/tape-work /tmp/repacked
tools/tape-folder.py verify /tmp/repacked
```

The editable `s36-tape-work` representation stores every block in its own
file.  The order of `files` is tape-file order and the order of `blocks` is
block order.  A no-op unpack/pack preserves the logical sequence of blocks and
marks exactly and produces canonical, deterministic blob names and JSON.

Extract one tape file, or every file, without discarding boundaries:

```sh
tools/tape-folder.py extract /tmp/tape /tmp/extract --file 2
tools/tape-folder.py extract /tmp/tape /tmp/extract-all --all
```

Each extracted file contains `block-NNNNNN.bin` files and a convenience
`joined.bin`; `extract.json` records lengths and checksums so callers need not
infer boundaries from the joined view.

Append fixed-length host text records to an unpacked workspace:

```sh
tools/tape-folder.py import-text /tmp/tape-work source.txt \
  --encoding utf-8 --record-length 96 --records-per-block 10
```

Line endings are removed, each line is converted strictly to EBCDIC CP037 and
padded with EBCDIC spaces, and records are grouped without changing their
fixed-column content.  An unrepresentable character or overlong record is an
error; the tool never truncates.  The workspace replacement is atomic at the
directory level.

Author one native SSP `LIBRFILE` dataset in a blank labeled workspace:

```sh
tools/tape-folder.py add-s36-library /tmp/tape-work librfile.bin \
  --data-set-id DISCFILE --block-length 4096 --record-length 256 \
  --creation-date 26001 --expiration-date 99365
```

This writes the four-record HDR1/HDR2/UHL1/UHL2 group, blocks the supplied
binary stream without changing its 256-byte records, writes the matching
EOF1/EOF2/UTL1/UTL2 group, and preserves the terminal mark.  Its field layout
is the byte-for-byte layout produced by native SSP FROMLIBR and accepted by
BLDLIBR.  Dates are explicit `YYDDD` values so identical invocations remain
deterministic.  This operation is general to System/36 library streams; it has
no STARTREK member names or source rules.

Build the pinned STARTREK tape without placing FUNLIB source in this tree:

```sh
FUNLIB_DIR=/path/to/FUNLIB \
  tools/build-startrek-tape.py /tmp/startrek-tape
tools/tape-folder.py verify /tmp/startrek-tape --reject-orphans
```

The checkout must be exactly commit
`1d0d2ea221cdb7b22d611d8cef474ebd518fb70f`.  The builder verifies the commit
and all four input checksums, decodes strict UTF-8, checks declared record
lengths, converts to CP037, constructs the verified 256-byte `$MAINT` reader
records, and calls the general tape tool for all media and label authoring. It
never downloads or vendors FUNLIB.  The pinned RPG input contains one
reported 97-byte line for `RECL-096`; it is preserved in the 120-byte reader
card exactly as in `TREKLOAD.S36PROC`, rather than silently truncated on the
host.

Commands refuse to replace an existing output directory unless `--force` is
given.  With `--force`, the new directory is fully built and verified beside
the destination, the old destination is renamed aside, and only then is the
new directory renamed into place.  A failed swap restores the old directory.

The running simulator also exposes the backend's positioning primitives for
diagnosis and operator-driven media preparation:

```text
show tape0 position
rewind tape0
space tape0 block <count>
space tape0 file <count>
mark tape0 [count]
```

Spacing counts may be negative.  Every command reports both the operation
result and the resulting file/block position.  `mark tape0` refuses a
read-only mount and never silently converts a failed mark into success.

## Tests and limitations

Run the media-independent suite with:

```sh
python3 -m unittest -v tests/test_tape_folder.py
ctest --test-dir build/linux -R tape_folder_tool --output-on-failure
FUNLIB_DIR=/path/to/FUNLIB test/startrek-media.sh
```

## STARTREK acceptance test

The complete acceptance test needs the private AS/36 system volume and a Git
checkout of FUNLIB at commit
`1d0d2ea221cdb7b22d611d8cef474ebd518fb70f`:

```sh
SIM36="$PWD/build/linux/sim36" \
SIM36_VOLUME=/private/path/as36.img \
FUNLIB_DIR=/tmp/FUNLIB \
S36_PORT_BASE=26300 \
test/startrek-acceptance.sh
```

The runner verifies the pinned commit and source checksums, creates a
deterministic installation tape, and copies the AS/36 image into its private
temporary directory.  It never writes the source image.  The driver restores
three source/procedure members with BLDLIBR, compiles the display format and
RPG source, drives a representative TN5250 game session, exports the complete
guest library with FROMLIBR, unloads and structurally verifies the writable
tape, reopens it read-only, restores it into a second unique library,
recompiles, and runs the restored program.  A 40-minute outer timeout bounds
the complete workflow.

Outside the gated environment the test exits with CTest's skip status when
either input is absent.  `STARTREK_TAPE`, `STARTREK_EXPORT_TAPE`, the disposable
volume, generated media, and FUNLIB sources are never repository artifacts.
CI obtains the AS/36 image through the existing `AS36_MEDIA_PAT` private-media
checkout and checks out only the pinned public FUNLIB commit.  Neither input
is uploaded.  Failure diagnostics are limited to text monitor/TN5250 traces;
they contain no disk image data or credentials.

The acceptance scope is deliberately narrow: it covers the tape operations
used by this SSP labeled-library workflow. Other tape command forms and label
organizations are not supported.

### Using the preserved local image

The validated development copy is stored as
`images/volumes/as36-startrek.img`.  The entire `images/` media area is ignored
by Git, so this private image remains local and is not part of a clone,
archive, commit, or CI artifact.  `images/startrek.sim` attaches it through an
in-memory overlay, leaving the preserved installed copy unchanged:

```sh
build/sim36 -c images/startrek.sim
```

After the monitor reports that the guest is idle, connect a 5250 client:

```sh
tn5250 telnet://127.0.0.1:26300
```

Select station `0.2`, sign on as `YVANJ2` with library `TRKSTB` (no password
is required by this test volume), and enter `STREK` on the MAIN command line.
The display-format member, RPG program, and procedure are already compiled in
that library.  Cmd7 exits the game; because combat may present another invited
format first, press Cmd7 again until MAIN returns.

Use `overlay` for ordinary play.  To deliberately retain guest changes, first
make another private copy of `as36-startrek.img`, change the `attach disk0`
line to that copy with mode `rw`, and never commit or distribute either image.

The folder format can faithfully represent arbitrary block and filemark
streams.  Its SSP library authoring intentionally supports only the verified
single-dataset FROMLIBR/BLDLIBR form. Other HDR/EOF variants and guest tape
commands are not supported.
