# Installing SSP with `autoinstall`

`autoinstall` builds a working System/36 from nothing. It downloads a
release's installation diskettes from bitsavers, checks them, converts them,
and then plays the operator for the whole installation: the attended reload
and generation, the IPL from the new fixed disk, and the first sign-on. Then
it installs every licensed program bitsavers has for that release (RPG,
COBOL, the utilities, DisplayWrite/36, Query/36 and so on) through CNFIGSSP,
IPLs again, stops the system with STOP SYSTEM and powers the machine off.
You end with a disk that is ready for IPL.

```text
sim36> create disk0 ssp51.img 200M
sim36> autoinstall 51
```

## Where the software comes from

SIM/36 contains no IBM software. When you ask for an installation,
`autoinstall` fetches the media from [bitsavers](https://www.bitsavers.org/bits/IBM/System_36/),
the public archive of historical computer software and documentation. The
download happens on your request, from your machine, and the files stay in
your own cache folder. SIM/36 holds only the addresses of those files, their
SHA-256 fingerprints, and the short texts of the installation panels it
answers.

## The releases

```text
sim36> autoinstall list
id   | title                                                    | status  | programs
r1   | System/36 SSP Release 1 (5727-SS1 R1 M0, 8-inch)         | works   | 4 installed, 3 skipped
...
51   | System/36 SSP 5.1 (5727-SS6 R5 M1, 5.25-inch, 5363/5364) | works   | 14 installed, 6 skipped
```

The third column says whether the release installs on this build of SIM/36.
The fourth counts the licensed programs it installs after SSP and the ones it
skips; `autoinstall programs <release>` names them, with the reason for each
skipped one.
`works` means the installation reaches its success check. `blocked:` names
the emulator gap that stops it today, and the pull request or work item that
closes it. `autoinstall` refuses a blocked release. To see how far it gets,
add `--force`: the installation stops where it fails and reports the step.

| id | Release | Media (bitsavers) | Machine model | Install time |
|---|---|---|---|---|
| `r1` | SSP R1 M0 (1983), 8-inch | `System/S36_R01.zip` | `5360` | 3.4 min |
| `r2` | SSP R2 M0 (1984), 8-inch | `System/S36_R02.zip`, `System/DSKT/S36_1013.IMD` | `5362` | 3.9 min |
| `r3` | SSP R3 M0 (1985), 8-inch | `System/S36_R03.zip`, `System/R03M00_Features/S36_MCODE_DISKT24.IMD` | `5360` | 4.8 min |
| `r4` | SSP R4 M0 (1985), 8-inch | `System/S36_R04.zip` | `5362` | 4.1 min |
| `r5` | SSP R5 M0 (1986), 8-inch | `System/S36_R05.zip`, `5360_stage_3/ssp_r5/ADDSSP.IMD`, `5360_stage_3/ssp_r5/TAPESUP.IMD` | `5360` | 7.2 min |
| `r5.1` | SSP R5 M1 (1987), 8-inch | `System/S36_R05.zip`, `5360_stage_3/ssp_r5/ADDSSP.IMD`, `5360_stage_3/ssp_r5/TAPESUP.IMD` | `5360` | 7.5 min |
| `51` | SSP 5.1 (5727-SS6), 5.25-inch | `5363/S36-5.25.zip`, `5_inch/IBM_System_36_5.1_Software1.zip`, `5_inch/IBM_System_36_5.1_Software2.zip` | `5364` | 7.3 min |

Every release installs SSP and reaches its success check on this version. The
times are wall time on one Linux host with the media already in the cache,
from the start to the success check after the licensed programs; `--check`
and the shutdown add under a minute. `autoinstall list` on your build is the authority.

The 8-inch releases run as the 5360, 5362 or A/36 they were built for. Their
generation ends at "SSP generation complete, MSIPL from disk required" and
waits for the operator, as SSP does on those models; `autoinstall` waits
for that panel and then IPLs from the disk.  Only on a 5364 does SSP IPL
itself, which is how `51` ends.

## The licensed programs

After the base installation `autoinstall` runs CNFIGSSP: it creates a
configuration member from the master configuration, marks with `+` every
program the definition installs on the "programming support" panels, saves
the member and applies it. SSP then asks for each program's diskettes by
label and volume (`5727-RG6, 1`, `5727-SS6/FEAT-6047, 2`); `autoinstall`
inserts them and answers. Every program must show its "... has been
installed" message, or the installation stops. Then SSP asks for the IPL,
and `autoinstall` IPLs from the disk and signs on again.

| id | Installs | Skips, and why |
|---|---|---|
| `51` | additional help text, online information, IDDU, external disk support, DFU/WSU/SEU/SDA, RPG II, COBOL, BASIC, DisplayWrite/36 with the English dictionary, Query/36, PC Support/36, tape support, communications (feature 6047) | FORTRAN, Assembler and DSU (bitsavers has only their R7.5 diskettes), BGU/36 (no product label), Personal Services/36, SSP-ICF, 3270 emulation, MSRJE, DSPT and the LAN features (no 5.25-inch diskettes), POP and VASP (their own install procedures) |
| `r5` | as `51`, from the 8-inch R5 M0 set, plus additional SSP support and tape (features 6101, 6102), DSPT and MSRJE | 3270 emulation (the only capture has an unreadable sector), BASIC, FORTRAN, Assembler, DSU, BGU/36, PS/36, SSP-ICF (no diskettes) |
| `r5.1` | as `r5`, with the R5 M1 utilities, RPG, PC Support and communications and the R5 M0 COBOL, Query/36, DSPT and MSRJE | DisplayWrite/36 (only R5 M0 diskettes exist; on R5 M1 SSP stops with SYS-1305 "Procedure WPOPMRI not found"), and as `r5` |
| `r4` | additional SSP help text, online information (reading and printing), IDDU and its online information, DFU/WSU/SEU/SDA with the SEU source formats, RPG II, PC Support/36 | communications (feature 6001): it needs online problem determination from SSP volume 13, whose only capture is damaged (the apply also tries #ONLPD from that volume for SSP itself; SYS-2520 is answered 2 and the step is left out.); COBOL, BASIC, FORTRAN, Assembler, DisplayWrite/36, Personal Services/36, Query/36, DSU, BGU/36 and features 6101/6102 (no R4 diskettes) |
| `r3` | additional SSP help text, online information (viewing and printing), IDDU and its online information, DFU/WSU/SEU/SDA with the SEU source formats, RPG II, COBOL, DisplayWrite/36 with the English dictionary, Query/36, communications (base, X.25, extended; feature 6001) | extended SSP and tape (feature 6000), BASIC, FORTRAN, Assembler, Personal Services/36, PC Support/36 (no R3 diskettes); 3270 emulation (no CNFIGSSP item) |
| `r2` | additional help text, DFU/WSU/SEU/SDA, RPG II, extended SSP and tape (feature 6000), communications, X.25 and extended communications (feature 6001) | COBOL, BASIC, FORTRAN, Assembler (no diskettes); SSP-ICF (no CNFIGSSP item) |
| `r1` | additional help text, DFU/WSU/SEU/SDA (with the SEU format members), RPG II, extended SSP (feature 6000) | COBOL, BASIC, FORTRAN, Assembler and communications (no Release 1 diskettes); the PC file support PRPQ (not installed through CNFIGSSP) |

`autoinstall programs <release>` on your build is the authority.

### Damaged media

Some diskettes survive only as damaged captures. A definition names each
one and why its damage is acceptable; a damaged diskette it does not name
stops the installation. Where the damage removes something SSP shows later,
the definition also names that one symptom (message and text), and the
installation goes past exactly that and nothing else. R1's volume 2 is one
case: its lost sectors hold the text of SYS-5676, so STOP SYSTEM shows
SYS-5542 "MIC number 5676 not found". R4's volume 13 is the other: its lost
sectors are inside #ONLPD, so the apply reports SYS-2520 "#ONLPD --Invalid
directory entry in this file", and option 2 leaves online problem
determination out. The end of the run lists every such
workaround. A licensed program whose only diskette is damaged is skipped,
with the reason.

### The end of the run

```text
autoinstall: installed: RPG II (5727-RG6)
...
autoinstall: skipped: FORTRAN, Assembler, DSU (...)
autoinstall: done: 14 licensed programs installed, the system was stopped with STOP SYSTEM and powered off; it is ready for IPL from disk0 ('ipl'); 'save config <file>' keeps this setup
```

STOP SYSTEM shows SYS-5676 "STOP SYSTEM command in progress". The manual
says SYS-5677 "STOP SYSTEM command has completed" follows after a few
minutes; on SIM/36 it does not appear yet, so `autoinstall` powers off
after SYS-5676.

For the communications features on the 8-inch releases, and what works on
them, see "Which releases can use a line" in [snusnu-link.md](snusnu-link.md).

## What it needs

- **A fixed disk on disk0.** `autoinstall` installs on the disk you attach.
  Without one it stops and tells you how to make one:
  `create disk0 <file> 200M`. Every release here wants at least 200 MB.
- **Permission to erase it.** If the disk already holds data, or a machine is
  constructed, `autoinstall` asks before it erases the disk or resets the
  machine. In a command file or piped input it cannot ask, so it refuses
  unless you add `--yes`. This is the same rule `create` follows.
- **The stations the release needs.** The default configuration has them.
  The 8-inch releases and 5.1 print to a system printer at station 0.1.
  Release 1 refuses to IPL without one. If you declared your own stations,
  `autoinstall` names any that are missing.

## What it does

1. It downloads each file the release needs. Files are fetched one at a time
   and identify themselves as `SIM36/<version>`, with nothing about you. Each
   file is written as `<name>.part` and renamed into place only after its size
   and SHA-256 match the definition. An interrupted download continues where
   it stopped the next time. A file that does not match its fingerprint is
   discarded, and the installation stops.
2. It reads the ImageDisk (`.IMD`) diskette images out of the ZIP files and
   converts them to SIM/36's flat diskette images. The converter applies the
   same rules as `tools/imd2flat.py`. A diskette with unreadable sectors is
   refused, unless the definition accepts that diskette and says why.
   R1 volume 2 is such a case: the only surviving copy has 21 unreadable
   sectors in its message text.
3. It sets the machine model, `ipl-source diskette` and `ipl-type attend`,
   puts volume 1 in the drive, and IPLs.
4. It drives the console W1 through the release's steps. Whenever SSP asks
   for a diskette (`Insert diskette: 05 of 11`, `Volume ID - DSKT12`), it
   inserts the volume and presses Enter. At the end of the generation SSP
   stops the machine. `autoinstall` then resets, IPLs from the fixed disk
   and signs on.
5. It installs the licensed programs (see above), IPLs again, signs on, and
   runs the success check (for example `STATUS USERS`).
6. It types STOP SYSTEM and powers the machine off.

Progress lines start with `autoinstall:`. Add `--verbose` to also see every
key and typed field.

When a step fails, `autoinstall` stops. It reports the step, the reason, the
text on W1 and a hint. It stops on any of these:

- a `SYS-nnnn` message the definition does not expect;
- a machine check;
- the machine stopping when it should run;
- a step that runs out of time.

The machine is left as it was, so you can inspect it or `panic`.

What remains afterwards is ordinary configuration: the machine model, disk0
and the stations. `save config` writes those lines that differ from a fresh
session (the `attach disk0` line always) and not the `autoinstall` command.

## The cache

The media are kept in a per-user cache folder:

| Host | Folder |
|---|---|
| Linux | `$XDG_CACHE_HOME/sim36`, else `~/.cache/sim36` |
| macOS | `~/Library/Caches/SIM36` |
| Windows | `%LOCALAPPDATA%\SIM36\cache` |

`set autoinstall cache <dir>` chooses another folder (and `save config`
keeps it); `set autoinstall cache default` goes back. The downloads are in
`downloads/`, the converted diskettes in `media/<release>/`.

To install without the network, put the files in `downloads/` yourself and
add `--offline`. `autoinstall media <release>` lists each file's name,
SHA-256, size and URL. `--download-only` fills the cache and installs
nothing.

## Volume gates

Many of SIM/36's own tests (the `volume` label) need a System/36 volume.
Those that do not depend on what a particular SSP has on disk run on a
volume `autoinstall` builds, so they need no licensed image:

```sh
SIM36_AUTOINSTALL_MEDIA=<folder with the bitsavers files> ctest --preset linux -L autoinstall
```

- The fixture `autoinstall_volume_r5` installs release `r5` with its licensed
  programs into `<build>/autoinstall-volumes/r5.img`, offline, from the files
  in `SIM36_AUTOINSTALL_MEDIA`. That takes about five to seven minutes. The volume is
  kept for later runs; delete it to build it again. For `r5` the fixture
  then uses CNFIGSSP to add display stations at 0.1 to 0.6 and moves the
  system printer to 1.0 (`test/autoinstall-volume-setup.py`), because the
  sign-on gates need those displays. Without the media the
  fixture is skipped, and so are the gates, unless `SIM36_VOLUME` names a
  volume they can use instead.
- Each such gate names the releases it runs on, best first
  (`sim36_autoinstall_gates` in `CMakeLists.txt`). `test/gate-volume.sh`
  picks the first one whose volume exists, else falls back to
  `SIM36_VOLUME`. The gate prints the choice as `volume: r5` or
  `volume: licensed`.
- `SIM36_VOLUME_SOURCE=licensed` makes the gates use `SIM36_VOLUME` even when
  an autoinstall volume exists. `SIM36_VOLUME_SOURCE=autoinstall` makes them
  use only autoinstall volumes.
- The CMake cache variables `SIM36_GATE_VOLUME_RELEASES` (default `r5`) and
  `SIM36_AUTOINSTALL_VOLUMES` choose which releases the fixtures build and
  where the volumes go.

The other volume gates still need the licensed SSP 7.5 volume. They check
7.5's own tables, sign-on configuration or communications setup.

The ci workflow runs these gates on every pull request. It caches only the
downloaded media and builds the volume afresh each run. The volume is
deleted at the end of the job and never uploaded.

## TLS

Downloads use libcurl with the host's own certificate trust: Schannel and
the Windows certificate store, Apple SecTrust on macOS, and the
distribution's CA bundle on Linux. SIM/36 ships no CA bundle, and there is no
option to skip certificate verification.

## Options

```text
autoinstall list
autoinstall media <release>
autoinstall programs <release>
autoinstall <release> [--yes] [--force] [--offline] [--download-only] [--verbose] [--check]
set autoinstall cache <dir>|default
```

| Option | Effect |
|---|---|
| `--yes` | Erase a disk that holds data and reset a constructed machine without asking. |
| `--force` | Try a release whose status is `blocked`. |
| `--offline` | Never download; the cache must already hold the files. |
| `--download-only` | Download and verify the media, and stop. |
| `--verbose` | Report every key, typed field and inserted volume. |
| `--check` | Before the shutdown, use the main licensed programs: SEU enters an RPG II member HELLO in a new library SIM36CHK, RPGC compiles it and OCL runs it, then Query/36 and IDDU start (and on `51`, BASIC prints 6*7). On `r1` to `r4` the checks follow what each release installs: SEU, RPGC and SDA on all four; on `r3` also a COBOL member compiled with COBOLC and run, Query/36, IDDU (`IDDUDFN`) and DisplayWrite/36 (`TEXTDOC`); on `r4` also IDDU. Any SSP message on the way fails the run. The library stays on the disk. CI uses this. |

## Adding a release

Each release is one `ReleaseDefinition` in `src/Install/Releases.cpp`. It is
data, not code, and holds:

- the id, title, release and modification;
- the machine model, the minimum disk size, the required stations and,
  where needed, the IPL date;
- the files, each with its URL, SHA-256 and size;
- which ZIP member is which volume;
- the expected `SYS-nnnn` messages and the steps;
- the licensed programs: the CNFIGSSP items to mark, the "has been
  installed" messages to see, or the reason a program is skipped;
- known damage on a diskette and the one symptom it may cause;
- the success check, the licensed-program checks and the shutdown.

The unit tests check every definition. For example, each volume must have a
source, each file a well-formed pin, and each model must exist. CI
(`.github/workflows/autoinstall.yml`) installs every release whose status is
`works`. Changing a definition to `works` adds it to CI.

The test gate `autoinstall_offline` runs a full installation from a local
copy of the media, with `--offline`. Set `SIM36_AUTOINSTALL_MEDIA` to a
folder that holds the bitsavers files, and optionally
`SIM36_AUTOINSTALL_RELEASE` to the release (default `51`).
