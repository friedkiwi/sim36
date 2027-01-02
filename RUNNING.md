# Running SIM/36

A short operator guide: build, provide a volume, IPL, and drive the SSP
sign-on from a live tn5250 client.  Everything below runs from the
repository root (or from the directory an installed archive was unpacked
into).

## 1. Build

```sh
cmake --preset linux           # or: linux-make, macos, macos-make, windows-static
cmake --build --preset linux
ctest --preset linux           # the volume gates skip until a volume is given
```

The `windows-static` preset needs Visual Studio 2022 with its v143 C++
toolset.  It builds statically linked `sim36.exe` and `sim36w.exe` (the
Windows GUI, section 3b), which run on 64-bit Windows 8 or Windows Server
2012 and later; the oldest API they import is `CreateFile2`, which minizip-ng
uses.

The traditional out-of-source flow works as well:

```sh
mkdir build && cd build
cmake ..
cmake --build .
```

Both forms use an existing `VCPKG_ROOT` when one is set.  Otherwise CMake
fetches and bootstraps the vcpkg version pinned by `vcpkg.json` inside the
chosen build directory.

`sim36 --version` prints the version, which comes from `vcpkg.json` alone.

The presets turn compiler warnings into errors; a plain `cmake ..` does not
unless `-DSIM36_WARNINGS_AS_ERRORS=ON` is given.  The `linux-sanitize` preset
builds with AddressSanitizer and UndefinedBehaviorSanitizer (clang or g++).
`-DSIM36_LTO=ON` adds link-time optimisation, as in the release binaries: a
faster emulator, and a slower link of each program.
Python 3 is needed only to run the Python-driven tests; the emulator builds
without it, and those tests are then not registered.

The tests are labelled, so one tier can be run on its own:

```sh
ctest --preset linux -L unit     # the doctest suite
ctest --preset linux -L gate     # self-contained gates: no licensed media
ctest --preset linux -L volume   # needs a volume: an autoinstall one, else SIM36_VOLUME; skipped without
ctest --preset linux -L autoinstall  # the volume gates that run on a volume autoinstall
                                     # builds: needs SIM36_AUTOINSTALL_MEDIA (docs/autoinstall.md)
ctest --preset linux -L volume -LE autoinstall  # the few that still need the licensed SSP 7.5
                                     # volume (SIM36_VOLUME, SIM36_COMMS_VOLUME)
ctest --preset linux -L media    # STARTREK: needs FUNLIB_DIR and a volume; firmware_local:
                                 # needs SIM36_FIRMWARE_MEDIA (docs/firmware.md)
```

Many tests bind fixed loopback ports (2300 for the multiplexer, 2301..2306
for the stations, and others).  How they are kept apart depends on the host,
and configuring prints which mode is in use:

- **Network namespaces** (Linux, when an unprivileged user may create user
  and network namespaces): each fixed-port test runs in a private network
  namespace with a loopback of its own, through `test/netns-exec.py`.  No two
  tests can collide on a port, so `ctest -j N` is safe, and so are several
  test suites (other build directories, other checkouts) running on one
  machine at the same time.
  `-- Test isolation: fixed-port tests run in private network namespaces`
- **Resource lock** (macOS, Windows, and Linux where user namespaces are
  disabled, restricted by AppArmor, or blocked in a container): the
  fixed-port tests share the CTest resource lock `sim36_station_ports`, so
  within one `ctest` they run one at a time while the other tests may run
  alongside them.  Two suites started at the same time can still collide on
  a port; run them one after the other.
  `-- Test isolation: fixed-port tests share the resource lock sim36_station_ports ...`

`-DSIM36_TEST_NETNS=AUTO|ON|OFF` (or the environment variable
`SIM36_TEST_NETNS=auto|1|0` when configuring) selects the mode: `AUTO`, the
default, probes the host; `ON` fails the configure if namespaces do not work;
`OFF` always uses the resource lock.  Namespaces need Python 3, which also
brings the loopback up, so neither util-linux `unshare` nor iproute2 `ip` is
required.  The test keeps your own uid inside the namespace.  If a namespace
cannot be made when the test runs although the probe passed at configure, the
test runs on the host network, one at a time across every suite of the same
user (an exclusive lock on `/tmp/sim36-test-ports-<uid>.lock`), and says so
on stderr.

`sim36_tests` run by hand (outside `ctest`) isolates itself the same way
before any test starts: a private network namespace on Linux, else the same
port lock (`SIM36_TEST_NETNS=0` asks for the lock).  Several copies can then
run at once, next to running SIM/36 instances, without meeting on a port.
The 5362 firmware gates (`test/csp-ros-5362.py`, `test/selftest-5362.py`) run
by hand put their SIM/36 runs through `test/netns-exec.py` for the same
reason.

