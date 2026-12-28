# Functional microcode on the System/36 models

A System/36 system unit runs microcode in its control storage processor.
Part of it, the *functional microcode*, comes from a microcode diskette
(`DSKT02`, `DSKT24`, `DIAG24`, `DSKT12` and so on). SSP generation answers
`Load functional microcode?` and loads it: SSP links the modules on the
diskette, copies them to the fixed disk and records them in a load-module
directory there. At the next IPL from disk, the control storage processor
loads its microcode from that directory.

SIM/36's control storage processor is native code, so it does not run the
microcode. It does keep the disk structures and the answers that SSP's
generation and IPL depend on, on every System/36 model (`5360`, `5360-s3`,
`5362`, `5363`, `5364`). SSP itself writes the microcode to the disk, as it
would on a real machine. The Advanced/36 models have no control storage
microcode, so nothing here applies to them.

A future hardware CSP kind will run the real microcode. It starts from each
model's IPL ROS, a file you supply or that SIM/36 downloads from bitsavers
when you ask it to; see [firmware.md](firmware.md).

## What you see

Generate a release with the model it was made for (see
[machine-models.md](machine-models.md)) and leave `Load functional
microcode?` at `Y`. When SSP asks for the microcode diskette, insert it:

```text
attach diskette0 work/flat/DSKT02.img ro
```

SSP reads the diskette and finishes the generation. There are no `SYS-3913`
messages:

| Release | Model | Microcode diskette | How the generation ends |
|---|---|---|---|
| R1 | `5360` | `DIAG24` | "SSP generation complete, MSIPL from disk required." |
| R2 | `5362` | `DSKT02` | the same panel |
| R3 | `5360` | `DSKT24` | the same panel |
| R4 | `5362` | `DSKT02` | the same panel |
| SSP 5.1 | `5364` | `DSKT12` | SSP stops the machine itself (pseudo-IPL) |

Then IPL from the disk:

```text
eject diskette0
reset --yes
set machine ipl-source disk
ipl
```

On Release 1 to 4, the generation sign-on on a blank disk shows `Load
functional microcode?` as a non-display bypass field holding `Y`: a real
display cannot type into it, so the answer is always `Y`. SSP 5.1 shows the
prompt and accepts `N`, which skips the microcode diskette.

## What SIM/36 keeps for SSP

### The load-module directory (disk sectors 65 to 104)

SSP finds the directory through control storage direct area word 41, which
holds its first sector: 65 (hex 41). On a System/36 system unit this is word
0029 of control storage: the microcode assembles `0041` there, and its IPL
bootstrap sets the word from the unit definition table, where every IBM
diskette holds `0041` too. The microcode's loader and IPL read the directory
from that sector (microcode analysis). SIM/36 answers `0041` and refuses a
write to the word. Every release we hold reads this word after linking the
microcode, reads 30 or 40 sectors there, and searches them for module `8080`,
the base of the control storage image.

The sector is a disk IOB sector address, counted from 1, like the sector
fields of the directory entries: SSP puts the word straight into the IOB of
the read that fetches the directory, and writes each module at the sector its
entry names. So the directory starts at sector 64 of the image, counted from
0. SSP places the CE diagnostic modules and others it allocates low in sectors
1 to 64, below the directory, and the transients from sector 76.

The Advanced/36 has no control storage microcode. Its own code answers word 41
with `0030` (48), and SSP 7.5 never reads it, so SIM/36 keeps that answer on
the Advanced/36 models.

Each entry is 8 bytes:

| Bytes | Field |
|---|---|
| 0-1 | module ID |
| 2-3 | first sector (1-based) |
| 4 | length in sectors |
| 5 | control storage page; `4C` is a transient |
| 6 | a byte SSP copies from the module's link table |
| 7 | sectors allocated |

The directory ends with module ID `FEFE`. Its sector field holds the limit
(8191), and its next two bytes hold the sector of SSP's control record.

A real machine already has a directory before SSP is ever installed on it. So
the first IPL of a System/36 model writes a baseline directory, on a volume
whose sectors 65 to 104 are blank:

| Module | Sector | Length | Meaning |
|---|---|---|---|
| `8080` | 256 | 0 | the control storage image base |
| `C104` | 27 | 4 | the unit definition table |
| `FEFE` | 8191 | control record 1 | the end of the directory |

A volume that already holds a directory, or any other data in those sectors,
is left alone. SSP's generation writes every module, the rest of the
directory and the control record.

### The attachment map (main storage 0E00)

SSP links a microcode module only when the byte at `0E00` + the module's
selector is `FF`. The control storage IPL marks the machine's attachments
there before SSP starts:

| Model | Selectors marked |
|---|---|
| `5360`, `5360-s3` | `0F` work station IOCH, `41` disk, `51` diskette, and the identity (`8E` or `8C`) |
| `5362` | `0F`, `42` disk, and `8F` |
| `5363` | `0F`, `44` disk, and `8B` |
| `5364` | `0F`, `44` disk, and `8D` |

