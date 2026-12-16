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

## What you see

Generate a release with the model it was made for (see
[machine-models.md](machine-models.md)) and leave `Load functional
microcode?` at `Y`. When SSP asks for the microcode diskette, insert it:

```text
diskette insert work/flat/DSKT02.img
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
diskette eject
reset --yes
set machine ipl-source disk
ipl
```

On Release 1 to 4, the generation sign-on on a blank disk shows `Load
functional microcode?` as a non-display bypass field holding `Y`: a real
display cannot type into it, so the answer is always `Y`. SSP 5.1 shows the
prompt and accepts `N`, which skips the microcode diskette.

## What SIM/36 keeps for SSP

### The load-module directory (disk sectors 48 to 87)

SSP finds the directory through control storage direct area word 41, which
holds its first sector: 48 (hex 30). This is a constant, and SIM/36 refuses a
write to it, as the Advanced/36's own code does. Every release we hold reads
this word after linking the microcode, reads 30 or 40 sectors there, and
searches them for module `8080`, the base of the control storage image.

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
whose sectors 48 to 87 are blank:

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
well. No Stage 3 microcode diskette survives, so the `5360-s3` selectors are
the 5360's.

### The system disk area locator (transient 03)

On a System/36 model, transient 03 (nulc) answers from the directory: the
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
csp   microcode: identity 8F and no load-module directory at sector 48 -> wrote the baseline ...
csp   microcode: attachment map 0E00: FF at selector(s) [0F 42 8F] (model 5362, identity 8F)
csp   SVC 0F: direct area word 41 (area 0, displacement 29) = 000030 -> XR2, 2 byte(s) - the load-module directory's sector (nuscb's constant)
csp   microcode: identity 8F; load-module directory at sector 48 has 109 entries
csp   transient 03 (nulc): area 8084 (a control storage module) -> sector 1610, +8 = 8, from the load-module directory
csp   transient 18: direct area word 664 = 00064A -> control storage module 8084 (a control storage module) at sector 1610, 8 sector(s); ...
```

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