The Linux test presets run four tests at a time (`ctest --preset linux`;
`-j N` overrides it).  A whole run takes about as long as its longest test,
the STARTREK acceptance gate (about four minutes), which starts first.

Every test also gets its own `TMPDIR` (`<build>/Testing/tmp/<test>`, emptied
at the start of each `ctest` run), so temporary files and panic dumps written
by one test never meet another's.

New tests declare what they need with `sim36_add_test()` in `CMakeLists.txt`
(documented in `cmake/TestIsolation.cmake`): `BINDS_PORTS` for a test that
binds a fixed port, `NEEDS_NETWORK` for a test that must reach the real
network (it is never put in a namespace and is labelled `network`, so
`ctest -LE network` leaves it out).

The `ssp51_install` media gate follows `docs/installing-ssp-5.1.md` from a
blank disk to a signed-on `CATALOG`.  It needs `SIM36_SSP51_MEDIA`, the
directory the bitsavers `S36-5.25.zip` was extracted into, and takes under a
minute.

The configuration gate compares `sim36 -s` transcripts against
`test/expected/config/`; after a deliberate change to a message, regenerate
them with `SIM36=build/linux/sim36 sh test/config-transcripts.sh --update`
and review the diff.

The traditional flow writes `build/sim36`.  With presets, the binary is
`build/<preset>/sim36` (`build\windows-static\Release\sim36.exe` on Windows).
The packaged archives on the releases page contain the same binary with
`etc/`, `README.md`, this file and `THIRD_PARTY_NOTICES`.

## 2. The volume and the startup command file

SIM/36 ships no System/36 volume.  `autoinstall` can build one from the
public distribution diskettes on bitsavers, fetched on your request (see
`docs/autoinstall.md`; `autoinstall list` shows the releases).  `savf import`
takes one from an OS/400 save file that holds an Advanced/36 machine (see
`docs/savf.md`).  Otherwise put a volume image at `var/as36.img`
(the appliance startup file attaches `../var/as36.img` relative to `etc/`),
or point the `attach disk0` line of your own command file at it.

```
sim36                        # reads etc/sim36.sim when it exists, then prompts
sim36 -c etc/sim36.sim       # the same, explicitly
sim36 -c machine.sim         # your own startup file
sim36 -s experiment.sim      # execute a command file and exit
sim36 -t disk,ws             # initial trace classes
```

`etc/sim36.sim` is an ordinary monitor command file: it declares station
0.0 as the console, 0.1 as a 5224 Model 1 printer writing to the monitor
console, and 0.2..0.6 as displays, then leaves you at the prompt
with the listeners open, no volume attached and no machine constructed.
`attach disk0 var/as36.img overlay` attaches the volume (writes stay in
memory and never reach the file); the appliance file does that for you.  `show config`
prints the machine as configured; `save config stdout` prints it back as a
replayable command file, and `save config <file> [--force]` writes it.

`save config` writes only what differs from a fresh session: replayed as a
startup file (`sim36 -c saved.sim`) or with `do` in a fresh session, the file
rebuilds the same machine definition.  A machine left entirely at its
defaults saves the single line `# all settings are at their defaults`.  For
example, after

```
set machine model 9402-236
set machine ipl-type attend
attach disk0 var/as36.img overlay
set station 0.3 signon-at-ipl on
set station 1.0 role display
remove station 0.6
```

`save config stdout` prints

```
set machine model 9402-236
set machine ipl-type attend
attach disk0 /path/to/var/as36.img overlay
set station default
remove station 0.6
set station 0.3 signon-at-ipl on
set station 1.0 role display
```

The rules behind it:

- Settings that follow the model are compared with what the model gives.
  `set machine model` installs a hosted model's host description (host-model,
  host-processor-feature, host-processor-model), so a 9402-236 with its own
  236/2100/440 saves only the model line; a host value is written when it
  differs from what the saved model line will install.  A model detected at
  IPL is not saved (it is detected again), and a storage size the default
  model does not take is saved as the model that takes it, the size, and
  `set machine model auto`.
- An attached medium is always written (`attach ...` with its mode); without
  one, `set disk0|diskette0|tape0` is written only for a non-default mode.
- `set terminal multiplex listen` comes before `set terminal multiplex`, and
  `set line1 none` before the line definitions.
- Stations come after the machine settings, as changes to the default
  seven-station set: `set station default` (which replaces the station set
  with the built-in one), a `remove station` for each default station that
  is gone, then only the station settings that differ.  A machine whose
  stations are the default set writes no station lines.
- A snusnu line saves its settings and an `env:` or `file:` credential
  source; a credential typed at the prompt is never saved.

