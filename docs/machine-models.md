# Machine models

SIM/36 can present itself to SSP as any System/36 machine type. You choose
the type with one setting:

```text
set machine model <name>
show machine
```

Usually you don't need to set it: when no model is set, `ipl` chooses one
from the media attached at that moment (see "Choosing the model from the
media" below). Set it only to override that choice. `set machine model auto`
returns to detection.

`show machine` prints the model, where it came from, every value it presents
to the guest, and the list of models. `save config` writes the model only if
you set it; a detected model is detected again at the next IPL. It writes a
host-* value only when it differs from what the saved model installs: a
9402-236 with its own host description saves just `set machine model
9402-236`. Snapshots
store the model and where it came from, and a restored machine keeps it.

The model replaces earlier `poke 0850 ..` and `poke 08BD ..` workarounds. No
release we hold needs a poke.

## Choosing the model from the media

With no model set, `ipl` takes the first of these that applies:

1. **IBM's unit definition table on the disk.** A volume installed on a real
   machine carries the table IBM's customization wrote (sector 26, or its
   mirror at sector 8225). Its system entry's identity byte is the machine's
   identity. An SSP 7.5 volume carries 89, so it runs as `advanced36`.
2. **The IPL diskette, on a diskette IPL.** The program-product number in the
   diskette's volume label (VOL1 owner) names the SSP:

   | Owner | SSP | Model |
   |---|---|---|
   | `SS1R1M0VOL1`, `SS1R2M0VOL1`, `5727SS1R3VOL01`, `6001SS1R4VOL01`, `5727SS1R590V01`, `5727SS15190V01` | 5727-SS1, 8-inch (R1 to R5.1) | `5360` |
   | `5727SS65190V01` | 5727-SS6, 5.25-inch (SSP 5.1) | `5364` |

   `5360` asks for microcode we hold on every 8-inch release. The label
   doesn't say whether a 5360 has the Stage 3 processor, so detection never
   picks `5360-s3`; set it explicitly to use the DIAG4x microcode.
3. **SIM/36's own unit definition table on the disk.** SSP generation doesn't
   write the table; SIM/36's power-on does, and it writes the identity of the
   model it ran as, the way a CE's customization records the machine on a real
   System/36. So a volume generated from SSP 5.1 diskettes carries 8D and
   later starts as a `5364` without any setting. SIM/36 tells its own table
   from IBM's by comparing it with the table it generates: apart from the
   identity byte they match byte for byte, and IBM's never does. On a diskette
   IPL the diskette outranks this table, so installing a release onto a disk
   another release used is judged by the release being installed.
4. **Otherwise the CSP type's default:** `advanced36`, or `5362` with
   `set machine csp-type microcode`.

The microcode CSP runs only a `5362`, so with it a detected model of any other
type is ignored and the machine is a `5362`.

