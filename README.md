# SIM/36

SIM/36 is a portable, MIT-licensed emulator of the IBM System/36,
written in C++17.

## Status

Experimental. SIM/36 runs SSP Release 1 to 5.1, and SSP 7.5 from an
Advanced/36. The repository distributes no IBM media or generated SSP volumes.

- **Install SSP:** `autoinstall r5.1` downloads a release from bitsavers and
  installs it with its licensed programs. `autoinstall list` shows the others.
- **Import an Advanced/36:** `savf import` makes a machine from an `*M36` object
  in an OS/400 save file.
- **Two control storage processors:** SIM/36's own, the default, and a 5362 that
  runs IBM's microcode. The releases ending in `-csp` install on that one.
- **Windows GUI:** `sim36w.exe` has the terminals, the operator panel, the
  configuration and a wizard for new machines. `sim36` is the command line on
  Linux, macOS and Windows.

## Something is broken

I know. Pretty much everything is still broken. If you run into a particular
issue, use the `panic` command. This will ask you for what went wrong, and 
how to reproduce it, and will then create a ZIP file in your temp folder which
will contain the full internal state to help me debug it. Attach this ZIP file
to a Github issue, together with the SIM36 output until that point.

## Documentation

`RUNNING.md` covers building, testing, providing a volume, IPL and
connecting a 5250 client.  `CHANGELOG.md` lists the changes in each release;
pull requests add a fragment under `changelog.d/` (see its `README.md`).

| Document | About |
|---|---|
| `docs/autoinstall.md` | installing an SSP release; `r5.1` is the most complete system, with its licensed programs and communications ready for snusnu |
| `docs/savf.md` | importing an Advanced/36 machine from an OS/400 save file |
| `RUNNING.md`, section 3b | the Windows GUI |
| `docs/hardware-csp.md` | the 5362 on IBM's microcode |
| `docs/snusnu-link.md` | connecting to other systems through snusnu |
| `docs/installing-ssp-5.1.md` | installing SSP 5.1 by hand |
| `docs/command-syntax.md` | the monitor's commands and how they are formed |
| `docs/benchmark.md` | timing the emulator |

## Licence

MIT.  See `LICENSE`.  Third-party licences are collected in the generated
`THIRD_PARTY_NOTICES`.