> Use `overlay`, or a private copy, and never share an image or a port
> between concurrent runs.  A read-write attach takes an exclusive lock
> (`<image>.lock`) and refuses a second attach by name.  Listener ports are
> not protected; pick private ports when running several emulators.

Media commands:

```
attach disk0 <image> [ro|rw|overlay]
attach diskette0 <image> [ro|rw]      # flat diskette image
attach tape0 <path> [ro|rw|new]       # .tap (SIMH), .aws (AWSTAPE) or a tape folder
eject disk0|diskette0|tape0           # the same command as detach
show diskette0 [files|map|modules]    # the drive, or what the diskette holds
show tape0 [position|files]           # the drive, or what the tape holds
vtoc disk0|diskette0|tape0            # the volume label and its directory
read|write diskette0 <c> <h> <r> ...  # drive the diskette
rewind|space|mark tape0 ...           # position the tape
```

A missing tape path is refused unless `new` is given (`attach tape0 <path>
new`), which creates a blank image in the form its name
gives; `create tape0 <path> <volid>` writes a fresh labeled volume.  Media the
host will not let SIM/36 write is mounted read-only, with a note.  Tape image
writes go straight to the file.

Tape formats, folder-tape layout, validation, unpack/repack, extraction, and fixed-record
EBCDIC import are documented in `docs/tape-folder-format.md`.  The
standard-library-only CLI is `tools/tape-folder.py`; its synthetic tests do not
need an SSP volume.

Communications lines:

```
set line<n> sdlc                      # n = 1..8: a 2609 SDLC line on its EIA-232/V.24 port
set line<n> none                      # remove it
set line<n> snusnu on|<url>|off       # carry it over the snusnu network (section 8)
show devices                          # media and communications lines
```

The machine has no line unless one is configured.  A configured line is
described to SSP in the power-on unit definition table, so CNFIGSSP,
`STATUS COMM` and `ENABLE` see it; on a volume whose table SIM/36 did not
write, the configured lines replace that table's own line records.  The line
has no host backend yet: SSP's SVC 44 line requests are declined as a line
the machine cannot open (`ENABLE` then reports `SYS-1916 DLC open failure`).

Fixed disks and diskettes are attached read-write when the mode is omitted.
Use `ro` for media that must not be changed.

**Write-protected diskettes.** A diskette attached `ro` is a write-protected
diskette, as if its write-protect tab were set. It reads normally, so
`RESTORE`, `TOLIBR` and installs from it work. Every write that reaches the
drive (data, label, delete and format requests, and the compressed writes
of SVC 45) writes nothing and ends with completion code 45, the
drive's write-protect status. The machine keeps running, and SSP handles the
code with its own messages:

| command           | SSP 7.5 message                                     |
|-------------------|-----------------------------------------------------|
| `SAVE`            | SYS-1468 Cannot output to a write protected diskette |
| `DELETE`          | SYS-2042 Cannot delete from a write protected diskette |
| `INIT`            | SYS-2081, its write-protect message for `INIT`      |

Each message offers option 1 (retry), option 2 (end the job step) and
option 3 (cancel the job). To retry on the same diskette, make it writable
first: `attach diskette0 <image> rw` (or `eject diskette0`,
`set diskette0 writable`, `attach diskette0 <image>`), then answer 1. A job
started on another display station sends its message to the system console.

`set diskette0 readonly|writable` sets the tab for the next diskette
attached without a mode; `ro` or `rw` on `attach` counts for that diskette
only. As on a real drive, the tab cannot be moved while the diskette is in
the drive. `show diskette0` shows the mode and how many writes the drive
refused.

### Blank media: `create`

```
create disk0 <image> <size> [--yes]                          # e.g. create disk0 work/ssp51.img 200M
create diskette0 <image> 8|5.25|2D|1 [256|512|1024] [--yes]  # e.g. create diskette0 save.img 5.25
```

`create` writes a blank image and then attaches it exactly as `attach` would
(read-write). It is an action, not configuration: `save config` writes the
resulting `attach` line.

