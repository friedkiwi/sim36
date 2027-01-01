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
sim36> autoinstall r5.1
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
id   | title                                                    | programs
r1   | System/36 SSP Release 1 (5727-SS1 R1 M0, 8-inch)         | 4 installed, 3 skipped
...
r5.1 | System/36 SSP Release 5.1 (5727-SS6 R5 M1, 5.25-inch) | 16 installed, 8 skipped
...
r5.1-csp | System/36 SSP Release 5.1 (5727-SS1 R5 M1, 8-inch), microcode 5362 | ...
```

An id that ends in `-csp` installs on a 5362 that runs IBM's own CSP
microcode; see [Installing on the microcode CSP](#installing-on-the-microcode-csp).

The third column counts the licensed programs it installs after SSP and the
ones it skips; `autoinstall programs <release>` names them, with the reason
for each skipped one.

| id | Release | Media (bitsavers) | Machine model | Install time |
|---|---|---|---|---|
| `r1` | SSP R1 M0 (1983), 8-inch | `System/S36_R01.zip` | `5360` | 3.4 min |
| `r2` | SSP R2 M0 (1984), 8-inch | `System/S36_R02.zip`, `System/DSKT/S36_1013.IMD` | `5362` | 3.9 min |
| `r3` | SSP R3 M0 (1985), 8-inch | `System/S36_R03.zip`, `System/R03M00_Features/S36_MCODE_DISKT24.IMD` | `5360` | 4.8 min |
| `r4` | SSP R4 M0 (1985), 8-inch | `System/S36_R04.zip` | `5362` | 4.1 min |
| `r5` | SSP R5 M0 (1986), 8-inch | `System/S36_R05.zip`, `5360_stage_3/ssp_r5/ADDSSP.IMD`, `5360_stage_3/ssp_r5/TAPESUP.IMD` | `5360` | 7.2 min |
| `r5.1` | SSP R5 M1 (1987), with every 5.1 licensed program that runs on it | `5363/S36-5.25.zip`, `5_inch/IBM_System_36_5.1_Software1.zip`, `5_inch/IBM_System_36_5.1_Software2.zip`, `System/S36_R05.zip` | `5364` | 9 min |

Each of these installs SSP and reaches its success check on this version. The
times are wall time on one Linux host with the media already in the cache,
from the start to the success check after the licensed programs; `--check`
and the shutdown add under a minute. `autoinstall list` on your build is the authority.

The 8-inch releases run as the 5360, 5362 or A/36 they were built for. Their
generation ends at "SSP generation complete, MSIPL from disk required" and
waits for the operator, as SSP does on those models; `autoinstall` waits
for that panel and then IPLs from the disk. `r5.1` installs the 5.25-inch
SSP 5.1 (5727-SS6), which runs only as a 5363 or 5364 (its MSPID refuses
any other identity), so it runs as a 5364.

## Installing on the microcode CSP

SIM/36 has two control storage processors (`set machine csp-type`): the
default, `advanced36`, and `microcode`, a 5362 that runs IBM's own microcode
([hardware-csp.md](hardware-csp.md)). A release id that ends in `-csp` is the
same installation on the second one:

```text
sim36> create disk0 ssp51-5362.img 60M
sim36> autoinstall r5.1-csp
```

| id | Release | Setup diskettes | Licensed programs |
|---|---|---|---|
| `r5-csp` | as `r5` | DSKT01-03 of Release 5.10, in the same file (it has no complete 5.00 set) | those of `r5` except external disk support: SSP asks a 5362 for feature 6267, whose diskette is not on bitsavers |
| `r5.1-csp` | SSP R5 M1, the **8-inch** set (5727-SS1) for the 5360 and 5362, from `System/S36_R05.zip` | DSKT01-03 of Release 5.10, in the same file | the licensed programs of `r5` except DisplayWrite/36 (SSP 5.1 stops at SYS-1305 with the R5 M0 diskettes) and external disk support: utilities, RPG II, PC Support/36 and communications at R5 M1, the others at R5 M0 (substitutions; no 8-inch R5 M1 copy is on bitsavers) |
| `r4-csp` | SSP R4 M0, from `System/S36_R04.zip`, as `r4` | DSKT01-03 of Release 4.00, in the same file | the licensed programs of `r4`; the machine gets 1024K of main storage (this setup's storage test stops at 2048K) |
| `r3-csp` | as `r3`, without the 5360's DSKT24 | DSKT01-03 of Release 3.00, in the same file | the licensed programs of `r3`; 1024K of main storage, as `r4-csp`. The COBOL compiler has stopped once with SRC 0083, and not in 225 runs after that: if it does, IPL and compile again |
| `r2-csp` | as `r2`, with the 5362's DSKT02 (`System/DSKT/S36_1016.IMD`) for the 5360's | DSKT01-03 of Release 3.00, from `System/S36_R03.zip`: Release 2's own offer no customer setup | the licensed programs of `r2`. SSP reports the two microcode levels at the Reload (SYS-3922) and goes on |

`r5.1` and `r5.1-csp` are different sets of diskettes. `r5.1` is the 5.25-inch
SSP 5.1 (5727-SS6), which runs only on a 5363 or 5364, so the two sets of
licensed programs differ too. `r1` has no `-csp`
variant.

What differs from the other releases:

- **The id chooses the CSP**, as it chooses the machine model. `autoinstall`
  switches `csp-type` to what the release needs, in either direction, and
  says so.
- **The disk is 60M or 120M.** The microcode takes the kind of drive from the
  size, so no other size will do. `autoinstall media <release>` shows the
  size to create.
- **The main storage** is set too where a release needs a particular size
  (`set machine storage`), and `save config` keeps it.
- **The 5362's IPL ROS** (`8264791.bin`) is part of the media. A copy SIM/36
  already finds is used; otherwise it is downloaded with the diskettes. See
  [firmware.md](firmware.md).
- **The customer setup runs first.** The machine IPLs the setup diskette with
  option 1000, tests itself, and Configure-Customize writes the microcode to
  the disk. `autoinstall` answers it as a customer in the United States. Then
  it presses Load for a Reload (panel function 2) from SSP volume 01, and the
  rest is the installation you know from the other releases.
- **It takes longer**, because every microcode instruction is emulated.

Leave `tape0` unattached: with a tape drive the setup shows another checkout
menu, and `autoinstall` stops there.

**Save the configuration when the installation ends**: `save config <file>`.
The disk doesn't record which CSP it was installed on. In the same session
`ipl` starts it, and so does the saved configuration later. With only `attach
disk0` and `ipl` in a new session SIM/36 uses the default CSP, and SSP stops
with `invalid extended-control-storage function`, whatever the machine model.

## The licensed programs

After the base installation `autoinstall` runs CNFIGSSP: it creates a
configuration member from the master configuration, marks with `+` every
program the definition installs on the "programming support" panels, saves
the member and applies it. SSP then asks for each program's diskettes by
label and volume (`5727-RG1, 1`, `5727-SS1/FEAT-6001, 2`); `autoinstall`
inserts them and answers. Every program must show its "... has been
installed" message, or the installation stops. Then SSP asks for the IPL,
and `autoinstall` IPLs from the disk and signs on again.

| id | Installs | Skips, and why |
|---|---|---|
| `r5` | additional help text, online information, IDDU, external disk support, DFU/WSU/SEU/SDA, RPG II, COBOL, DisplayWrite/36 with the English dictionary, Query/36, PC Support/36, additional SSP support and tape (features 6101, 6102), communications (feature 6001), DSPT and MSRJE, all from the 8-inch R5 M0 set | 3270 emulation (the only capture has an unreadable sector), BASIC, FORTRAN, Assembler, DSU, BGU/36, PS/36, SSP-ICF (no diskettes) |
| `r5.1` | additional help text, online information, IDDU, external disk support, DFU/WSU/SEU/SDA, RPG II, BASIC and its help, DisplayWrite/36 with the English dictionary, Query/36, PC Support/36, tape support (feature 6144) and communications (feature 6047) with OLPD, all at R5 M1 from the 5.25-inch 5.1 set; COBOL, MSRJE and DSPT at R5 M0 (substitutions, below). It also writes the communications members for snusnu and the APING program for BASIC (below) | additional SSP support (feature 6101: no 5.25-inch copy, and SSP 5.1 on the 5364 takes the + for the 8-inch one but asks for no diskette and installs nothing), 3270 emulation (no 5.25-inch copy; the only 8-inch capture has an unreadable sector), FORTRAN, Assembler, DSU (only at Release 7.5), BGU/36 (bitsavers has only the 1984 PRPQ 5799-BNW, 8-inch; on the 8-inch R5 M1 it installs as 5727-BG1, but MENU BGU then fails with SYS-2704), PS/36, SSP-ICF, C&SM, DDM, LAN, Software Distribution Support (no diskettes), POP, VASP, 5250 emulation, DW/36 Getting Acquainted (not installed through CNFIGSSP) |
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
case: its lost sectors hold the texts of SYS-5676 and SYS-5677, so STOP
SYSTEM shows SYS-5542 "MIC number 5676 not found" and "MIC number 5677 not
found". R4's volume 13 is the other: its lost
sectors are inside #ONLPD, so the apply reports SYS-2520 "#ONLPD --Invalid
directory entry in this file", and option 2 leaves online problem
determination out. The end of the run lists every such
workaround. A licensed program whose only diskette is damaged is skipped,
with the reason.

### The end of the run

```text
autoinstall: installed: RPG II (5727-RG6)
...
autoinstall: substitution: COBOL: 5727-CB1 R5 M0 (owner 5727CB1R590, a 5.25-inch copy in Software1): no R5 M1 COBOL is on bitsavers
...
autoinstall: skipped: FORTRAN, Assembler, DSU (...)
autoinstall: done: 16 licensed programs installed and the system powered off; 'ipl' starts it
```

To shut down, `autoinstall` presses Sys Req for console mode, enters STOP
SYSTEM on its command line, and waits for SYS-5677 "STOP SYSTEM command has
completed" before it powers off. SSP sends SYS-5677 to the console's message
log and lights the console's message-waiting indicator; console mode shows
the message once the console is read again, so `autoinstall` presses Enter
whenever the indicator is on, for up to 300 seconds.
On the microcode CSP Sys Req takes effect at the next Enter, so `autoinstall`
presses Enter once more to bring console mode up.

For the communications features on the 8-inch releases, and what works on
them, see "Which releases can use a line" in [snusnu-link.md](snusnu-link.md).

### Substitutions

SSP 5.1 exists on bitsavers twice: the 8-inch set (5727-SS1 R5 M1) for the
5360 and 5362, and the 5.25-inch set (5727-SS6) for the 5363 and 5364.
`r5.1` installs the 5.25-inch set, whose own copies of BASIC, Query/36 and
DisplayWrite/36 run at R5 M1, and takes each program the set lacks from
another copy, after checking that it runs on the 5364. CNFIGSSP checks a
diskette's volume ID and files, not the owner field that names the set, so
those diskettes go in exactly as bitsavers has them, under the label SSP
5.1 asks for. A program taken from outside the release's own set is a
substitution: `autoinstall programs r5.1` shows each one with its source
and the reason, and the end of the run lists them (`substitution:`). Today:

| Program | Taken from | Why |
|---|---|---|
| COBOL | 5727-CB1 R5 M0, a 5.25-inch copy in `IBM_System_36_5.1_Software1.zip` | no R5 M1 COBOL is on bitsavers |
| MSRJE (SSP 5.1 feature 6050) | 8-inch R5 M0, feature 6004 | no 5.25-inch copy exists |
| Display station pass-through (SSP 5.1 feature 6090) | 8-inch R5 M0, feature 6079 | no 5.25-inch copy exists |

### The machine model

The installed disk remembers the machine. `attach disk0 <disk>` and `ipl`
with no `set machine model` IPL as the model the installation used: SIM/36
reads the system identity from the disk's unit definition table (`show
machine` says "chosen by disk"). The `autoinstall_offline` gate checks this.

### Communications for snusnu

`r5.1` installs every communications feature on bitsavers (base, X.25,
extended and asynchronous communications, DSPT, MSRJE) and then runs
CNFIGICF to write two members in `#CNFGLIB`, with the values of snusnu's
System/36 guide, and enters the APING program in BASIC and saves it as
member `APING` in `#LIBRARY`. It also sets line 1 nonswitched with `SETCOMM
1,NONSWTCH,NOCLOCK` (the generation leaves its line type NONE, and ENABLE
would answer SYS-7914 "Line is not configured on the system"), then stops
the system and IPLs it so the setting takes effect:

| Member | What it is | Values |
|---|---|---|
| `APPCLINE` | SNA/SDLC line member, APPC | primary, nonswitched, local station XID `05D01`; remote system `SVC` (peer, station `01`, block ID `FFF`, XID `12345`) |
| `APPCSUBS` | APPC subsystem on `APPCLINE` | local location `SIM36`; remote location `PING` on `SVC`, activated at ENABLE, session group `*BLANK` |

To use them, give line 1 your snusnu router token and names, IPL, and enable
the subsystem (see [snusnu-link.md](snusnu-link.md) for the token and URL):

```text
sim36> attach disk0 ssp51.img
sim36> set line1 snusnu on
sim36> set line1 snusnu-token env:SNUSNU_TOKEN
sim36> set line1 snusnu-cp SIM36
sim36> ipl
```

`snusnu-cp SIM36` takes the NETID the concentrator assigns to your token
(`NETID.SIM36` also works). The line calls `SNUSNU.PING` unless
`snusnu-partner` names another partner. Then, signed on:

```text
ENABLE APPCSUBS,#CNFGLIB,1
STRTGRP PING
```

`ENABLE` opens the line and `STATUS SUBSYS` shows `APPCSUBS` enabled.
`STRTGRP PING` then starts the session group with `SNUSNU.PING`, the
System/36 being the primary station over the link: `STATUS APPC,PING`
shows `*BLANK Started` with one active local session (see "Which releases
can use a line" in [snusnu-link.md](snusnu-link.md)).

`APING` tests the link: with `APPCSUBS` enabled, start BASIC and run it.

```text
BASIC
LOAD APING
RUN
```

It opens a session to remote location `PING`, starts `APINGD` there and
echoes a record. A working link prints `PING OK`; a failure prints
`ERROR` with the return code. The program is ours (SIM/36's), not IBM's.
On SSP 5.1 the evoke ends with `ERROR 55 RC 80C1` ("mapped conversation
not allowed"): mapped conversations need SSP-ICF base (its overlay
`$IRMAP`), and no bitsavers 5.1 set carries it, so this installation does
not have it. The session group itself works.

`STATUS COMM` shows line 1 as NONSWITCHED; `--check` confirms that it still
does after Query/36 and DisplayWrite/36 have run.

## What it needs

- **A fixed disk on disk0.** `autoinstall` installs on the disk you attach.
  Without one it stops and tells you how to make one:
  `create disk0 <file> 200M`. A release wants at least 200 MB; a `-csp`
  one wants exactly 60M or 120M.
- **Permission to erase it.** If the disk already holds data, or a machine is
  constructed, `autoinstall` asks before it erases the disk or resets the
  machine. In a command file or piped input it cannot ask, so it refuses
  unless you add `--yes`. This is the same rule `create` follows.
- **The stations the release needs.** The default configuration has them.
  Every release prints to a system printer at station 0.1.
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
   puts volume 1 in the drive, and IPLs. A `-csp` release runs the customer
   setup first and then reloads from volume 1.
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

`fetch firmware` uses the same cache for the IPL ROS files of the
hardware control storage processor; see [firmware.md](firmware.md).

## Volume gates

Most of SIM/36's own tests that need a System/36 volume run on volumes
`autoinstall` builds from the bitsavers media, so they need no licensed
image:

```sh
SIM36_AUTOINSTALL_MEDIA=<folder with the bitsavers files> ctest --preset linux -L autoinstall
```

### How a gate gets its volume

- The fixture `autoinstall_volume_<release>` installs a release with its
  licensed programs into `<build>/autoinstall-volumes/<release>.img`,
  offline, from the files in `SIM36_AUTOINSTALL_MEDIA`. For `r5` that takes
  about five to seven minutes. The volume is kept for later runs; delete it
  to build it again. Without the media the fixture is skipped, and so are
  the gates, unless `SIM36_VOLUME` names a volume they can use instead.
- For `r5` the fixture then uses CNFIGSSP to add display stations at 0.1 to
  0.6 and to move the system printer to 1.0
  (`test/autoinstall-volume-setup.py`): the sign-on gates need those
  displays. The other releases keep SSP's own configuration: the console at
  0.0 and the system printer at 0.1.
- The fixture `autoinstall_volume_r5p` (`test/autoinstall-volume-variant.sh`)
  derives a variant from `r5.img` instead of installing again: a copy that
  CNFIGSSP gives the shipped printer topology, the system printer at 0.1
  and displays at 0.2 to 0.6 (`etc/sim36.sim`). It takes about 15 seconds.
  The gates pick `r5p` like a release.
- The CMake cache variables `SIM36_GATE_VOLUME_RELEASES` (default `r5`) and
  `SIM36_AUTOINSTALL_VOLUMES` choose which releases the fixtures build and
  where the volumes go. `r5p` is built whenever `r5` is. The nightly run
  also builds `r1` and `r2`: no gate uses them, but the fixture installs
  without `--check`, as a user does.
- Each gate names the releases it runs on, best first
  (`sim36_autoinstall_gates` in `CMakeLists.txt`). `test/gate-volume.sh` and
  `test/sim36env.py` pick the first one whose volume exists, else fall back
  to `SIM36_VOLUME`. The gate prints the choice as `volume: r5` or
  `volume: licensed`. ctest runs a gate once, on that first volume; the other
  releases it lists are ones it has been checked on. To run it on one of
  those, run its script by hand with `SIM36_GATE_RELEASES=<release>`, and
  `SIM36` and `SIM36_AUTOINSTALL_VOLUMES` set.
- `SIM36_VOLUME_SOURCE=licensed` makes the gates use `SIM36_VOLUME` even when
  an autoinstall volume exists. `SIM36_VOLUME_SOURCE=autoinstall` makes them
  use only autoinstall volumes.

Two helpers keep the gates independent of what one SSP has on disk:

- `test/s36signon.py` holds the sign-on dialogues for every volume the
  gates run on. A fresh volume's date was never set, so even an unattended
  IPL stops at the console's IPL SIGN ON. SSP 7.5 asks nothing. The
  messages, the IPL OVERRIDES MENU and the field rows also differ between
  them.
- `test/gate_content.py` makes the user content a gate needs on the guest
  through SSP's own commands: a library, a source member and a procedure
  member entered with SEU, and a disk file made with FROMLIBR. A volume
  fresh from autoinstall has none. The volume is attached as an overlay, so
  nothing reaches the image.

### The gates and their releases

| Releases, best first | Gates |
|---|---|
| `r5`, `r5.1`, `r4`, `r3` | `action_controller`, `call_transfer_registers`, `command_files`, `config_volume`, `csp_query_transient`, `disk_write_wrap`, `ipl_command`, `live_monitor`, `no_return_transfer`, `task_termination_probes`, `panic_command`, `print_buffer`, `printer_seam`, `program_block_svcs`, `relocating_loader`, `resource_svcs`, `snapshot`, `storage_svcs`, `system_queue_ownership`, `system_queue_space`, `show tape0`, `tape_operator`, `tape_svc`, `task_creation`, `task_dispatcher`, `timer_expiry`, `timer_op20`, `timer_op38`, `timer_transient`, `udt_walk`, `volume_inspection`, `work_area_svcs`, `workstation_actions`, `workstation_seam`, `wsc_config` |
| `r5`, `r4`, `r3`, `r5.1` | `cnfigssp_print_regression`, `cnfigssp_tn5250_printer_regression` |
| `r5`, `r4`, `r3` | `atr_ownership`, `ipl_source`: they follow the IPL on the `advanced36` machine, where SSP 5.1 stops at once (MIC 0239) |
| `r5` | `catalog_regression`, `compress_condense_regression`, `create_media_volume`, `diskette_round_trip`, `diskette_write_protect`, `ipl_main_session`, `ipl_unattended_main_session`, `list_all_regression`, `machine_lifecycle`, `multi_session_signon`, `print_key_screen`, `startrek_acceptance` (also needs `FUNLIB_DIR`), `station_multiplex`, `station_power_cycle`, `stop_system_message_waiting`, `twx1_as36_devices`, `twx1_as36_signon`, `wide_listing_regression`: they sign on displays at 0.1 and up, or print to 1.0, which only the `r5` fixture configures |
| `r5p` | `history_regression`, `ipl_printer_rebuild`, `printer_topology` |

### End-to-end gates

The end-to-end gates (`test/e2e-*`, the label `e2e`) drive the guest as an
operator would, on autoinstall volumes only. They never use the licensed
volume. Each one belongs to one tier:

| Tier | Runs | Gates |
|---|---|---|
| `e2e-pr` | every CI run, pull requests included | `e2e_compile_run_print` (`r5`: SEU, RPGC and the RPG II report read back from the printer), `e2e_panic_under_load` (`r5`: `panic` during an RPGC compile) |
| `e2e-main` | pushes to main and the nightly run | `e2e_lpp_smoke` (`r5`: `autoinstall check`) |
| `e2e-nightly` | `.github/workflows/nightly.yml` only | `e2e_compile_run_print_basic` (`r5.1`: BASIC's PRINT to the printer), `e2e_lpp_smoke_r5_1`, `e2e_release_matrix_r3`, `e2e_release_matrix_r4`, `e2e_release_matrix_r5` and `e2e_release_matrix_r5_1` (sign on, STATUS USERS, STOP SYSTEM), `e2e_mlca_link_r51` (`r5.1`: the MLCA link to a snusnu QA concentrator) |

### Gates that still need the licensed SSP 7.5 volume

These gates have the label `volume` but not `autoinstall`
(`ctest -L volume -LE autoinstall`):

- `comm_line` drives the Advanced/36's IOP form of SVC 44: power-on
  describes line 1 in the unit definition table and SSP's STATUS COMM
  shows it. That code runs only under SSP 7.5 on an Advanced/36. SSP 5.1
  reaches a communications line only as a 5364, through the MLCA form,
  which `mlca_enable` and `e2e_mlca_link_r51` cover.
- `comm_enable` and `snusnu_s36_pair` need `SIM36_COMMS_VOLUME`: an SSP 7.5
  volume whose `#CNFGLIB` has an APPC subsystem on an SDLC line, made with
  CNFIGICF. SSP-ICF APPC needs `$IRMAP`, which the bitsavers media do not
  have, so no autoinstall volume can enable an APPC subsystem. Without that
  volume these gates are skipped.
- `ssp75_lpp_regression` (also labelled `lpp75`) drives the licensed
  programs installed on the SSP 7.5 volume as an operator would, with our
  own programs and text (`test/ssp75-lpp-regression.py`). SEU enters
  members and extends one. RPGC and COBOLC compile members, and OCL runs
  them. POP lists, browses and edits the library. BASIC runs, SAVEs and
  LOADs a program. Query/36, IDDU, SDA, DFU and WSU start. On the console,
  DisplayWrite/36 creates, saves and revises a document, and the gate then
  prints it to the system printer W2. A second print, taken with option 6
  inside Work with documents, checks folder sharing: the print job opens
  the folder the DW/36 session still has open and stops at TXT-0802
  (printer P1 not supported), never at TXT-0019 (folder in use); the gate
  then cancels it. It takes about two minutes:

  ```sh
  SIM36_VOLUME=/path/to/ssp75.img ctest --test-dir build/linux -L lpp75 --output-on-failure
  ```

  To run it against another build's binary, call the script directly:
  `SIM36=<build>/sim36 SIM36_VOLUME=<volume> sh test/ssp75-lpp-regression.sh`
  (set `S36_PORT_BASE` when you are outside ctest's network namespace).

The A/36-only paths that no autoinstall volume reaches, such as the unit
definition table records only an Advanced/36 writes, transient 3E and the
date and time an attended SSP 7.5 IPL sets, are unit tests on synthetic
input (`tests/Advanced36OnlyTests.cpp`). They need no volume.

### In CI

- The ci workflow builds the `r5` volume (and `r5p` from it) on every run,
  pull requests included, and runs the `autoinstall` gates and the `e2e-pr`
  tier; pushes to main add the `e2e-main` tier. Its Linux job never fetches
  the licensed volume, so the gates that need it skip there. Its Windows job,
  on pushes to main in this repository only, attaches the licensed volume and
  runs every volume gate on it (Windows builds no autoinstall volume), prints
  no test output then, deletes the media checkout as soon as the image is
  expanded and the image itself at the end of the job, whatever the result.
  It caches only the downloaded media and builds the volumes afresh each run.
  The volumes are deleted at the end of the job and never uploaded.
- The nightly workflow (`.github/workflows/nightly.yml`) builds `r3`, `r4`,
  `r5` and `r5.1` and runs every `autoinstall` and `e2e` gate, the
  `e2e-nightly` tier included. It never fetches the licensed volume.
- The SonarQube workflow (`.github/workflows/sq.yml`) runs the same gates
  for coverage. On pushes to main in this repository only, its separate
  `licensed` job is the one place on Linux that fetches the licensed volume:
  it runs the gates that still need it (`ctest -L volume -LE autoinstall`),
  with no test output in the log, deletes the image and hands over only its
  line counts, which are merged into the coverage report.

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
autoinstall check <release> [--verbose]
autoinstall <release> [--yes] [--offline] [--download-only] [--verbose] [--check]
set autoinstall cache <dir>|default
```

| Option | Effect |
|---|---|
| `--yes` | Erase a disk that holds data and reset a constructed machine without asking. |
| `--offline` | Never download; the cache must already hold the files. |
| `--download-only` | Download and verify the media, and stop. |
| `--verbose` | Report every key, typed field and inserted volume. |
| `--check` | Before the shutdown, use the main licensed programs: SEU enters an RPG II member HELLO in a new library SIM36CHK, RPGC compiles it and OCL runs it, then Query/36 and IDDU start. On `r5` and `r5.1`, SEU also enters a COBOL member HELLOC that COBOLC compiles and OCL runs (SIM36CHK then gets 40 blocks), and DisplayWrite/36 shows Work with documents and opens the editor on a new document SIM36CHK, which it ends without saving; on `r5.1` BASIC also prints 6*7 and loads APING. On `r1` to `r4` the checks follow what each release installs: SEU, RPGC and SDA on all four; on `r3` also a COBOL member compiled with COBOLC and run, Query/36, IDDU (`IDDUDFN`) and DisplayWrite/36 (`TEXTDOC`); on `r4` also IDDU. Any SSP message on the way fails the run. The library stays on the disk. CI uses this. |

`autoinstall check <release>` runs the same licensed-program checks on a
system that release already installed, without installing anything: disk0
(attached in any mode; `overlay` keeps the check's library off the image)
is IPLed attended, the console answers the IPL sign-on as the installation's
last sign-on did, and the success check, the `--check` steps and the STOP
SYSTEM shutdown follow. It fails the same way the installation would, with
the step and W1's screen. The `e2e_lpp_smoke` gate runs it on the gate
volumes.

## Adding a release

Each release is one `ReleaseDefinition` in `src/Install/Releases.cpp`. It is
data, not code, and holds:

- the id, title, release and modification;
- the machine model, the CSP type, the minimum disk size, the required
  stations and, where needed, the IPL date;
- the files, each with its URL, SHA-256 and size;
- which ZIP member is which volume;
- the expected `SYS-nnnn` messages and the steps;
- the licensed programs: the CNFIGSSP items to mark, the "has been
  installed" messages to see, or the reason a program is skipped;
- known damage on a diskette and the one symptom it may cause;
- the success check, the licensed-program checks and the shutdown.

A `-csp` variant is not written out again. `withCsp()` makes it from a
release's definition and a `CspRoute`: the setup diskettes, the setup's steps,
the disk sizes, and what the route answers or leaves out differently. The
variant's id, title, model, firmware and shutdown follow from that, and its
waits are three times as long.

A definition whose installation isn't proven yet has the status `Blocked` and
a reason; a `-csp` one may leave its setup empty. Only `Works` releases are
listed and installed.

The unit tests check every definition. For example, each volume must have a
source, each file a well-formed pin, and each model must exist. CI
(`.github/workflows/autoinstall.yml`) installs every release whose status is
`works`. Changing a definition to `works` adds it to CI. A pull
request installs only the latest release, `r5.1` and `r5.1-csp`; the weekly
run installs all. To try them all sooner, start the workflow by hand on your
branch.

The test gate `autoinstall_offline` runs a full installation from a local
copy of the media, with `--offline`. Set `SIM36_AUTOINSTALL_MEDIA` to a
folder that holds the bitsavers files, and optionally
`SIM36_AUTOINSTALL_RELEASE` to the release (default `r5.1`). After the installation the gate attaches the disk in a new session and IPLs it with no machine model set; it must run as the model the installation used, chosen from the disk. The gate is skipped when a file the release needs isn't in the folder.

`autoinstall_csp_offline` (labels `firmware` and `slow`) is the same gate for
`r5.1-csp`; the folder must also hold the 5362 ROS, `8264791.bin`. It saves the
configuration after the installation, and `test/autoinstall-saved-ipl.sh` loads
that in a new process and IPLs it to the IPL sign-on. The base SSP takes some
12 minutes, and the test's limit is two hours.
