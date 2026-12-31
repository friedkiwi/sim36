# Advanced/36 machines in OS/400 save files: `savf`

An AS/400 keeps each Advanced/36 machine in an object of type `*M36`. `savf`
reads those objects from a save file and makes one of them a SIM/36 machine.

| Command | What it does |
|---|---|
| `savf list <file>` | the save file (size, date, release, system) and its machines |
| `savf inspect <file> <machine>` | one machine's disk, devices and lines, and what an import takes over |
| `savf import <file> <machine> [image] [--yes]` | makes the machine this session's |

```text
sim36> savf list payroll.savf
sim36> savf import payroll.savf PAYROLL
sim36> ipl
```

The name of the machine can be typed in any case. The import writes two files
in the current folder: `PAYROLL.img`, the disk, and `PAYROLL.sim`, the
configuration. Name an image file to put them elsewhere; the configuration goes
beside it. `sim36 -c PAYROLL.sim` opens the machine again later.

If a file exists, a machine is constructed, or the session has a configuration
of its own, `savf import` says what it would replace and asks. In a command
file or on piped input it refuses instead, unless `--yes` is given. The disk is
written under a temporary name first: a failed or cancelled import leaves an
existing image as it was.

## What is imported

- the fixed disk;
- the stations of the first work station controller: those that have a device
  in the machine's configuration and a record in SSP's own work station table,
  which says whether each one is a display or a printer;
- whether each display is signed on at IPL;
- communications lines 1 and 2, as SDLC lines that are not connected
  (`docs/snusnu-link.md` connects them).

The configuration is the one the machine last ran with, which the `*M36`
object holds. A `*M36CFG` in the same save file is not used.

`savf inspect` and `savf import` list the settings that are left out, each with
its reason: more work station controllers, lines 3 to 10, the IPL type and
automatic sign-on, device models, and everything that only means something to
OS/400. Without a configuration or an SSP work station table the default
stations are used.

## Which save files work

The machine must have been saved without compression, or with `DTACPR(*LOW)` or
`DTACPR(*HIGH)`. For `*MEDIUM`, and for `*ZLIB` of later releases, save it again:

```text
SAVOBJ OBJ(PAYROLL) LIB(PAYLIB) DEV(*SAVF) OBJTYPE(*M36) SAVF(QGPL/PAYROLL) DTACPR(*NO)
```

Transfer the save file in binary. `savf` checks every record's checksum. It
refuses a machine whose disk segments it cannot put in order, and a disk size
that `create disk0` would not make.
