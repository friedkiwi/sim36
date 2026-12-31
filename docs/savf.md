# Advanced/36 machines in OS/400 save files: `savf`

An AS/400 keeps each Advanced/36 machine in an object of type `*M36`. `savf`
reads those objects from a save file and makes one of them a SIM/36 machine.

| Command | What it does |
|---|---|
| `savf list <file>` | the save file (size, date, release, system) and its machines |
| `savf inspect <file> <machine>` | one machine's disk and stations |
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
file or on piped input it refuses instead, unless `--yes` is given. Both files
are written under a temporary name first: a cancelled import, or one that cannot
write its files, leaves existing files and the machine as they were.

## What is imported

- the fixed disk;
- which stations are printers.

Everything else has SIM/36's defaults. A printer prints on the console until
`set station <address> output` says otherwise.

What a station is comes from SSP's own work station table on the disk. A
printer or display identifies itself when SSP starts, and SSP keeps the answer.
Where SSP uses a station and recorded no type, a device named `PRT` and a
number, as OS/400's automatic configuration names printers, is a printer.
`savf inspect` shows a `-` for a station whose type is not known, and for one
SSP does not use. Such a station keeps SIM/36's default; set it with
`set station <address> role printer` before the IPL.

## Which save files work

The machine can have been saved with any `DTACPR` value: `*NO`, `*LOW`,
`*MEDIUM`, `*HIGH` or `*ZLIB`.
`*MEDIUM` and `*ZLIB` have not been tried with a save file that OS/400 wrote.

Transfer the save file in binary. `savf` checks every record's checksum. It
refuses a machine whose disk segments it cannot put in order, and a disk size
that `create disk0` would not make.