With these selectors, every reference resolves on each microcode diskette we
hold: `DIAG24` and `DSKT24` (5360), R2's `DSKT02` and the R3-R5
`DSKT01`-`DSKT03` (5362), and `DSKT12` and `DSKT61`/`DSKT62` (5364, 5363).
The 5360 has a second disk and diskette pair, `40` and `50`, which resolve as
well. The `5360-s3` uses the 5360's selectors. Release 5 generated as a
`5360-s3` with the Stage 3 microcode diskette (`DSKT44`, from the `DIAG41`-`44`
set) links with no `SYS-3913`, and the disk IPLs.

#### What is decoded, and what is not

The selectors in the table above are **not yet decoded from the code that
writes them**. They are the smallest sets with which each diskette's link
tables resolve, and the runs confirm them. This is what is known:

- **Who reads the map (decoded, MSP code).**
  - In R4's `MSPID` (logical addresses), at 43E5..43F4, the link copies the map base from
    `$587A` and the module's directory selector byte (`2E(XR1)`) into its own
    `CLI X'FF'` operand. It links the module only when that byte is `FF`.
  - Before that, the routine at 3D2A..3DC0 sets `FF` at map `+FF` and
    `+00`. It sets `+8E` (and writes `8E` to `0850`) when `084B` is `01`.
  - It also derives the work station selectors itself. When map `+06` or
    `+08` is `FF` (and `0849` bit `01` is on), it sets `+0E`, or `+0A` on an
    `8F` identity with `0849` bit `40`. It then clears `+06`, `+08` and `+A9`.
    It does the same for `+33`/`+B3`, setting `+0E`/`+0A` and clearing
    `+0C`/`+0D`.
  - With `+AB` or `+AF` `FF`, it sets bit `20` of `0808`.
  - So the map the control storage IPL hands over carries attachment codes
    such as `06`, `08`, `33`, `B3`, `AB` and `AF` as well as module selectors.
- **Who writes the map (partly decoded, `$IPL`, module 8086).**
  - `$IPL` keeps the main storage addresses `0A0B 0A0E 0A7A 0A05 0A08 0E00`
    at CS `103C`..`1041`, and loads `0E00` by direct address `41`.
  - The loop at CS `11E5`..`11F2` reads a count byte and then a list of bytes
    from a record. For each non-zero byte *b* it stores `FF` at
    `0E00` + *b*.
  - That record is copied, just before the loop (CS `11D2`..`11DA`), from
    control storage `7C00`..`7EFF` to main storage `1000`.
  - The routine runs once for each of six IPL steps (CS `1556`..`15AC`).
  - **Not decoded:** what fills control storage `7C00` with that list. The
    byte-load forms the loop uses (op `4`, `C` = 1) are also undocumented, so
    the loop's reading rests on its structure.
- **SIM/36's request block.** The IPL task's request block sits at `0E00`
  (`kRequestBlock`), so it overlaps map bytes `00`..`27`.

### The system disk area locator (transient 03)

On a System/36 model, transient 03 (loader) answers from the directory: the
area's sector and its length. For example, after a generation `F010`
(`$LEVEL`) is the level table SSP wrote, and `8083` and `8084` are the
modules SSP's work station setup asks for. An area the directory does not
name gets the answer the Advanced/36 gives. That keeps a new volume's
microcode level at `00`: `SYS-3922 SSP level error. SSP = nn, Microcode = 00`
is still shown at the start of the first generation, as before.

### Direct area 2 and transient 18

After copying the microcode, SSP records each control storage transient's
sector in direct area 2, word 640 + the transient's number. Control storage
does not survive a power-off, so each IPL sets these words again from the
directory.

SSP's `#MSTWA` points transient 18's word at module `8084` (Initialize
Logging Tables), calls transient 18, and then puts the word back. SIM/36
names that module in the trace and completes the call. The module sets up
control storage logging tables, which the native processor does not keep.

## Trace

`trace csp` shows each step, for example:

```text
csp   microcode: identity 8F and no load-module directory at sector 65 -> wrote the baseline ...
csp   microcode: attachment map 0E00: FF at selector(s) [0F 42 8F] (model 5362, identity 8F)
csp   SVC 0F: direct area word 41 (area 0, displacement 29) = 000041 -> XR2, 2 byte(s) - the load-module directory's sector (the control storage microcode's word 0029)
csp   microcode: identity 8F; load-module directory at sector 65 has 109 entries
csp   transient 03 (loader): area 8084 (a control storage module) -> sector 1610, +8 = 8, from the load-module directory
csp   transient 18: direct area word 664 = 00064A -> control storage module 8084 (a control storage module) at sector 1610, 8 sectors; no action
```

## Inspecting the media

The monitor lists what the microcode media hold. These commands only read the media.
Before IPL they work on the images that `attach` names: each command opens
the image read-only, reads it and closes it again. They construct no
machine, and `show config` still says `configuration editable` afterwards.
On a constructed machine they read the mounted medium. For an ImageDisk
capture mounted write-enabled, that includes the guest's changes in memory.