**Disk sizes.** The fixed disk is a flat array of 256-byte sectors with no
cylinder or head geometry; its size alone tells the guest how big the disk is.
Give the size in megabytes with an `M` suffix (`200M` or `200m`), where M is
1048576 bytes, or as an exact byte count. SSP needs a whole number of 10-sector
(2560-byte) blocks (otherwise it stops with SYS-2848, "number of blocks on
drive is not a multiple of 10"), so sizes in M must be a multiple of 5. The
usual System/36 sizes are 20M, 30M, 60M and 200M. For 2 GB, write `2000M`. The
largest size is 4095M, because low storage holds the disk end in 24 bits.
`create disk0 x.img 200M` makes the same 209715200-byte, 819200-sector disk
as `truncate -s 209715200 x.img`. Other suffixes (K, G, MB) are refused.

**Diskette types.** A diskette image is mountable only if its label track
(cylinder 0) has a VOL1 label, so the new diskette is written already
initialized. It has the ERMAP and VOL1 labels
(volume ID `IBMIRD`, the ID on IBM's pre-initialized diskettes), every
data-set label slot deleted, and zeroed data tracks. SSP's `INIT ...,RENAME`
or `INIT ...,DELETE` can then name it, and `SAVE` and `FROMLIBR` can write to
it. `INIT ...,FORMAT` (256-byte sectors) and `FORMAT2` (1024-byte sectors)
format it again.

| type   | media                       | label track      | data                          | bytes   |
|--------|-----------------------------|------------------|-------------------------------|---------|
| `8`    | 8-inch two-sided (5360/5362)| 26 x 128 B (FM)  | 77 cyl x 2 heads x 8 x 1024 B | 1255168 |
| `5.25` | 5 1/4-inch (5363/5364)      | 26 x 256 B       | 77 cyl x 2 heads x 8 x 1024 B | 1258496 |
| `2D`   | same as `8`                 |                  |                               |         |
| `1`    | 8-inch Diskette 1           | 26 x 128 B       | 77 cyl x 1 head x 26 x 128 B  | 256256  |

The optional sector size selects 256-byte data sectors (INIT FORMAT on a
two-sided diskette), 512-byte sectors (the layout of IBM's distribution
diskettes) or 1024-byte sectors (INIT FORMAT2, the default). The 8-inch and
5 1/4-inch types differ only in cylinder 0 head 0, whose 26 label sectors are
128 bytes on 8-inch media and 256 bytes on 5 1/4-inch media. The
Advanced/36's SSP reads and writes both.

**Confirmation.** If the image file already exists, or the slot already holds
media, `create` names what it would overwrite, detach or eject, and asks
`Continue? [y/N]` at the interactive prompt. In a command file or on piped
input it never waits for an answer: it refuses and points at `--yes`, which
confirms in advance. Without that confirmation an existing file is never
truncated. A new file is created exclusively, and a replacement is written
beside the old file and renamed over it. An image that another emulator has
attached is not overwritten.

`set machine ipl-source diskette` boots phase 1 from the `#IPLBOOT` data
set of the attached diskette instead of the fixed disk.

A diskette image is the flat sector data of its 77 cylinders. The drive
reads the layout from the VOL1 label. An image without a label mounts only
when its length matches a known layout. A zero-filled image is a new,
unformatted diskette: every read and write fails with "no record found"
until SSP formats it with `INIT volid,owner,FORMAT2` (1024-byte sectors) or
`INIT volid,owner,FORMAT` (256-byte sectors). The format rewrites the whole
image, and resizes the file when the sector size changes. To make a blank
image:

```sh
truncate -s 1255168 blank8.img     # 8-inch 2D
truncate -s 1258496 blank525.img   # 5 1/4-inch
```

With `set machine csp-type microcode` the guest formats one track at a time.
Tracks in a new sector size stay in memory until cylinders 1 to 74 are done;
then the image is rewritten. If the format stops before that, the image is
unchanged and `show diskette0` lists the tracks as `unsaved`.

`export diskette0 <file.imd> [--yes]` writes the diskette in the drive (before
IPL, the attached one) as an ImageDisk file. It includes what an image file
cannot hold: unfinished formats, deleted-data marks, and the changes made to a
mounted `.IMD`, which are in memory only. `eject diskette0`, `reset`, `quit` and
attaching another diskette print a line when they discard unsaved tracks or changes.

`set machine model <name>` chooses the System/36 machine type SIM/36 presents
to SSP: `advanced36`, `9402-236`, `9402-436`, `5360`, `5360-s3`, `5362`,
`5363` or `5364`.  Without it, `ipl` detects the model from the media: IBM's
unit definition table on the disk, else the IPL diskette's SSP product
(5727-SS1 is a `5360`, 5727-SS6 a `5364`), else the table SIM/36 wrote at the
volume's last IPL, else `advanced36`.  `show machine` says which model was
chosen and why; `docs/machine-models.md` has the details.

## 3. Run it as an appliance

```sh
sim36 -c etc/sim36-appliance.sim
```

That file includes `etc/sim36.sim`, attaches `var/as36.img` as an overlay
and ends with a bare `ipl`.  The IPL
starts execution on the guest thread and returns to the `sim36> ` prompt;
the guest keeps running across its idle waits, and a terminal that attaches
later is powered on and given a sign-on.

For a different machine, copy the command file, change its `set` and
`attach` commands, and end it with `ipl`.

### 3a. Keeping the monitor while the machine runs

`ipl` runs the freshly reset machine on a guest thread of its own.  Every
monitor command keeps working (`dump`, `show tasklist`, `breakm`, `watch`,
`save snapshot`, `put console`, `send console`, ...); each one is executed
by the guest thread at its next architected preemption point, so it sees
the same state a scripted command sees.  `stop` stops execution at a safe
point, `start` resumes it, `show status` reports which it is.

`wait idle [seconds]` blocks the monitor (not the machine) until the guest
parks in its idle wait.  It replaces guessing an instruction count with a
condition:

```
set machine ipl-type attend
ipl
wait idle 120           ; the IPL SIGN ON panel is now on the console
put console 6 56 QSECOFR
put console 16 56 090896
put console 17 56 120000
send console Enter
wait idle 120
show console
```

`put console ROW COL TEXT` types TEXT into the input field covering ROW,COL.
TEXT is quoted as every monitor argument is: unquoted words are joined by
one blank, and `;` starts a comment.  One outer pair of quotes is removed
and everything inside it is typed as it is, quotes included.  Single quotes
are literal; inside double quotes `\"` is a quote.  Outside quotes, `\'`
and `\"` type the quote itself:

```
put console 23 2 '0080 PRINT "X"'      ; types 0080 PRINT "X"
put console 23 2 "PRINT 'A;B'"         ; types PRINT 'A;B'
put console 23 2 \"QUOTED\"            ; types "QUOTED"
```

`send console sysreq` and `send console attn` press the console's Sys Req and Attn
keys, the same out-of-band requests a 5250 client sends.  `show console`
ends with `message waiting indicator is ON` while the console's indicator
is lit; SSP lights it when it queues a message for the console (STOP SYSTEM
from another display queues SYS-5677, for one), and console mode, reached
with Sys Req, shows the message.  A 5250 client attached to the console or
a display sees the indicator as its own message-waiting light.

`ipl pause` resets and performs the control storage IPL but returns before
the first guest instruction; it is the deterministic entry for `step N`, and
`start` continues normally from there.  `step`, `boot` and `reset` are
refused while execution is in progress (`stop` first).

### 3b. The Windows GUI

`sim36w.exe` is the same emulator with a window:

```
sim36w.exe [machine.sim]
```

It opens and saves the command files `sim36` uses. The display stations are
tabs; the toolbar has IPL, Start, Stop, Reset, Diskette, Tape and Panic; the
lower half of the Operator Panel tab takes every monitor command.

A station can be served to a 5250 client instead of a tab:

```
set station 0.2 access multiplex
```

`sim36` serves the stations meant for tabs through the terminal multiplexer.
`docs/gui.md` describes the whole program.

## 4. Connecting a 5250 client

The console (station `0.0`) is available through the station multiplexer
and through the monitor's `show console`, `put console`, and `send console`
commands. On an attended IPL it receives the `IPL SIGN ON` panel; on an
unattended IPL SSP completes without writing to it, and you sign on through
one of the workstations.

By default one listener, the station multiplexer on `127.0.0.1:2300`,
serves every display station.  Connect anything that speaks 5250:

```sh
tn5250 telnet://127.0.0.1:2300
```

You get a panel asking which station to connect to. Type its `port.address`
identifier, such as `0.0`, and press Enter; the field is pre-filled with
the lowest free station and the hint states the required notation. A client
that sends an RFC 2877 device name that is a station
(`tn5250 env.DEVNAME=0.2 telnet://127.0.0.1:2300`) goes straight there.
Selecting `0.0` immediately shares the console device with the monitor's
`show console` commands.

The multiplexer is not part of the machine: it comes up when configured,
with or without a constructed machine, and survives `reset` and the next
`ipl`. A client that picked `0.2` while the machine was stopped is on that
station when the guest IPLs, on the same socket.

```
set terminal multiplex off                     # one listener per station instead
set terminal multiplex listen 127.0.0.1:2400   # move the multiplexer
set station 0.3 listen 127.0.0.1:2403          # a per-station listener
remove station 0.6                             # drop a station
set station default                            # back to the built-in seven stations
set station 0.3 access listener                # this station on its own port, whatever the rest use
```

`set station <port.address> access gui|multiplex|listener|default` chooses for
one display station, and `set terminal gui on|off|default` for all that are
left on `default`. This program has no GUI terminals: it serves `gui`
stations through the multiplexer, says so once, and keeps `gui` in the
definition.

`show terminal` ends with the connected clients. Two commands act on the
client of a station, also while the guest runs:

```
disconnect station 0.2                         # hang up: SSP sees the display switched off
disconnect client 127.0.0.1:50312              # the same for one still on the station menu
reset station 0.2                              # switch the display off and on; the client stays
```

On the microcode CSP a display that was switched off answers nothing for about
6 seconds of guest time, its power-on test, and its client is blank and locked
until then. SSP then decides what happens. A display at its sign-on panel gets
the panel again. For a signed-on display SSP asks the system console: `SYS-7300
Display stn W2 not communicating with system`, options 1 and 3. Until the
reply the display stays blank. On W1 press Sys Req and Enter for the console
display, then type the message's number and the option: `01,3` ends the session
and brings a new sign-on panel, `01,1` brings the old screen back.

The console is never switched off: `disconnect station 0.0` closes its client,
and `reset station 0.0` sends the screen again.

A command file that declares any station defines the whole station set;
one that declares none gets the built-in seven.

### Displays on the microcode CSP

With `set machine csp-type microcode` each configured display is a twinax
terminal that is switched on from power-on, whether or not a client is
connected. The work station controller finds it at its `port.address`, on
ports 0 to 3, the four ports of a 5362. A station on port 4 to 7 is not
plugged in: the IPL says so, and no client is offered it. Clients connect as above. A client
that leaves does not switch the terminal off: the next one sees the screen
as it stands, a signed-on session included, so sign off first. To have fewer
terminals, use `remove station`. SSP looks for its displays at IPL: a
checkpoint saved before the terminals were there needs an IPL before SSP uses
them. The 5362 customer setup shows what it found in its checkout program,
option 1.

### Twinax terminals over TCP (TWX1)

A terminal emulator that runs a real terminal's firmware, such as em34xx,
speaks twinax rather than 5250. TWX1 carries the twinax frames of one bus
over TCP:

```
set terminal twx1 0 listen 127.0.0.1:5251      # bus 0 is a TWX1 cable
set terminal twx1 0 off                        # back to TN5250
```

The number is the bus, the port in a station's `port.address`. The listener
is up as soon as it is set, so a terminal can be connected before the IPL,
as SSP expects of its console. One client is the cable of the whole bus and
may answer for any of its seven addresses. Nothing says what is connected:
the work station controller finds out by polling, as it does on hardware.
A client that connects or hangs up is a cable plugged in or unplugged, and
with no client the bus is silent. Each connect and hang-up is printed with
its reason, with no trace class on. A client that takes more than 5 seconds
to answer a message is unplugged.

On the microcode CSP the messages to a client go out in real time, as the
terminal's own timers need. The rest of the machine runs at full speed, so
the parts of an IPL that do not use the terminal take less time than on a
real 5362.

Connect the terminal before the IPL of the 5362 customer setup diskettes
(DSKT01 to DSKT03), and leave it connected until the setup ends. The setup
program halts with a processor check (SRC A1C1 or A1C2) when its console
stops answering or is powered on again, and only a new IPL gets past that.
For the same reason a checkpoint saved during the setup cannot go on at a
TWX1 terminal; load it with the built-in console. SSP sets a terminal that
comes back up again by itself.

A TWX1 bus has no TN5250 stations, and with bus 0 on TWX1 there is no
built-in console: the console commands need the terminal instead. `show
terminal` lists the listeners and `trace ws` the messages. On the microcode
CSP IBM's controller code drives the bus; on the Advanced/36 CSP SIM/36's own
controller does ([docs/twinax-controller.md](docs/twinax-controller.md)), and
`show stations` shows what it found at each address. TWX1 has no sign-on or
encryption, so keep it on the loopback address or a network you trust.

### Screen size: 24x80 or 27x132

SSP decides how big a display station's screen is from the device code
**its own configuration** (CNFIGSSP) gives the station, not from the
terminal.  For a station configured as a 3180 Model 2 (device code `11`),
SSP shows listings (`SYSLIST CRT`) and some displays on 27 rows of 132
columns: it sends Clear Unit Alternate, and Clear Unit to go back to 24x80.
Real hardware works the same way: SSP does not ask the display what it can
do, so the configured device code has to match the display on the cable.

The TN5250 client says what it is in the terminal type it negotiates (RFC
1205 section 2).  `IBM-3477-FC`, `IBM-3477-FG` and `IBM-3180-2` are 27x132
displays.  `IBM-3179-2` (the `tn5250` default), `IBM-3196-A1`, `IBM-5292-2`,
`IBM-5291-1`, `IBM-5251-11`, `IBM-5555-B01` and `IBM-5555-C01` are 24x80.
Match the two:

- on a station SSP configures as a 3180 Model 2, use a 27x132 terminal type:
  `tn5250 env.TERM=IBM-3477-FC telnet://127.0.0.1:2300`;
- or, for a 24x80 client, give the station a 24x80 device code in CNFIGSSP
  (for example `15`, a 3196, or `25`, a 3179 Model 2).

SIM/36 passes SSP's data stream to the client unchanged whichever terminal
type it negotiated.  Changing the stream would lose columns 81 to 132 and
rows 25 to 27, and SIM/36 cannot change the size SSP chose.  Some 24x80
clients switch to 27x132 anyway; `tn5250` does.  When SSP sends Clear Unit
Alternate to a client that negotiated a 24x80 terminal type, the monitor
says so once per session:

```
station 0.2: SSP set 27x132, but IBM-3179-2 is a 24x80 display; connect as IBM-3477-FC or use a 24x80 device code
```

`show stations` shows each client's terminal type with its screen size
(`terminal IBM-3179-2 (24x80)`) and counts these requests.

The emulator's own `device-code` for a display (`set station 0.1
device-code 11`, the default) does not change this.  It is what the work
station controller reports when SSP reads the current configuration, but
SSP configures each station from its own record: with `device-code 25` on
0.1 of the r5 volume, SSP still configures 0.1 as a 3180 Model 2 and still
sends it Clear Unit Alternate.

On the microcode CSP (`set machine csp-type microcode`) the console and every
other display are twinax display stations, InfoWindow 3477s, which offer both
sizes; the work station controller's code switches them.  Its 27x132 screen reaches
`show console screen` as 27 numbered rows of 132 and a console client the same
way as above: Clear Unit Alternate and the wide screen, so connect with a
27x132 terminal type.

Printers have one output attachment. They can keep their own TN5250 listener,
write decoded output to the monitor console, or append the exact guest byte
stream to a file. The `printer` role implies the emulator's PB printer
personality; old command files that explicitly say `device-code PB` remain
accepted, but the extra setting is unnecessary:

```
set station 0.4 role printer
set station 0.4 output tn5250
set station 0.4 listen 127.0.0.1:2404
set station 0.4 output console
set station 0.4 output file spool/printer-04.bin
set station 0.4 output txtout spool/printer-04
set station 0.4 output pdfout spool/printer-04-pdf
set station 0.4 output tray spool/tray
set station 0.4 paper green
```

`file` is the legacy raw-byte output and appends every job to one file.
`txtout` decodes EBCDIC/SCS and atomically publishes one file per completed
job as `job-000001.txt`, `job-000002.txt`, and so on. Existing numbers are
never reused across emulator restarts.

A job is one SSP spool file. The emulator ends a job when SSP says so, at
the first of:

- **Clear Printer** (work station command 40). SSP's spool writer sends it
  *before* each spool file, so it ends the file printed before it.
- **The spool writer's end of queue.** When the writer has no more files
  for the printer, it closes the last one with a form feed (`0C`), then
  sends AVPP to line 1 (`34 C4 01`) as a data stream of its own. That stream,
  right after a stream that ended in a form feed, ends the job. So the last
  report appears as soon as it has printed, not when the next one starts.
- **`end 0.4`** from the monitor, for output that ends neither way.

A job that prints nothing is not written: no empty `job-NNNNNN.txt` or PDF
is created, and a TN5250 client gets no end-of-job record for it. For example,
when the writer starts, it sends AVPP to line 1 before its first Clear
Printer, and that is not a job.

This is what the writer sends, traced with `trace ws` on the r5 autoinstall
volume and on SSP 7.5 (CATALOG printed twice, and twice more while
`STOP PRT` held the queue):

```
writer starts      Put  34 C4 01                     AVPP to line 1
each spool file    Clear Printer (command 40)
                   Put  2B C8 03 40 01 34 C4 01 2B C2 02 42   set-up
                   Put  ...                         the file, in blocks
                   Put  0C                           form feed, alone
queue empty        Put  34 C4 01                     AVPP to line 1, alone
```

If two files are queued back to back, only Clear Printer comes between
them. The AVPP comes once, after the last one.

`pdfout` uses the same job boundaries and numbering to produce wide,
66-line fanfold forms with an embedded IBM Plex Mono font. Paper can be
`green` (the default), `blue`, `gray`, `orange`, or `white`. The IBM Plex
font is bundled under OFL-1.1; an IBM 1403 imitation font is not bundled
because the referenced distribution does not state a redistribution license.

`tray` keeps each job for later: a folder `job-000001`, `job-000002`, ...
with the guest's data stream in `data.scs`, unchanged, and a description in
`job.json`. The job boundaries are the same. The folder is there from the
first printed character on; a job that was cut short, for example by a
crash, keeps what had been printed. Several printers can share a tray.

`job.json` holds `format` (1), `station`, `sequence`, `state` (`printing` or
`finished`), `started` and `ended` (UTC), `title`, `pages`, `paper` and
`read`. The data stream has no title of its own: `title` is the first
printed line of page 1 that has a letter in it, and is left out when there
is none. Deleting a job's folder deletes the job.

Selecting console, file, txtout, pdfout, or tray output clears the listener; assigning a listener is
refused until output is switched back to `tn5250`. Printer slots are never
offered by the display multiplexer. A 5250 printer client such as `lp5250d`
receives RFC 2877 print records. A `tn5250` printer without a client is not
ready: the job waits, and prints when a client connects. When a `file` output
cannot be written, the monitor says so once and `show stations` shows
`cannot write`.
On the microcode CSP the printer tries again every second and goes on where
the file stopped.
`write <printer>` and `end <printer>` drive a printer from the monitor. `end` reports
"nothing printed since the last job" when there is nothing to end.

`show stations` shows which port each station is reached through and what is on
it.  Hanging up a client powers its display off: whatever the guest had
outstanding against that terminal fails with "device not attached", and the
next client on that station is a new power-on with its own sign-on.

## 5. A complete unattended session, scripted

`test/ipl-unattended-main-session.py` is the executable form of this
guide: it starts the emulator on private ports, IPLs unattended, connects
a headless 5250 client (`test/tn5250drive.py`), picks `0.1`, signs on, walks
MAIN to MENU COMMAND and PROGRAM and starts SEU.  `test/ipl-main-session.py`
does the attended form through the console.  Both run on the `r5` volume
`autoinstall` builds (docs/autoinstall.md, "Volume gates"), or on
`SIM36_VOLUME`.

## 6. Snapshots and panic dumps

`save snapshot <file>` writes the machine (main storage, registers,
control processor, scheduler, devices, stations, tape position) as a
`S36CKPT` archive; `load snapshot <file>` restores it into a machine with
the same configuration.  Live TN5250 sessions and pending host callbacks
are not serialisable.  On the Advanced/36 CSP, detach the clients of the
displays at the boundary you want, save, then reconnect after loading.  On
the microcode CSP they can stay connected: the checkpoint carries each
display's screen and the keys it holds, not the client.  There the save is
refused while a client's input (an Enter, a command key, Attn or Sys Req) has
not reached its terminal yet; let the machine run a moment and save again.
It is also refused while a TN5250 printer client is in the middle of a job; let
the machine run until the job ends.

`show snapshot <file>` lists a checkpoint's sections and marks the media
ones `(extractable)`; `extract snapshot <file> disk0|diskette0|tape0|tape0.file
<out> [--yes]` writes one of them to a host file (a folder for a folder tape)
without restoring the checkpoint, for example to compare two checkpoints'
disks.  It refuses to replace an existing `<out>` from a command file
without `--yes`.

`panic` asks two questions (what happened, how to reproduce it), writes an
owner-only zip with the configuration replay, trace settings, station
state, main storage, the runtime and control processor state, the last I/O
buffers and the deferred trace tail, prints the file name, and leaves.  With
the microcode CSP it holds each processor's registers and control storage,
and its last instructions if `trace history` was on.  With TWX1 buses it
holds each listener's last connects and hang-ups.  The
archive never contains the volume, diskette or tape media.

## 7. Tracing and inspection

```
trace csp,svc,ace,disk,ws,sched     ; trace classes; also msp, or off
trace ws                            ; the work station path only
show tasklist                       ; the SSP tasks
whereis                             ; the current member
show modules                        ; the loaded members
dump 08AB 1                         ; guest storage
show tu 00E870                      ; decoded control blocks; also iob 020600, ace 03C0
show sqsstate                       ; system queue space; also mapstate, actions
trace comm                          ; communications (SVC 44) requests and completions
trace comm-data,snusnu-frames       ; ...with payload hex dumps, and every snusnu frame
show comm                           ; the communications lines and their links
```

The communications classes, from least to most verbose: `comm` (alias
`svc44`) decodes each SVC 44 block and its completion; `snusnu` shows a
snusnu link's connection, welcome, routes, circuits and close codes;
`snusnu-frames` adds every WebSocket message by type and size; `comm-data`
adds hex dumps of the data.  Line and link state changes (line opened, link
up or down, a refused token or certificate) are printed without any trace
class, once per change.  The router token is never traced.

`help` lists every command by group; [docs/command-syntax.md](docs/command-syntax.md)
explains how they are formed and lists the names older versions used.  The trace lines name the guest
structures they decode and, where the emulator refuses something, say what
was refused and why: a refusal is a statement about what is known, not a
placeholder.

## 8. Communications lines over snusnu

Every machine has communications line 1 with nothing connected; `set line1
none` removes it.  `set line1 snusnu-token env:NAME` (or `file:PATH`) attaches communications
line 1 to the public snusnu concentrator; `set line1 snusnu <url>` picks
another.  The
token is never shown, saved, put in a snapshot or a panic dump.  See
[docs/snusnu-link.md](docs/snusnu-link.md) for every option, certificate
handling and how to test a link against a local QA concentrator.
