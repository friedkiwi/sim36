### Changes
- Breaking: every monitor command is now a verb, then a device or object, then
  its parameters. The forms that put the object first are removed, not kept as
  aliases; each gives an error that names the new form (`diskette eject: use
  'eject diskette0'`). Change your command files as in the table below.
  `docs/command-syntax.md` is the reference.
- `eject` is another name for `detach`: `eject diskette0`, `eject tape0`.
- `attach diskette0` and `attach tape0` replace `diskette insert` and `tape
  load` on a running machine. A medium that cannot be used is now an error,
  so a command file stops there. `ro` or `rw` counts for that medium only: a
  later `attach` without a mode is read-write, unless `set diskette0 readonly`
  or `set tape0 readonly` says otherwise.
- `create tape0 <path> <volid> [owner]` replaces `tape init`. It also attaches
  the tape, and asks before it overwrites one.
- `vtoc disk0|diskette0|tape0` refuses a word it does not know.
- `help` has one line for each form, and a list of what `show` takes.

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
  | `sector` | `show disk0 sector <n> [count]` |
  | `sector <n> <offset> <hex>` | `write disk0 sector <n> <offset> <hex>` |
  | `sector map` | `show disk0 map` |
  | `diskread` | `read disk0 <sector> [count]` |
  | `lib` | `show lib <name> [count]` |
  | `lib cs` | `show lib cs [id]` |
  | `panel` | `show panel` |
  | `panel function` | `set panel function <1-E>` |
  | `panel key` | `set panel key normal\|service\|manual` |
  | `panel enter` | `set panel data <hex>` |
  | `panel clear` | `clear panel` |
  | `panel press` | `press panel load\|start\|stop\|enter` |
  | `console` | `show console` |
  | `console screen` | `show console screen [blocks]` |
  | `console fields` | `show console fields` |
  | `console clear` | `clear console` |
  | `console type` | `type console <text>` |
  | `console put` | `put console <row> <col> <text>` |
  | `console send` | `send console <key>` |
  | `console sysreq` | `send console sysreq` |
  | `console attn` | `send console attn` |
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

### Testing
- `tests/CommandSyntaxTests.cpp` checks every command against the rule, and
  that the error for each removed form names a command that exists.
- The 5362 install gate gives each of its parallel emulators its own network
  namespace. They could meet on port 2300 and fail the gate.
