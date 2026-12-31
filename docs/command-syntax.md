# Command syntax

**Every command is a verb, then a device or object, then parameters.**

```text
attach diskette0 work/SSP01.img ro
eject diskette0
show tape0 files
set panel function 2
```

- The verb says what happens: `show`, `set`, `attach`, `create`, `read`, ...
- The object says to what: `disk0`, `diskette0`, `tape0`, `panel`, `console`,
  a station such as `0.4`, or a kind of thing such as `snapshot` or `firmware`.
- Everything that displays state is `show <object>`.
- One action has one verb. A new command uses an existing verb if one fits.
- An object is never a command of its own.

`help` lists every form. `src/Monitor/CommandRegistry.cpp` is the one table
behind `help`, tab completion and the errors for removed forms;
`tests/CommandSyntaxTests.cpp` checks it against the rule.

## Media, in short

| Command | What it does |
|---|---|
| `attach diskette0 <image> [ro\|rw]` | puts a diskette in the drive; one already in it is taken out |
| `attach tape0 <path> [ro\|rw\|new]` | mounts a tape; `new` creates a blank one |
| `eject diskette0`, `eject tape0` | takes the medium out; `detach` is the same command |
| `show diskette0`, `show tape0` | the drive, its medium and its mode |
| `vtoc disk0`, `vtoc diskette0`, `vtoc tape0` | the volume label and directory |
| `export diskette0 <file.imd> [--yes]` | writes the diskette, with its changes in memory, to an ImageDisk file |
| `create disk0\|diskette0\|tape0 <path> ...` | writes a blank medium and attaches it |

Without a mode, `attach diskette0` and `attach tape0` are read-write, or as
`set diskette0 readonly` and `set tape0 readonly` last said. A mode on
`attach` counts for that medium only. A medium that cannot be used is an error, and a command file stops there.

## Removed forms

These were removed, without aliases. Each one gives an error that names the
new form: `diskette eject: use 'eject diskette0'`.

### Diskette

| Old | New |
|---|---|
| `diskette` | `show diskette0` |
| `diskette insert` | `attach diskette0 <image> [ro\|rw]` |
| `diskette eject` | `eject diskette0` |
| `diskette vtoc` | `vtoc diskette0` |
| `diskette files` | `show diskette0 files` |
| `diskette map` | `show diskette0 map` |
| `diskette modules` | `show diskette0 modules [name\|id]` |
| `diskette extract` | `extract diskette0 <name\|id> <file> [text]` |
| `dsktread` | `read diskette0 <c> <h> <r> [count]` |
| `dsktwrite` | `write diskette0 <c> <h> <r> <hex>` |

### Tape

| Old | New |
|---|---|
| `tape` | `show tape0` |
| `tape load` | `attach tape0 <path> [ro\|rw\|new]` |
| `tape unload` | `eject tape0` |
| `tape init` | `create tape0 <path> <volid>` |
| `tape position` | `show tape0 position` |
| `tape files` | `show tape0 files` |
| `tape vtoc` | `vtoc tape0` |
| `tape rewind` | `rewind tape0` |
| `tape space` | `space tape0 block\|file <n>` |
| `tape mark` | `mark tape0 [n]` |
| `tape wrap` | `set tape0 wrap on\|off` |

### Disk

`read` and `write diskette0` go through the guest's supervisor calls. `show disk0 sector` and
`write disk0 sector` work on the image itself.

| Old | New |
|---|---|
| `sector` | `show disk0 sector <n> [count]` |
| `sector <n> <offset> <hex>` | `write disk0 sector <n> <offset> <hex>` |
| `sector map` | `show disk0 map` |
| `diskread` | `read disk0 <sector> [count]` |
| `lib` | `show lib <name> [count]` |
| `lib cs` | `show lib cs [id]` |

### Panel and console

| Old | New |
|---|---|
| `panel` | `show panel` |
| `panel function` | `set panel function <1-E>` |
| `panel key` | `set panel key normal\|service\|manual` |
| `panel enter` | `set panel data <hex>` |
| `panel clear` | `clear panel` |
| `panel press` | `press panel load\|start\|stop\|enter\|select\|input <1-4>` |
| `console` | `show console` |
| `console screen` | `show console screen [blocks]` |
| `console fields` | `show console fields` |
| `console clear` | `clear console` |
| `console type` | `type console <text>` |
| `console put` | `put console <row> <col> <text>` |
| `console send` | `send console <key>` |
| `console sysreq` | `send console sysreq` |
| `console attn` | `send console attn` |

### Snapshot, firmware, guest storage, settings

| Old | New |
|---|---|
| `snapshot` | `show snapshot <file>` |
| `snapshot save` | `save snapshot <file>` |
| `snapshot load` | `load snapshot <file>` |
| `snapshot dump` | `dump snapshot <file> [cs] <address> [length]` |
| `snapshot extract` | `extract snapshot <file> <section> <out>` |
| `firmware` | `show firmware [<model>]` |
| `firmware fetch` | `fetch firmware <model>\|all` |
| `firmware load` | `load firmware <model>` |
| `firmware extract` | `extract firmware <model> <file>` |
| `loadfile` | `load main <file> <address>` |
| `loadfile cs` | `load cs <file> <address>` |
| `savemain` | `save main <file>` |
| `savemain cs` | `save cs <file>` |
| `listener-auto-signon` | `set machine listener-auto-signon on\|off` |
| `load <library> <member>` | `load member <library> <member>` |