| Command | What it shows |
|---|---|
| `vtoc diskette0` | VOL1 (volume ID, system code, owner, data record length) and each label-track slot from record 8: the HDR1 labels, deleted slots (a leading `D` or a deleted-data mark), unused slots |
| `show diskette0 files` | each data set: first and last record, records, bytes; on a microcode diskette, its identification line |
| `show diskette0 map` | the layout track by track. On an ImageDisk capture it also shows each record with a deleted-data mark, the sectors the capture could not read, and the records changed in memory since the mount (compared with the capture file, which is never written) |
| `show diskette0 modules [name\|id]` | the module directory of a microcode or diagnostic diskette, or one module: its ID, selector, link type, class, origin, sizes, extent and external symbols |
| `extract diskette0 <name\|id> <file> [text]` | the module's records, or its text alone, to a host file |
| `export diskette0 <file.imd> [--yes]` | writes the whole diskette to an ImageDisk file, with its deleted-data marks and any changes in memory. An existing file needs `--yes` or a confirmation |
| `show lib cs [id]` | the fixed disk's load-module directory at sector 65 (above), with the module names from the inserted diskette's directory when it has one |
| `extract lib cs <id> <file>` | that module's sectors to a host file |
| `dis cs module <name\|id> [address] [count]` | the module's text disassembled at the control storage addresses it is linked for, as `dis cs` lists control storage. It looks on the diskette first, then in the disk's directory, where the address is the module's page |
| `vtoc`, `show lib <name>`, `show disk0 sector <n>`, `vtoc tape0`, `show tape0 files` | as on a running machine; before IPL they read disk0 and tape0 |
| `show disk0 map` | on a running microcode machine, each 21ED drive's writes since power-on as cylinder/head/sector runs: the region (data, type cylinder, CE cylinder), the volume sectors of a data run, how many sectors only the drive holds, and those written with a bad check field. `show snapshot <file> disk` prints the same from a checkpoint |
| `show disk0 sector <n>` (microcode machine) | a sector the drive holds outside the volume comes from the drive, and says so: the type and CE cylinders, which lie past the volume's last sector, and a data write a read-only volume refused. `vtoc` and `show lib` read the volume alone, so they do not see a refused write |

Module names, descriptions and symbols come from your media at run time.
SIM/36 holds no names of its own for IBM's microcode.

### The microcode diskette's module directory

A microcode or diagnostic diskette (`DSKTnn`, `DIAGnn`) has an
identification module in the first data record (cylinder 1, head 0,
record 1). Its EBCDIC text from byte 16 names the diskette, its level and
its part number. Bytes 6-7 give the first record of the module directory and
bytes 10-11 its last record. Each is a cylinder byte, then a byte that
holds the head in bit 6 and the record number in bits 0-5. This layout is
INFERRED: it is the same on every 5360 and 5362 microcode and diagnostic
diskette examined, and the two addresses bracket exactly the run of
directory records.

The directory has one 64-byte record a module. Fields by byte (hex):

| Bytes | Field |
|---|---|
| 00-07 | module name, EBCDIC |
| 08-09 | attribute |
| 0A-29 | description, EBCDIC |
| 2B | size in 256-byte pages, minus one |
| 2C | link type: EBCDIC `N` or `O` for the functional microcode that SSP's generation links onto the disk. Any other value means the diskette's own loader reads the module, and the fields that only the linker uses are blank |
| 2D | class; bit `08` marks a data area, which is allocated but not loaded |
| 2E | the attachment selector that SSP tests in the attachment map (above) |
| 2F-30 | module ID, the ID in the disk's load-module directory |
| 31-33 | sectors to allocate for a data area |
| 35 | text length in 256-byte sectors, minus one |
| 36-37 | the module's first record on the diskette, in the form above |
| 39 | where the external symbols start in the last text sector (0: in the next sector) |
| 3A-3B | the module's last record |
| 3C | flags: `80` means the symbol addresses count bytes, not words; `08` means the module carries a link table |
| 3E-3F | origin: the control storage word address the module is linked for. Its high byte is the page; `4C` is the transient area and `00` means the module is placed at IPL |

External symbols follow the text. Each is 12 bytes: a flag, an 8-byte EBCDIC
name, a 2-byte address and a zero byte. Flags `40` and `41` define an entry.
`8x` and `9x` refer to an entry in another module. `01` is skipped, and any
other flag ends the list. These meanings come from how SSP's microcode
linker reads the records (HIGH). The record, the directory and the
symbols are SIM/36's reading of the diskette, not its own invention.

## Testing

The `microcode_load` gate (`test/microcode-load.py`, label `media`) generates
R3 as a `5360`, R4 as a `5362` and SSP 5.1 as a `5364`, each with the
microcode. It checks that there is no `SYS-3913`, that the microcode diskette
is read, that the generation ends, and that the generated disk IPLs to
`IPL SIGN ON`. Point `SIM36_RELEASE_MEDIA` at a directory that holds the
release files as bitsavers serves them (`S36_R03.zip`, `S36_R04.zip`,
`S36_MCODE_DISKT24.IMD`, `S36-5.25.zip`). The gate is skipped without it. To
run other releases or the other answer, pass them as `release:answer`, for
example `python3 test/microcode-load.py r1:Y r2:Y 51:N`.