`autoinstall` sets the model and the CSP type itself: a release id that ends in
`-csp` installs on the microcode `5362`, every other one on the default CSP
([autoinstall.md](autoinstall.md#installing-on-the-microcode-csp)). A disk
doesn't record its CSP type, so keep it with `save config`.

An identity byte no model presents (8A, or 00 on a blank disk) is no evidence.

## The models

| Name | Machine | Identity (0850, 08BD) | Hosted M36 (08E0 bit 80) | Microcode volumes SSP asks for | Diskette |
|---|---|---|---|---|---|
| `advanced36` (default) | AS/400 Advanced/36 (an M36 under OS/400) | 89 | yes | none (no CSP microcode) | host 9331 |
| `9402-236` (`236`) | AS/400 Advanced 36 9402 Model 236 | 89 | yes | none | host 9331 |
| `9402-436` (`436`) | AS/400 Advanced 36 9402 Model 436 | 89 | yes | none | host 9331 |
| `5360` (`5360-s1`, `5360-s2`, `5360-d`) | IBM 5360, before Stage 3 | 8E | no | DSKT21, DSKT22, DSKT24 (R3: DSKT24) | 8-inch |
| `5360-s3` | IBM 5360, Stage 3 | 8C | no | DSKT41, DSKT42, DSKT44 (R4: DSKT41-43) | 8-inch |
| `5362` | IBM 5362 | 8F | no | DSKT01, DSKT02, DSKT03 | 8-inch |
| `5363` | IBM 5363 | 8B | no | DSKT61, DSKT62 | 5.25-inch |
| `5364` | IBM 5364 | 8D | no | DSKT11, DSKT12 | 5.25-inch |

What each column means to the guest:

- **Identity.** This is the first customize byte of the system entry in the unit
  definition table. The IPL copies it to guest 0x0850 and 0x08BD. SSP reads
  both to tell machine types apart. The most visible effect is which functional
  microcode volume generation asks for. SSP 5.1 (5727-SS6) refuses to run on
  any identity other than 8B or 8D. SSP 7.5 treats 89 as an Advanced/36.
- **Product feature numbers.** The identity also decides which product
  feature numbers SSP's product installation offers. CNFIGSSP's installer
  procedure branches on position 236 of the local data area (`?L'236,1'?`).
  That position is local data, not low storage; SSP fills it in from the
  machine type. We have only seen it work this way on a 5364 identity:
  - a 5364 is offered the 5727-SS6 features, such as 6047 Base
    Communications and 6144 Tape support;
  - a 5360 or 5362 is offered the 5727-SS1 features, such as 6001.

  Pick the model that matches your product media.
- **Hosted M36.** On an Advanced/36 the IPL sets guest 0x08E0 bit 0x80. SSP 7.5
  tests this bit to decide whether to use the OS/400 integration services.
  The bit is clear on a System/36 system unit.
- **Host processor.** Only an Advanced/36 has a host. It describes the host at
  0x08E2..0x08E7 and 0x0A88..0x0A8A:
  - `advanced36` gives model `150` with feature `2270`, as measured on a
    9401-150.
  - `9402-236` gives `236` with feature `2100`.
  - `9402-436` gives `436` with feature `2102`.

  Selecting a model installs these values. A later `set machine host-model`,
  `host-processor-feature` or `host-processor-model` overrides them. On the
  System/36 models none of these bytes is written.

The 5360 model letter (A, B, C, D) gives the base main storage, not the
processor, so `5360-d` is the same machine type as `5360`. The Stage 3
processor is a separate entry because SSP gives it its own identity.

Identity `8A` is also tested by SSP 5.1 and SSP 7.5. No manual or medium we
hold says which machine it belongs to, so no model presents it.

## Main storage

Each model presents the main storage it was sold with. By default that is the
model's largest size; `set machine storage <n>K` installs a smaller one the
model was also sold with, and `set machine storage default` goes back to the
largest. `show machine` lists the sizes. `save config` and snapshots keep a
chosen size (one the default model does not take, kept through `set machine
model auto`, is saved as a model that takes it, the size, and `set machine
model auto`). Changing the model keeps a chosen size only if the new model was
sold with it.

| Model | Sizes (K) | Default |
|---|---|---|
| `advanced36`, `9402-236`, `9402-436` | 8192 | 8192 |
| `5360`, `5360-s3` | 128, 256, 384, 512, 768, 1024, 2048, 3072, 4096, 5120, 6144, 7168 | 7168 |
| `5362` | 128, 256, 384, 512, 768, 1024, 2048 | 2048 |
| `5363` | unknown: no source found; any multiple of 2K from 128 to 8192 | 8192 |
| `5364` | 256, 1024 | 1024 |

The IPL tells SSP the size in 2K pages at guest 0x0841, 0x0843 and 0x0852
(0x0845 holds the user area, 32 pages fewer). SSP 5.1's CNFIGSSP proposes
that size as the configuration member's main storage, so a `5364` now
proposes `1024`. The System/36 sizes come from the *System/36 Functions
Reference*, SA21-9436-5, Figure 1-1: the 5360 reaches 7168K only as a Model D.
The 5363's sizes are unknown: no source found. Its maintenance manual
(SY31-9054-1), reference codes (SY31-9055-1) and problem determination guide
(SC21-9684-0) name its main storage card but not the sizes, and SSP 5.1
never tests the 5363's identity next to the size block. So a `5363` keeps the
8192K every model presented before, and `set machine storage` accepts any
multiple of 2K from 128K (the smallest System/36 main storage) to 8192K.
An Advanced/36 always describes 8192K: that is a constant in its power-on
code, and a real one reads it back.

## Which model for which release

| Release | Detected | Model | What you get |
|---|---|---|---|
| SSP 7.5 (Advanced/36) | `advanced36` (IBM's table, 89) | `advanced36`, `9402-236` or `9402-436` | Unchanged. IBM's own table always wins. |
| SSP 5.1 (5727-SS6, 5.25-inch, 5363/5364 media) | `5364` (IPL diskette; then SIM/36's table) | `5364` (or `5363`) | Generation asks for DSKT12 (5364) or DSKT61/62 (5363). As `advanced36`, SSP 5.1 stops with SVC 22 MIC 00EF (SYS-0239 Invalid SSP). |
| SSP R5.0 and R5.1 (5727-SS1, 8-inch) | `5360` | `5360` / `5360-s3` with a 5360 set, or `5362` with the 5362 set (DSKT01-03) | Generation asks for the microcode volume of the selected machine. |
| SSP R4 (8-inch) | `5360` | `5360` with DSKT21/22/24; `5362` with DSKT01-03 | As above. |
| SSP R3 (8-inch) | `5360` | `5360` for DSKT24; `5362` for DSKT02 | As above. Any other identity asks for DSKT12. |
| SSP R2 | `5360` | `5362` for DSKT02 | R2 only uses the identity to choose panel defaults. Without the microcode, any model will do. |
| SSP R1 | `5360` | `5360` for DIAG24 | R1 has no identity test. Without the microcode, any model will do. |

On a System/36 model (`5360`, `5360-s3`, `5362`, `5363`, `5364`), generation
loads the functional microcode from the microcode diskette with no
`SYS-3913`, and the generated disk IPLs. We have run R1 and R3 as a `5360`, R2
and R4 as a `5362`, and SSP 5.1 as a `5364`. [microcode.md](microcode.md)
describes what SIM/36 keeps for it: the load-module directory at sector 65,
the attachment map at 0E00, and direct area 2.

The 8-inch releases are detected as a `5360`. To load a 5362 microcode
diskette such as `DSKT02`, `set machine model 5362` before the first `ipl`.

On an Advanced/36 model the microcode cannot be loaded, as on the real
machine. Linking it ends in `SYS-3913` there, so answer `N` (SSP 7.5 does not
ask).

How the generation ends also depends on the machine, as SSP itself decides.
As a `5364`, SSP restarts the machine: "IPL initialization in process -
please standby." As a `5360` or `5362`, or as `advanced36`, it shows "SSP
generation complete, MSIPL from disk required." and waits for you. SSP keeps
repainting that panel until you IPL from disk (`set machine ipl-source disk`,
then `ipl`), as an operator would press Load on the front panel of a real
system unit.

## Volumes and the unit definition table

The power-on writes a unit definition table to a blank volume (sectors 26 and
up, and their mirror). It writes the selected model's identity into that table.

When a volume already holds a table that SIM/36 wrote, the power-on rewrites
its identity to match the current model, as a CE re-customizing the machine
would. With no model set, that is the model the table already records, so the
volume keeps its identity. Setting a different model rewrites it, and later
IPLs with no model set detect the new one.

The table describes the Advanced/36's disk and diskette on every model, with
a few exceptions.

A `5362` whose disk is exactly 30 MB (`create disk0 <file> 30M`) gets the disk
and 8-inch diskette records a running 30 MB 5362 has: the ones its System
Initialize writes, which are the same in every SSP release from R2 on. Its
control storage microcode links the disk support those records name, so a
microcode that runs on its own needs them. Their selectors also go into the
attachment map, so SSP's generation copies that disk support onto the disk. The
disk record has a field for the drive's serial number. SIM/36's drive has none,
so the field holds the placeholder `S/N000000`.

A `5362` whose disk is exactly 60 MB (`create disk0 <file> 60M`) gets the
records of a 5362 with one 60 MB drive. A real 5362 puts that drive on its
second disk adapter, so the table gains that adapter's record, and the drive
uses different disk support. One selector depends on the SSP release: on a
diskette IPL, the IPL diskette's volume label picks R2-R4 or R5/5.1; on a disk
IPL, the release in the table SIM/36 wrote last time is kept; a blank disk IPLed
from disk gets R2-R4. The 5362's 90 and 120 MB configurations are two drives,
and SIM/36 has one fixed disk, so every other 5362 disk size keeps the
Advanced/36 records. The microcode CSP (`set machine csp-type microcode`) follows the same
sizes to choose which drives its 5362 has. A 120 MB volume is the
two-drive machine there, disk A and disk B on its two halves
([hardware-csp.md](hardware-csp.md) section 18.6).

A `5364` whose disk is exactly the Solar II drive's 263,900 sectors
(`create disk0 <file> 67558400`) gets a disk record that carries the drive's
geometry: 580 data cylinders, 7 heads, 65 data sectors per track. The 5364's
own disk support reads the geometry from that record. It also gets the 5364's
own 5.25-inch diskette record. Every other 5364 disk size keeps the Advanced/36
records.

On every `5364`, the table's system entry describes the 5364's standard 1024K
of main storage, as IBM's 5364 install media do. On a 30 or 60 MB `5362` it describes
the 5362's standard 128K. On other models it describes the Advanced/36's
8192K. This value is separate from the installed storage, which SIM/36 reports
to SSP elsewhere.

A table written by IBM, such as the one on an Advanced/36 volume, is never
changed. Its identity applies whatever model you select. The hosted-M36 bit
and the host processor bytes still follow the model.

## Evidence

Every identity value was read from SSP's own code. Each entry in
`src/Configuration/ModelTable.cpp` cites the module and offset it comes from:

- the functional-microcode select in R3, R4, R5 and 5.1 `MSPID`;
- the attachment selectors each microcode diskette's link table resolves
  against (see [microcode.md](microcode.md));
- the SSP 5.1 entry test in `MSPID` and `#MSNIP`;
- SSP 7.5's tests of 0x08BD;
- the Advanced/36 power-on, which copies a constant system-entry template;
- *AS/400 Advanced 36 Planning and Reference Handbook*, SA21-9656, for the
  9402 processors.