### Displays

Every state display is a `show` object. A name that also has actions keeps them under their own verbs (next table).

| Old | New |
|---|---|
| `stations` | `show stations` |
| `addrmap` | `show addrmap <path> [disp] [read\|write]` |
| `ace` | `show ace <address>\|queue <n>` |
| `iob` | `show iob <address>` |
| `tu` | `show tu <address>` |
| `tub` | `show tu <address>` |
| `sched` | `show sched` |
| `timers` | `show timers` |
| `comm` | `show comm` |
| `actions` | `show actions` |
| `tasklist` | `show tasklist [current\|id\|address]` |
| `mapstate` | `show mapstate [current\|id\|address]` |
| `sqsstate` | `show sqsstate [all\|address]` |
| `residency` | `show residency program\|transient ...` |
| `wddqstate` | `show wddqstate` |
| `allocchain` | `show allocchain <id\|address>` |
| `modules` | `show modules [active\|loaded\|name]` |
| `modstorage` | `show modstorage` |
| `tutopology` | `show tutopology` |
| `cptcstate` | `show cptcstate <id\|address> [classify]` |
| `svtubstate` | `show svtubstate` |
| `wsscan` | `show wsscan` |
| `wsstate` | `show wsstate` |
| `wscontract` | `show wscontract [station]` |
| `wsconfig` | `show wsconfig` |
| `smf` | `show smf [id\|address]` |

### Stations, printers, research and tests

| Old | New |
|---|---|
| `timers service` | `service timers` |
| `wsstate watch` | `watch wsstate` |
| `wsstate clear` | `watch off` |
| `wscontract watch` | `watch wscontract [station]` |
| `wscontract trace` | `trace wscontract <station> on\|off` |
| `wscontract clear` | `watch off` |
| `wsconfig set` | `set wsconfig <id> message-session\|physical` |
| `wsoutput` | `set station <station> render\|invite-read <mode>` |
| `wswrite` | `write <station> <data>` |
| `wsformat` | `write <station> format [sector] [count]` |
| `wsread` | `read <station>` |
| `wsinput` | `send <station> input <opcode> [hex]` |
| `wsinvite` | `invite <station>` |
| `wsioch` | `call svc 42\|43 <cmd> [len] [unit]` |
| `prtwrite` | `write <printer> <data>` |
| `prtend` | `end <printer>` |
| `smf size1` | `post smf size1` |
| `smf size5` | `post smf size5` |
| `smf start` | `post smf start` |
| `smf retrieve` | `post smf retrieve` |
| `smf stop` | `post smf stop` |
| `wspost` | `post event <task> <type> [ublk]` |
| `postrk` | `post router-key <task> <key> [ublk]` |
| `wspresent` | `post present-task <task> [ublk]` |
| `wspresentst` | `post present-station <station>` |
| `wspresentws` | `post present-unit <ublk>` |
| `wshri` | `post hri <station>` |
| `wsaid` | `post aid [station] [both\|byte\|interrupt]` |
| `wsaid configure` | `set wsaid exact\|configured\|deferred\|off` |
| `wsoc` | `set wsoc <station> active\|inactive` |
| `wsuser` | `set wsuser <station> <name>` |
| `wsattach` | `attach tu [address]` |
| `signonstmt` | `post signon-statement [address]` |
| `signoncmd` | `post signon-command [address]` |
| `consoleelem` | `post console-element [address]` |
| `consolemsg` | `post console-message <task> <type>` |
| `callssp` | `call ssp ...` |
| `xferid` | `call svc 04 <id>` |
| `selftest` | `test cpu` |
| `conformance` | `test ipl` |
| `tapetest` | `test tape [dir]` |
| `tapesvc` | `test tape-svc [dir]` |

## Kept

These already followed the rule, or have no object to name.

| Command | Why it stays |
|---|---|
| `show`, `set`, `get terminal`, `save config`, `remove station`, `disconnect station`, `disconnect client`, `create`, `attach`, `detach`, `export` | a verb and its object |
| `do <file>` | the file is the object |
| `help`, `quit`, `panic` | the emulator itself |
| `ipl`, `start`, `stop`, `step`, `wait`, `reset`, `boot` | the machine is the only object; `reset station` names one display instead |
| `autoinstall <release>` | always installs on `disk0` |
| `savf list\|inspect\|import <file>` | the save file is the object |
| `dump`, `poke`, `findmem`, `dis`, `watch`, `break`, `patch` | guest storage is the object unless `cs`, `csp` or `snapshot` names another |
| `breakm`, `whereis` | an SSP member, or the running task |
| `trace <classes>` | the trace classes are the object |
| `post <event>`, `test <check>` | the event or the check is the object |
| `tfrm36`, `wsqueue`, `signonreq`, `signonexp`, `xferterm`, `termscan` | experiments on guest internals; no verb describes them better |
