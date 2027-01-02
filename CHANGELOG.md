# Changelog

All notable changes to SIM/36.  Each release section is gathered from the
fragments in `changelog.d/` by `scripts/changelog.sh`; see
`changelog.d/README.md`.

## Unreleased

Changes merged since the last release live as fragments in `changelog.d/`
until the next release gathers them here.

## 0.6.1 (2027-01-02)

Fixes for Attn on the console and for the 5362's microcode, and a faster
`autoinstall`. Checkpoints from 0.6.0 load.

Known problem:

- `STOP SYSTEM`: SSP can miss its own "STOP SYSTEM command has completed"
  message (SYS-5677) when the system stops a few seconds after the console
  changes to console mode. Press Attn, then Enter, to see it.

### Fixes

- Attn and option 0 (Resume): the interrupted job gets the keys again. The
  display stayed at X System at the next key.
- DisplayWrite/36 on the console, in a terminal of the Windows GUI: text typed
  since the last key stays over Attn. It was lost.
- Console, in a terminal of the Windows GUI: the cursor stays where it was over
  Attn.
- Microcode CSP: the interrupt levels have IBM's order, level 1 first and
  level 5, the supervisor calls, last. It was the reverse. A supervisor call
  that came in the middle of the timer's handler could make the handler change
  a byte of an unrelated program. On r3-csp the COBOL compiler could then stop
  with SRC 0083.

### Changes

- `autoinstall` waits 0.3 seconds instead of 1.5 for a screen to settle before
  it types, which shortens an installation: release 5.1 took under 4 minutes
  instead of 12. The `-csp` releases keep 1.5 seconds.

### Testing

- The order of all pairs of the microcode CSP's interrupt levels, and a
  supervisor call that comes while the timer's handler reads a pointer.

## 0.6.0 (2026-12-31)

SIM/36 has a Windows program, imports Advanced/36 machines from OS/400 save
files, and can run IBM's own microcode on a 5362.

- **`sim36w.exe`**, in the Windows archive, has the display stations, the
  operator panel, the configuration and a wizard for new machines (RUNNING.md,
  section 3b).
- **`savf import`** makes a machine from an `*M36` object in a save file
  (docs/savf.md).
- **`autoinstall` releases ending in `-csp`** (SSP 2, 3, 4, 5 and 5.1) install
  on a 5362 that runs IBM's microcode (docs/autoinstall.md).

Before upgrading:

- **Command files need changing.** Every monitor command is now a verb, then a
  device, then its parameters. The old forms are gone; each gives an error that
  names the new one. The table is under Changes.
- **Checkpoints from 0.5 do not load.** The format moved from version 40 to 59.
  Finish or discard saved sessions first. Disks are not affected.
- **Messages are shorter.** Scripts that match on their text need a look.
- **Installing SSP 1 by hand**: press Enter on the MESSAGES panel (SYS-3908).
  `autoinstall r1` does it for you.

Known problems:

- DisplayWrite/36 on the console: text typed in the editor can be lost when you
  press Attn and resume.
- `r3-csp`: the COBOL compiler has stopped once with SRC 0083, and not in 225
  runs after that. IPL and compile again.

### Features

- `autoinstall r2-csp` and `r3-csp` install SSP Release 2 and 3 on the 5362 with IBM's own microcode, with the licensed programs of `r2` and `r3`.
- `autoinstall r4-csp` installs SSP Release 4 and the licensed programs of `r4` on a 5362 that runs IBM's own CSP
  microcode. It needs a 60M or 120M disk.
- `autoinstall r5-csp` and `r5.1-csp` install SSP 5.0 and 5.1 on a 5362 that runs
  IBM's own CSP microcode: each runs the customer setup, reloads SSP from the 8-inch
  diskettes, adds the licensed programs and stops SSP. They
  need a 60M or 120M disk.
- `autoinstall list` shows only releases that install, and no longer has a
  status column.
- `set station <port.address> output tray <folder>` keeps each print job in a
  folder of its own, with the guest's data stream unchanged and a description
  (station, times, title, pages, paper). A job that is cut short is kept too.
- `set station <port.address> access gui|multiplex|listener|default` chooses how
  one display station is reached, and `set terminal gui on|off|default` the
  same for all others. The command line has no GUI terminals and serves `gui`
  stations through the multiplexer.
- `disconnect station <port.address>` hangs up on a station's client, and
  `reset station <port.address>` switches a display off and on with its client
  connected. On the microcode CSP the display is then silent for 6 seconds, as a real one
  testing itself, and SSP asks the system console about a signed-on display
  (SYS-7300): 3 brings a new sign-on panel, 1 the old screen.
- `show terminal` lists the connected TN5250 clients, including those on the
  multiplexer's menu.
- File > New Machine in the Windows program offers the SSP installations on the
  5362's own CSP, as "SSP Release 5.1 (Model 5362 CSP)".
- The Operator Panel tab lights Diskette in Use while SSP uses the diskette
  drive.
- On the advanced36 CSP the Operator Panel tab lights Program or Processor when
  the machine stops at a check.
- Without the panel's own program, the Operator Panel tab lights Processor at a
  processor check, and Output Display with the code of a stop.
- File > New Machine in the Windows program makes a machine from an OS/400 save
  file with an Advanced/36 machine (`*M36`). `savf import` typed in its monitor
  opens the new machine in the window in the same way.
- A 5362 can run IBM's own control storage microcode instead of SIM/36's
  native control storage processor: `set machine csp-type microcode`. The
  native one stays the default. The microcode machine has the 5362's control
  panel, its 30, 60 or 120 MB fixed disks, the diskette drive, a 6157 tape and
  a twinax system console. IBM's ROS and diskettes are not part of SIM/36: `autoinstall` and `fetch firmware` download them from bitsavers, or you supply them. See docs/hardware-csp.md.
- On the microcode machine, the 5362's customer setup diskettes run from
  power-on through the whole Configure-Customize program, with or without the
  tape checkout. `images/selftest-5362.sim` is a template, and
  docs/hardware-csp.md section 19 says how to run it.
- SSP 5.1 installs on the microcode machine from its 8-inch volumes (5727-SS1
  R5 M1): the customer setup, a Reload from the SSP diskettes (panel function
  2), then an IPL from the disk (function 1) and sign-on to SSP's main menu.
  `images/ssp-install-5362.sim` is the command file, and docs/hardware-csp.md
  section 21 gives the route.
- The microcode machine's console shows SSP's 24 x 80 and 27 x 132 screens, in
  `show console screen` and on a TN5250 client. Connect the client with a 27 x 132
  terminal type (`IBM-3477-FG`, for example) to see the wide ones.
- New firmware commands for the IPL ROS files: `8264791.bin` (5362),
  `92X7338.bin` (5363) and `S36ROS.CSP` (5364); only the 5362 runs so far.
  `show firmware` shows what was found where and whether it is the bitsavers
  copy, `fetch firmware <model>` downloads the file into the current folder,
  and `extract firmware <model> <file>` takes it from a copy you hold. `set
  firmware <model> <path>` configures its path. Nothing is downloaded unless
  you ask. See docs/firmware.md.
- `set panel data <hex>` before `press panel load` keys the IPL option on the
  modelled 5362 panel, and `set machine ipl-option <hex4>` sets the one used at
  power-on. `set tape0 wrap on|off` plugs the 6157's wrap connector in place of the
  drive, as the tape checkout asks.
- The monitor's debugging tools work on control storage through the verbs main
  storage already has, with a leading `cs`: `dis cs`, `dump cs`, `poke cs`,
  `findmem cs`, `watch cs`, `break cs`, `save cs` and `load cs`. `show
  csp` shows the microcode processor's registers and `set csp` changes them;
  `trace ws` logs the console's twinax messages. The native machine refuses the
  `cs` forms with a message that says why.
- Media can be inspected without a machine: `vtoc diskette0`, `show diskette0 files`,
  `show diskette0 map`, `show diskette0 modules` and `extract diskette0`, `show lib cs [id]` for
  the fixed disk's control storage library, and `dis cs module <name|id>`.
  `vtoc`, `show lib`, `show disk0 sector`, `vtoc tape0` and `show tape0 files` also work before IPL now. See
  docs/microcode.md, "Inspecting the media".
- `show snapshot <file>` and `dump snapshot <file>` inspect a checkpoint without restoring it,
  and `extract snapshot <file> disk0|diskette0|tape0|tape0.file <out> [--yes]`
  writes one of its media to a host file. Both work on native and microcode
  checkpoints.
- ImageDisk captures attach directly as diskettes, with their deleted-data
  marks. Attached read-write, one changes only in memory.
- On the microcode CSP every configured display works, not only the console:
  each is a twinax terminal that IBM's work station controller code finds and
  drives, on ports 0 to 3, and a TN5250 client reaches it through the
  multiplexer or the station's own listener. The terminals are switched on
  from power-on, so the 5362 customer setup diskettes find them too;
  `remove station` takes one away. A station on port 4 to 7, which the 5362
  does not have, is named at IPL and not offered to clients. A TWX1 cable there
  is named too and not plugged in.
- The configured printers are twinax printers on the microcode CSP: the setup
  diskettes find them, SSP prints on them, and the output goes to the console,
  a file, text or PDF jobs or a TN5250 printer client. A TN5250 printer
  without a client is switched on and not ready.
- `savf import <file> <machine>` turns an Advanced/36 machine (`*M36`) in an OS/400 save file, compressed or not, into a disk image and a configuration, and loads it. `savf list` shows the machines in a save file and `savf inspect` the disk and stations of one. See `docs/savf.md`.
- **5362: a communications line over snusnu on the microcode CSP.** With `set machine csp-attachments slca-e` and line 1 configured (`set line1 snusnu ...`), IBM's own line microcode talks to the partner, as a primary or a secondary station; SIM/36 finds out which from what SSP does. While the line is open and the link is not down the machine runs in real time. Loading a snapshot ends a call, as a dropped line does ([docs/snusnu-link.md](docs/snusnu-link.md)).
- `set machine csp-attachments slca-e` gives the 5362 on the microcode CSP its communications line card (SLCA-E). The setup diskette tests the card and lists the line. Machines without the setting are unchanged.
- `show comm` marks the control-point name of a snusnu line `(autodetected)` when it came from the System/36's XID3. A name set with `snusnu-cp` has no label.
- With the microcode CSP the console prints each system reference code as it changes, so an IPL shows its progress. `trace off` turns it off.
- TWX1 buses work on the Advanced/36 CSP too. SIM/36 has its own twinax work station controller there: it polls the bus, finds displays and printers by their answers, and does the field editing, error line, save and restore, 24 x 80 and 27 x 132 screens itself. An IPL waits for a console terminal, and terminals can be unplugged and plugged in again. `show stations` shows what is on the cable. See `docs/twinax-controller.md`.
- Real twinax terminals, or emulators that run their firmware, can be plugged into the microcode CSP's work station controller over TCP. `set terminal twx1 <bus> listen <host>:<port>` gives a twinax bus to a TWX1 client, which can hold any number of the bus's seven addresses, displays and printers alike. The controller's own code finds and drives the terminals, and guest time keeps to real time while one is connected. A bus given to TWX1 has no built-in stations, so with bus 0 the client is the system console.
- `sim36w.exe`, SIM/36 with a Windows user interface: the display stations as
  tabs, a toolbar, the connected network terminals, a print job manager, the
  machine configuration, SSP installation, and the monitor's command line. It
  uses the same command files as `sim36`.
- The Operator Panel tab works like a 5362's panel: at Service, Power waits for
  Select Function and Start Function; at Normal it IPLs from the disk.
- The digits of the panel and the toolbar follow the reference codes of an IPL,
  and show `----` when SSP has completed it.
- Station Configuration: the font, colours, cursor and keys of the station tabs.
- Each station tab has buttons for Attn, SysRq, Reset, Field Exit and Cancel.
- The Printers tab has the jobs of a printer that has no other output.
- A panic dump has one dialog, and is saved where you choose.
- The Diskette and Tape menus have the images last used.
- `export diskette0 <file.imd> [--yes]` writes the diskette in the drive to an
  ImageDisk file, with its deleted-data marks and the changes a mounted `.IMD`
  keeps in memory. Before IPL it exports the attached diskette.
- The panic dump holds the microcode CSP's registers and control storage, its recorded instructions, and the last connects and hang-ups of each TWX1 terminal.
- The Windows GUI has a Configuration tab. Edits go to a draft that is checked as
  it is typed and applied in one step, and Show Commands lists it as commands.
- The Windows GUI finds or downloads the firmware files of a microcode CSP, with
  a progress bar and Cancel.
- File > New Machine in the Windows GUI installs SSP, uses an existing
  disk image, imports from an OS/400 save file, or starts empty.
- File > Save in the Windows GUI asks before it drops comments or commands from a
  file, and before it saves without the changes on the Configuration tab.
- The choices on the Windows GUI's Configuration tab have one short label each,
  and a snusnu line needs only its token.
- The Windows GUI's Stations page has the station multiplexer, and the TWX1
  listeners under Advanced settings. A station shows only the settings it uses.
- Machine > Network Terminals in the Windows GUI lists the multiplexer sessions,
  direct listeners and TWX1 buses, and disconnects or resets a terminal.
- The Windows GUI has a Printers tab: it keeps, previews, prints and saves the
  jobs of printers with `output tray`.
- Diskette and Tape in the Windows GUI have New, which creates a blank medium and
  puts it in the drive.
- `disconnect client <address:port>` disconnects a client that is still on the
  station menu.
- `autoinstall check <release>` runs the licensed-program checks of `autoinstall --check` on a system that release
  already installed, without installing anything: it IPLs disk0 (an overlay is fine), answers the IPL sign-on, and
  runs the success check, the program checks and STOP SYSTEM.

### Fixes

- On the microcode CSP the display station carries out Read Field Immediate, which SSP Release 3 and 4 read their input fields with.
- On the microcode CSP the display station answers two polls busy after it is sent data, instead of one. The customer setup and SSP of Release 3 stopped with SRC A1C2 or A1C1 before.
- On the microcode CSP a 256-byte read ID of the 21ED fixed disk no longer ends clean, as a test in the microcode of SSP Release 2 wants. Release 2 stopped at the IPL from a 60M disk with C927 and SYS-0019.
- On the microcode CSP the deleted labels of a flat 8-inch diskette image read back with their deleted-data mark, as on the native CSP. SSP Release 2 refused its own program diskettes with SYS-2038 before.
- On the microcode CSP SSP notices a changed diskette. Before, it could go on with the label of the one before and stop with
  SYS-1494, even with the right diskette in the drive.
- `autoinstall` no longer stops now and then at a message it knows, when the message came up a moment before its text.
- A TN5250 client that reconnects while SSP is still ending the previous
  session gets its sign-on instead of a blank screen.
- Snapshots now carry a tape that is one image file (`.tap`, `.aws`). Before,
  only folder tapes were archived, and a restored machine had an empty drive.
- `vtoc` finds the volume label wherever the volume has it, not only where a
  native volume keeps it.
- `save main` resolves a relative path against the command file's folder, as
  `load main` and `load snapshot` do. `watch off` ignores case, and `watch list`
  lists the watchpoints, as `help` already said it did.
- `show stations` works on the microcode CSP.
- A printer's `file` output works again after a failed write, such as a full
  disk that has space again, and a stream sent again writes only what is
  missing. The monitor names the failure once, and `show stations` shows
  `cannot write`. This and the next three hold for both CSP types.
- `load snapshot` of a machine in the middle of a `txtout` or `pdfout` job no
  longer writes a job file with the unfinished output.
- A TN5250 printer client always gets its startup response before print data.
- A print job ends also when the stream that ends it was refused at first.
- On the microcode CSP the customer setup's work station checkout prints each
  printer's address instead of ending in CSU-5200: a 2-byte write to the
  control mode register no longer changes the program mode register.
- On Linux, `create` and `autoinstall` overwrote a disk image that another emulator had attached. They refuse it now.
- `type console` on the microcode 5362 types the characters in upper shift (`+`, `#`, `?` and the rest of the US digit row), which CNFIGSSP needs.
- The microcode 5362's diskette controller honours the read command's skip flag. Without it SSP hung when it looked for a file on some diskettes, such as the one CNFIGSSP needs for the communications feature.
- **5362: SSP features install.** A disk search over more than 255 sectors told SSP a place twice as far into the directory as the one it had found, so installing the communications feature put modules out of order and stopped with SYS-0334. Libraries changed that way on the microcode 5362 by an earlier version stay out of order; install SSP again.
- `trace src` printed nothing with the microcode CSP.
- A display station that powers on at the wrong moment of a machine's event check is no longer ignored until the next power-on.
- Without the panel's own program, `press panel select` and `press panel input`
  follow the switch as the real panel does: at Normal only function 1, no digits.
- After `load snapshot` on a microcode CSP the session status has the system
  reference code before the machine runs.
- `save snapshot` names a command that exists when a display is connected.
- `autoinstall r1` without `--check` no longer stops at its last steps with a storage protection check. Sys Req on an
  idle console now opens console mode at once on every release; it used to do nothing until the next key, and on
  Release 1 it ended the machine.
- DisplayWrite/36 documents can be typed, edited and saved on the terminals
  of the Windows application and on the twinax displays of an
  Advanced/36. The cursor stayed in the top left corner and every key was
  refused.
- `put console` in the DisplayWrite/36 editor no longer makes it ask what to
  move.
- DisplayWrite/36 on the terminals: center, half a line up and down, the next
  stop code, and bold with underline.
- DisplayWrite/36: a character typed while a block is marked moves the cursor
  to the next one like it. It was refused.
- DisplayWrite/36: the functions of Cmd and a letter work on the keyboards of
  twinax displays.
- Windows GUI: Alt+T shows the codes in a DisplayWrite/36 text.
- DisplayWrite/36 on the console: Help keeps the text typed since the last key.
  A change to an existing line was lost.
- Console: what is typed in a field stays when a program saves the screen and
  shows it again, as for Help in DisplayWrite/36.
- DisplayWrite/36: no KBD-0099 when Help is closed.
- A display request waits although its block still has the last request's
  completion. SSP R1's reload went past a message without Enter; autoinstall
  of r1 presses it.
- Microcode CSP: an IPL from a running system no longer stops now and then with SRC 1111 or 1C00. A reset of the work station controller now resets its twinax adapter too, so a poll in flight cannot interrupt the controller's start-up.
- `wait idle` no longer reports the guest idle while a station has just taken
  a key (or another host event has woken the machine) and the guest has not
  yet run: a command file that waits for idle after typing now sees the
  result of the key, not the screen from before it.
- On the microcode CSP, text typed into the console's fields with `put console` reaches the machine. Only the key sent after it did.
- With `set machine csp-type microcode`, the machine could stop with SRC 1C01
  while a display was being updated, most likely with several displays busy at
  once. The work station controller's answer was signalled to the system twice
  when the controller was held up by other displays.
- BASIC programs run on the microcode CSP (`set machine csp-type microcode`).
  Before, even a one-line program could stop the machine at `RUN` with
  SRC 0090.
- On the System/36 models (5360, 5362, 5363, 5364; SSP R1 to 5.1), a privileged
  SVC from a task that is not privileged now ends the task with error 06, as the
  CSP microcode does, rather than being serviced. SVC 50 stays open to any task,
  but a request from an unprivileged task now gets error 37 (MIC 0055) unless it
  is for transient 0A.
- On the System/36 models, SVC 53 is now refused as an invalid R byte, as it is
  in every microcode release.
- On the System/36 models, every device SVC now starts its action control element
  with the microcode's event type (40: 8000, 41: 4000, 42: 2000, 43: 1000,
  44: 0800, 46: 0200; zero for the others), or with WR6 when Q bit 5 is on.
  Before, only 42, 43 and 44 were typed, and only 44 took WR6.
- SSP's `INIT` with `FORMAT` or `FORMAT2` works on the microcode machine
  (`set machine csp-type microcode`). It stopped with SYS-1684 and SYS-1671
  and called a good diskette defective, because reading a track back wrote it
  over main storage.
- The labels `INIT` writes on the microcode machine fill their whole track.
  Every label after the first was a copy of main storage, so SSP refused the
  diskette with SYS-2038 on the next use.
- A diskette formatted on the microcode machine stays formatted: the new
  layout is written to the image file. Before, it was gone at eject.
- Formatting a write-protected diskette on the microcode machine fails as it
  should, instead of seeming to work until the diskette is ejected.
- `show diskette0` shows the volume ID and owner that are on the diskette now, not
  the ones it had when it was inserted.
- The console's media list gives a diskette's size in K (1232K, not 1M), and for an ImageDisk capture it is the diskette's size, not the file's.
- On the microcode CSP a TN5250 client of the console could stay locked (X) with its cursor outside the input field, since no screen it got unlocked the keyboard. A 27x132 screen was sent without the parameter byte of Clear Unit Alternate, which a client refuses.
- Powering off or replacing a machine with a connected communications line no
  longer risks a crash or hang when the link reports an event during the
  shutdown.
- `autoinstall --check` and `autoinstall check` no longer type a command
  while the guest is still busy with the previous one.  A step that types
  or presses a key now waits until W1 invites input, not only until the
  screen has stopped changing.  On a slow host the old wait could type
  `// LOAD` while RPGC was still compiling, which lost it and ended the check
  with SYS-1158 "RUN statement must be preceded by a LOAD statement".
- Two jobs can hold a resource at extended level 1 together (SVC 21, SA21-9436 3-107). The second was refused, so
  printing a document from DisplayWrite/36's Work with Documents stopped at TXT-0019, folder in use.
- `save config` writes `set firmware 5362-panel none` as it was given. It wrote
  a path ending in `none`, which failed when the file was run.
- `autoinstall` no longer waits in vain for SYS-5677 at the end when a job is still ending during STOP SYSTEM. It now
  presses Enter when the console's message-waiting indicator is on, not at a fixed moment.
- On the System/36 models, the load-module directory now lives at disk
  sector 65 (hex 41), where the control storage microcode keeps it, instead
  of the Advanced/36's sector 48. Generating R2, R3 or R5 as a `5362`, R5 as
  a `5360` or SSP 5.1 as a `5363` with the functional microcode no longer
  overwrites the directory: SSP's own allocation now ends just below it. A
  disk generated with the microcode by an earlier SIM/36 still IPLs, without
  the directory's answers; generate it again to get them. The Advanced/36
  models (SSP 7.5) are unchanged.
- On the microcode CSP the SSP install wrote wrong data into library space that
  it should have cleared. CNFIGSSP then showed wrong work stations, and no
  system printer was assigned. A disk installed on the microcode CSP before this
  fix keeps the wrong data: install SSP again.
- Commands typed at the monitor while another command was still running (a long
  `save snapshot`, for example) now run in turn.  They used to pile up as extra
  lines in the prompt's edit line, and only the first of them ran, at the next
  Enter.
- An instruction that crosses a 2K page boundary in a translated program is
  now read correctly when the two pages are not next to each other in real
  storage. SIM/36 used to take the end of the instruction from whatever
  followed the first page.
- Three main storage processor instructions now follow the System/36 Functions
  Reference: `LA` with a Q-byte of 00 loads XR2 instead of nothing; `AZ`, `SZ`
  and `ZAZ` leave decimal overflow on until a program tests it; and a decimal
  sum that is zero as stored, such as 999 + 1 in three digits, reports Equal.
- A program that is not privileged can no longer use the instructions IBM
  reserves for privileged programs: `LPMR`, and `A`, `LA`, `L`, `ST` and `S`
  on the PACT registers (Q-bytes A0 to A3). SIM/36 ends that task and carries on
  with the next one. Until now `LPMR` stopped the whole machine and the others ran.
- `LPMR` with a Q-byte other than 00 or 80 is handled as an unassigned op code
  instead of stopping the machine.
- Resetting the main storage processor leaves the program status register
  Equal (hex 01), as on the hardware, instead of hex 00. SSP does not see the
  difference, because its first request block loads the same value.
- Decimal instructions treat a B zone as minus, as they already treated a D
  zone, and `ZAZ` gives a zero a plus sign whatever its sign was. `ED` sets
  its status byte the way the System/36 Functions Reference describes when the
  edit pattern has no replaceable byte or ends in a fixed character.
- With the 5362's panel program (2462239.bin) loaded, `press panel load` uses the
  option keyed with `set panel data`. It keyed the machine's `ipl-option` again,
  so an IPL from the disk after the customer setup stopped with SRC 2414.
- After a display station pass-through session ended, the next command typed
  on that display was refused with `SYS-5538`, and the display kept running
  the pass-through program.  SSP's pass-through program registers a task
  termination exit, #WPAS, that takes the display out of pass-through mode,
  and SIM/36 ended the task without running it.  Task termination now saves
  the task's registers in the exit block and transfers to the exit program,
  as the Advanced/36 does.  When the exit program ends the task again, the
  block is freed and the task ends normally.
- Bit 0 of the program mode register now disables task dispatching when it is
  on, as the System/36 Functions Reference says. SIM/36 had it the other way
  round, so another task could take over in the middle of a section that SSP
  had protected. Each task now also keeps its own setting while another task
  runs.
- `POWER OFF` on SSP 7.5 with the advanced36 CSP switches the machine off. It used to stop with "SVC not serviced", because SSP's power-off call (`SVC 50`, transient 22) was not supported.
- A printer that writes to `txtout` or `pdfout` now publishes each report as soon as SSP has finished printing it. Before, the last report printed stayed open until something else printed, or until `end <printer>`. The emulator now also ends a job at the spool writer's end-of-queue sequence, a form feed followed by AVPP to line 1 sent on its own. A TN5250 printer client gets its end-of-job record at the same point.
- No more empty `job-NNNNNN.txt` files. SSP's spool writer positions the paper before its first Clear Printer, and that was written out as an empty first job. A job that prints nothing now makes no file, no PDF, no TN5250 end-of-job record and no console `[end of job]`.
- Store Register, Add to Register and Subtract from Register with a Q-byte of
  00 are now ignored, as the principles of operation say.  Store Register used
  to store XR1, and the other two changed the program status register.
- Store Register, Add to Register and Subtract from Register now see the
  address of the next instruction when they name the instruction address
  register.  They used the address of the instruction itself.
- When an SDLC primary station becomes inoperative while a write is outstanding, the write now ends with the timeout
  (21) and no timeout read follows, as on an Advanced/36.  SIM/36 used to post the timeout read as well, and to end the
  write that found the circuit gone with 42.  A station that goes inoperative with no write pending still posts the
  timeout read.
- On the native CSP a second `ipl` in the same session reaches the sign-on
  display. It stopped with a storage protection check, also after SSP's POWER
  OFF and after `load snapshot`, because main storage kept what the last run
  had left there. An IPL now starts from the state of a new machine.
- `ipl` with a print job open ends that job, as `reset` does.
- When a partner ends an SDLC call on purpose (OS/400 drops the connection
  after its last session ends), SSP no longer gives up a primary's line and
  its SSP-ICF subsystem (`SYS-5649`).  The guest's disconnect after the RD
  is now good, and so is its next open station, as on the Advanced/36; SSP
  then calls the partner back at once and keeps the line when the partner
  answers.  Before, they were answered "line not available" (42) and
  "station in use" (23).
- A snusnu line now survives a lost concentrator connection (a concentrator
  restart, a network outage) the way a leased line survives a modem drop.
  Before, SSP was told the partner had disconnected, ended the line and
  disabled the APPC subsystem (`SYS-5649 No SSP-ICF subsystems enabled`), so
  the operator had to `ENABLE` and `STRTGRP` again.  Now the station hears
  nothing more: after the IOP's retries (a primary, 24 s) or its inactivity
  timer (a secondary, 30 s) the line is reported inoperative, SSP posts
  `SYS-8457` "Connection failure" with its retry option, and the subsystem
  stays enabled.  The link reconnects meanwhile, and answering 0 places the
  call again; `STRTGRP` then restarts the session group.
- `ENABLE` while the concentrator is unreachable no longer leaves a primary's
  XID waiting for a connection: the XID is retried every 3 s like an IOP
  retry, places the call as soon as the link is back, and otherwise ends in
  the same recoverable `SYS-8457`, not a silent detach.
- A primary System/36 (SSP 7.5) calling an LLC partner over snusnu, such as
  OS/400 behind a router, no longer loses its link 24 seconds after contact.
  The partner's own XID command reached SSP as a second XID, so SSP sent two
  XIDs at once; the partner answered only one, and the other timed out and
  disconnected the station.  The line now answers the partner's XID command
  itself and gives it to SSP as the answer to its next XID.
- The console no longer fills with system reference codes that change faster than they can be read (microcode CSP). `break csp src change report` still shows every one.
- A TN5250 client that negotiates the 27x132 terminal types `IBM-3477-FC` or
  `IBM-3477-FG` is now recognised as a display.  These types are in RFC 1205's
  list but were missing from SIM/36's, so a printer endpoint accepted them as
  an unknown type instead of refusing them as a display.
- Display station pass-through from a System/36 to an IBM i now carries typed
  input.  Toward an IBM i, SSP reads the local display with work station
  command 22 (Read modified fields), which SIM/36 left pending for ever: OS/400
  got only the cursor and the AID key, typed sign-on was refused
  (`CPF1296`), and the console wedged on the next read.  Command 22 now
  returns the cursor and each modified field behind its address, both as
  screen offsets (80 or 132 columns), followed by X'04', as the Advanced/36
  microcode does.
- Pressing Print on a display station now prints the screen on the system
  printer.  SSP reads the screen with work station command 62 (Read Screen),
  which SIM/36 knew but did not carry out, so the processor stopped with a
  CHECK.  The controller now asks the terminal for its screen (the 5250 Read
  Screen command, RFC 1205 opcode 08) and hands SSP the image, as the
  Advanced/36 microcode does; the system console answers from its own screen.
- BLDLIBR and FROMLIBR from tape work on SSP Release 5. R5 opens the tape
  with commands 13, 14 and 16 carrying modifier 00 where SSP 7.5 uses 03;
  the tape model refused those and posted a processor CHECK. The tape
  commands whose control-storage routines never read the modifier (01, 13,
  14, 16, 19, 1B and 27) now accept any value, as the hardware does.
- On the microcode CSP a TN5250 client of the console gets every input field of the panel, so Tab moves between them. It was given only the field the cursor was in.
- On the microcode CSP a key the controller refuses shows its error code at a TN5250 client, and the client's Reset clears it. The console took no input after such an error until `send console reset`.
- On Windows, a trace line that cannot be written, to a full disk or a closed pipe, no longer ends the program. Only that line is lost.
- A TWX1 terminal that answered more than half a second late was unplugged, which halted the 5362 customer setup with SRC A1C2. It now has 5 seconds.
- With a twinax bus given to TWX1, the bus's own stations no longer report "per-station listener disabled", and no longer open their TN5250 ports when the terminal multiplex is off.
- `ipl` names the TWX1 endpoint as the console, not W1, when bus 0 is given to TWX1.
- On Windows, `autoinstall` can be run again after it failed or was stopped
  midway. It ended with "cannot rename ...: Permission denied" while the
  machine of the first try still held a diskette.
- A Windows program built with MinGW creates new disk and diskette images and
  exports print jobs again; both ended with "Invalid argument".
- A printer that SSP's configuration names but the machine does not have (for
  example CNFIGSSP's printer at 1.0 on a machine whose printer is at 0.1) no
  longer stops the processor with a CHECK ("SVC 42 refused") when SSP prints
  to it.  The request now completes as "device not attached", as the work
  station controller reports a device address with nothing on it, and SSP
  tells the system operator, as it does for a printer that is switched off.

### Changes

- A `5362` with a 30 MB or 60 MB disk now describes its disk and diskette the way a
  running 5362 with that drive does, and a `5364`
  with a Solar II-sized disk describes its 5.25-inch diskette drive.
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
- The core can check a whole configuration, naming the field of each problem,
  and apply it in one step, as the Windows GUI's
  Configuration tab does. The command line's messages
  are unchanged.
- `set machine csp-type microcode` now sets the model to `5362`, with 2048K of
  main storage, so `set machine model 5362` is no longer needed. A model you
  set yourself is kept, and `set machine csp-type advanced36` goes back.
- On the microcode CSP `save snapshot` no longer asks to detach the clients of
  the displays first; a snapshot carries every display's screen. It refuses
  while a client's input has not reached its terminal, and while a TN5250
  printer client is in the middle of a job.
- **A snusnu line calls `SNUSNU.PING` unless told otherwise.** `snusnu-partner` now defaults to the concentrator's APING service, and `default` returns to it. A line configured without a partner used to answer calls only; if the System/36 is its primary station it now calls `SNUSNU.PING`, and is busy to other callers meanwhile. `set line<n> snusnu-partner none` keeps a line that only answers, and `save config` now saves it. Secondary stations are unaffected ([docs/snusnu-link.md](docs/snusnu-link.md)).
- The documentation says what `SNUSNU.SVC`, snusnu's network node server, does for a System/36.
- With a TWX1 terminal connected, the 5362 on the microcode CSP runs at full speed between the terminal's messages; only the messages keep real time. The storage test of an IPL no longer takes over four minutes.
- On the System/36 models, the SVC dispatch class shown in traces and by the
  monitor follows the microcode's table: SVC 09 is overlapped, 0F and 3F are
  immediate. The Advanced/36 keeps its own classes and none of its behaviour changes.
- On the System/36 models, an SVC 0F direct-area word outside the modelled area
  now stops with a message saying the control storage there is not modelled. The
  old message named an Advanced/36 error.
- `eject diskette0`, `reset`, `quit` and attaching another diskette print a line
  when they discard formatted tracks or changes to a mounted `.IMD` that are
  only in memory, and `show diskette0` lists them as `unsaved`.
- `show diskette0` and `attach diskette0` list the image type (`raw` or `ImageDisk`) and the access (`read-only` or `read-write`) as rows of the table. The explanations after the path are gone.
- Messages, tables and trace lines throughout the emulator no longer carry explanations in parentheses or after a dash. Scripts that match on the old wording need the new one.
- `end <printer>` says "nothing printed since the last job; no job to end" when there is nothing to end. The end-of-job trace now says what ended the job: Clear Printer, the spool writer's end of queue, or `end`.
- A secondary's station is inactive after a DISC, an inoperative station or
  its own disconnect until the next enable, and a disconnect on it is
  rejected (41), as on the Advanced/36.  Writes after a partner's RD, and
  writes pending at a DISC or at the guest's own disconnect, end with 41.
- A circuit the concentrator resets because the partner's link went (local
  link, remote link, route gone) is treated as a lost carrier too, not as the
  partner's disconnect.  A partner that closes its circuit is still a
  disconnect (DISC or RD).
- When SSP switches a display station to 27x132 (Clear Unit Alternate) and the
  client negotiated a 24x80 terminal type such as `IBM-3179-2`, the monitor now
  says so once per session and names the fixes: connect with a 27x132 type, or
  give the station a 24x80 device code in CNFIGSSP.  The data stream still goes
  to the client unchanged.  `show stations` shows each client's screen size and
  counts these requests.  RUNNING.md explains how SSP picks the screen size.
- The controller now remembers whether a display is in 27x132 mode (an output
  that begins with Clear Unit Alternate) and reports it in the read status.
- `tools/build-startrek-tape.py --without-recl` writes the STARTREK library
  without RECL on its `// COPY` statements, for SSP releases before 6.
- A TWX1 terminal that connects or hangs up is reported on the console with the reason, without `trace ws`.
- `show diskette0` and `attach diskette0` describe the diskette only. The read and write counts of the microcode CSP's diskette card are now in `trace disk`, on a line after each command; the native CSP already traces each transfer there.
- Stop reasons and traces for the Advanced/36 host's own error codes now say "error stop N" instead of "machine check N"; on the System/36 a machine check is a hardware condition, and these codes are the emulator's software error stop. "I/O error stop" is now "error stop" too. SIM/36's own integrity stops (register ownership, a corrupt guest queue, a storage fault) still say "machine check".
- Several trace and comment descriptions of the host's internal steps were corrected: the work-station request entry is not printer-specific, SVC 0A is Set Task Privileged, the set-action arm 6B is the deferred program load, the SVC 2F use count is a use-count increment, and the printer ideographic-capability check is no longer called a checkpoint. The work-station action for code 22 is now named `AllowHostSystemUse`.
- Shorter, plainer messages in the As36 task-creation and storage SVCs (docs/messages.md).
- Shorter, plainer messages in the As36 dispatcher, transfer and timer SVCs (docs/messages.md).
- Shorter, plainer messages in the As36 control-storage processor, work station, live owner, low storage and transient area (docs/messages.md).
- Shorter, plainer messages in the devices and storage media (docs/messages.md).
- Shorter, plainer messages in the monitor and the host back ends (docs/messages.md).
- Shorter, plainer messages in the configuration, autoinstall, machine and microcode CSP code (docs/messages.md).
- Every message in `src/` now follows docs/messages.md.
- Messages follow a written style (docs/messages.md): one short line naming the object and the problem, plus what to do. These messages are shorter now: the 27x132 screen warning, the terminal-type refusal, the disk image lock and size errors, the missing firmware error, the removed `security` setting, the panel-card checkpoint error, `press panel display`, `csp program`, the `attach diskette0` and `show tape0` refusals (`REFUSED` became the command's name), and the `autoinstall` disk and finish messages.
- The control storage processor contract is split in two: `processors::MspServiceHost`, the calls the main storage processor makes while it executes, and `processors::IControlProcessor`, the machine-level duties together with the processor's kind. The machine now holds the latter. The run loop picks its loop by that kind, and the monitor commands that need the native model reach it through a checked accessor. Nothing the guest or the operator sees changes.
- The diskette and tape drives now sit in a machine-owned media layer (`devices::MediaSet`), which also refers to the fixed-disk volume and the station host backends. The native control storage processor's devices borrow from it, so a later device layer can drive the same media without the SVC-level request code. Nothing the guest or the operator sees changes.
- `start`, `step` and `ipl`, the machine's power-on reset, its trace and dump describers and its main-storage backing size now go through the control processor's own contract instead of the native model's, so a control processor of another kind can run a machine without falling back to native-only paths. The machine's media layer now also owns the fixed-disk volume and the station host backends the machine creates. Nothing the guest or the operator sees changes on the native model.
- On a control processor other than the native model, the panic dump writes its generic sections (main storage, registers, check history, device state, media, stations) and one line naming what it leaves out, and the monitor commands that issue a supervisor call themselves (`read disk0`, `read diskette0`, `write diskette0`, `test tape-svc`, `write`, `wsformat`, `call svc`, `call svc 04`) refuse by name before writing anything.
- `set wsconfig` finds the work station's configuration record through the
  volume's own system configuration record, so it works on volumes built by
  `autoinstall` (R1 through SSP 5.1) as well as on SSP 7.5, and it takes any
  configured display station ID rather than only W1 to W7.  It reports where
  the record is, refuses a station the volume does not configure, and says so
  when the volume cannot be written.
- `autoinstall r5 --check` and `autoinstall r5.1 --check` now also compile and run a COBOL member with COBOLC, and on
  `r5` open a new DisplayWrite/36 document, as `r5.1` already did.  The check library SIM36CHK gets 40 blocks there.

### Build

- The SonarQube workflow runs the gates that still need the licensed SSP 7.5 volume (`ctest -L volume -LE autoinstall`) in a separate job, on pushes to main only. The main coverage job runs on autoinstall volumes alone. The licensed job prints no test output, deletes the image when it ends and hands over only its line counts, which are merged into the coverage report before the scan.
- On Linux, CI fetches the licensed AS/36 test volume only once per push to
  main, in the SonarQube workflow's `licensed` job, which already runs every
  gate that needs it (`ctest -L volume -LE autoinstall`). The ci workflow's
  Linux job no longer fetches or attaches it. Its Windows job still does, as
  the only Windows run of those gates, now also limited to this repository,
  and it deletes the media checkout as soon as the image is expanded.
- The emulator core is the library `sim36core`, which has no terminal or user
  interface; the command line is `sim36cli` and the `sim36` program on top of
  it. The command line's output is unchanged.
- Coverage builds count the multi-threaded host code (`src/Host`) with atomic
  gcov counters, so a long run such as the autoinstall that builds a gate
  volume no longer produces negative branch counts that stop the coverage
  report and the SonarQube analysis.
- A nightly workflow builds the r3, r4, r5 and r5.1 volumes from the cached bitsavers media and runs the end-to-end
  gates pull requests leave out.  Pull requests run the `e2e-pr` tier, pushes to main also `e2e-main`.

### Testing

- The end-to-end gates no longer send `end <printer>`: they rely on the printer ending each job when SSP's spool writer runs out of files.
- The unit tests that read back a trace (comm lines, MLCA, snusnu, diskette and microcode) now share `tests/TraceFile.h`. The tracer writes through a write-only stream and the test reads the file back through a separate one. Reading back through the same stream lost later lines on macOS.
- `docs/autoinstall.md`, "Volume gates", lists every gate with the releases it runs on, the `r5p` variant, the sign-on and content helpers, the end-to-end tiers, the nightly workflow, and the gates that still need the licensed volume, with the reason for each.
- `list_all_regression` lists on W2 again, now through a 27x132 client (`IBM-3477-FC`), instead of on the console.
- macOS builds and tests run as a workflow of their own, started and watched by the CI run. A CI run no longer fails when
  GitHub has no macOS machine for it; it warns that macOS was not tested. A macOS build or test failure still fails it.
- The autoinstall workflow installs the `-csp` releases too, one of them on
  pull requests, and the new gate `autoinstall_csp_offline` installs `r5.1-csp`
  from a local copy of the media and IPLs it again in a new process.
- `tests/CommandSyntaxTests.cpp` checks every command against the rule, and
  that the error for each removed form names a command that exists.
- The 5362 install gate gives each of its parallel emulators its own network
  namespace. They could meet on port 2300 and fail the gate.
- The message of every refused `set` value, and of every problem the IPL
  reports in a definition, is now checked word for word.
- Downloads are tested against a local server: cancelled while connecting and
  while stalled, continued afterwards, and refused when damaged. The
  installation's step engine is tested for cancellation in every kind of wait.
- New gates for the microcode machine: `csp_ros_5362`, `selftest_5362`,
  `selftest_5362_setup`, `selftest_5362_tape` and `ssp_install_5362` (label
  `firmware`), and `firmware_local`. They are skipped without the
  5362 ROS and the diskettes they need, and check machine state only.
- New gate `slca_link_5362`: SSP on the microcode 5362 over a local QA concentrator, as primary and as secondary. It is skipped without its disk image (`SIM36_SLCA_DISK`).
- The model of the line card passes all of IBM's own wrap tests that need no connector, and IBM's SDLC primary and secondary modules exchange data with an SDLC station over it, with lost and damaged frames. The gate reads the modules from a DSKT02 diskette (`SIM36_DSKT02`) and is skipped without one.
- `selftest_5362_line` IPLs the 5362's setup diskette with the line card fitted, and `selftest_5362_line_setup` runs the whole setup with it.
- Unit tests drive the display station model through the new controller. The gates `twx1_as36_signon` and `twx1_as36_devices` sign on at twinax terminals, list on 27 x 132 and print the screen.
- The nightly run also installs Releases 1 and 2 without `--check`, the way a user does.
- The STOP SYSTEM part of `compress_condense_regression` waits for console mode before it types the command.
- The `comm_enable` gate no longer fails now and then when another test run on
  the same machine also runs it.  Its snusnu QA concentrator listens on the
  fixed port 18082, so the gate now runs in a private network namespace (or on
  the shared port lock where namespaces are not available), and it checks that
  the concentrator it talks to is its own.
- The `config_volume` gate opens the station ports when it reloads its saved
  configuration, so it now runs isolated like the other gates that use them.
  It used to fail when another SIM/36 on the same host had one of the ports.
- The diskette round-trip and write-protect gates wait after each Enter until
  SSP has taken the input (the host's next read) before reading the screen,
  so they no longer read a stale screen on a slow or loaded host.  The round
  trip runs in the SonarQube coverage run again.
- Unit tests for the System/36 SVC table (privilege, validity, class and device
  event types), with the Advanced/36 behaviour pinned beside it.
- New unit tests format diskettes track by track: same and new layouts,
  unfinished formats, blank and protected diskettes, checkpoints and export.
- The 5362 install gate formats two diskettes, saves a library to each, ejects
  them and restores it.
- The TN5250 test driver's `type_into`, `type_at` and `type_field` calls,
  the new `type_at_cursor`, and the e2e gates' command line now wait until
  their field is an input field and the guest invites input.  SEU paints its
  prompt before its entry line, so `e2e_compile_run_print` and
  `e2e_panic_under_load` could fail on slow (coverage) builds by typing into
  SEU's status line.
- `resource_svcs` checks which levels share with a level 1 and an extended level 1 owner.
- `tools/check-messages.py` checks every string in `src/`, not only the first argument of a message call, and refuses explanatory asides and ordinary words in capitals. The new test `message_style_tool` checks that a bad string is found wherever it stands.
- Unit tests cover an armed termination exit, a disarmed exit block being
  freed, an exit limited to abnormal termination, and a task that ends again
  inside its running exit.
- New unit tests (`tests/PrinterJobTests.cpp`) replay the spool writer's sequence through the printer device. They check that the last file is published when the queue empties, that no empty file is ever written (txtout and pdfout), that a page break inside a file does not end the job, and that a TN5250 printer sends no end-of-job record for an empty job.
- Unit tests for a primary's station inop with writes pending and with none.
- The `snusnu_s36_pair` and `mlca_primary` gates now wait for their QA
  concentrator the way `snusnu_qa` does: first its "QA accounts" log line,
  then the port accepting, then the process still running with no failed
  listen a moment later, trying another free port if it lost the one it
  picked.  Before, a port that accepted was taken as ready, so another server
  holding it could have the guests talk to the wrong concentrator.  The
  three gates share this in `test/snusnu-qa-listen.sh`.  `snusnu_s36_pair`
  also takes an already built QA concentrator from `SNUSNU_QA_CONCENTRATOR`,
  so it runs without Go, and it no longer leaves its temporary directory
  behind when the concentrator fails to start.
- New volume gate `snusnu_partner_close` (needs `SIM36_COMMS_VOLUME` and a
  QA concentrator) and test tool `sim36_snusnu_partner`, a scripted
  secondary partner that hangs up and answers the next call: two hang-ups
  each recovered by SSP's own call back, then a partner that stays away.
- The snusnu link's ping-rate test now measures pings over the time that
  actually passed instead of a fixed one-second window, so a starved CI
  runner (seen on macOS) no longer fails it.
- The `snusnu_qa` gate no longer fails with "address already in use" when
  something else on the machine holds port 18081.  It runs on the host network,
  so its snusnu QA concentrator now listens on a free port the gate picks
  (`SNUSNU_QA_PORT` still fixes one), and the gate checks that the
  concentrator listening there is its own.  It also takes an already built QA
  concentrator from `SNUSNU_QA_CONCENTRATOR`, as `comm_enable` does, so it can
  run without Go.
- New volume gate `snusnu_redial` (needs `SIM36_COMMS_VOLUME` and a QA
  concentrator): `ENABLE` with the concentrator down, a concentrator restart
  under a started session group, and a long outage with an operator retry
  during it; each recovers to a started group with an active session, and
  the subsystems never leave the enabled state.
- Unit tests for a primary that gets a partner's XID command after its own
  XID, and before it.
- The test client `tn5250drive` has a 27x132 mode.  With `IBM-3477-FC`,
  `IBM-3477-FG` or `IBM-3180-2` it takes Clear Unit Alternate onto a 27x132
  screen.  A 24x80 type refuses the command and counts it.  The new gate
  `wide_listing_regression` (r5) lists a library on W2, a 3180 Model 2, at
  27x132.  W3, an `IBM-3179-2`, runs the same listing, and the gate checks that
  the operator is told.
- Unit tests cover command 22's address conversion, its truncation to the IOB
  length, 27x132 mode, and the console's modified-field record.
- New gate `print_key_screen`: on the autoinstall r5 volume (or the licensed
  volume) a display signs on, presses Print at MAIN, and the MAIN menu comes
  out on the printer at 1.0.  The test TN5250 client now answers Read Screen
  and sends Print as lib5250 does (cursor and AID only).
- `startrek_acceptance` runs on the autoinstall r5 volume (falling back to
  the licensed volume), with the machine's printer and display stations
  matching each volume's SSP configuration. Unit tests cover R5's tape open
  sequence and the modifier rules.
- The gates' 5250 client, `test/tn5250drive.py`, now answers the read
  commands the way a 5250 display does (5494 Functions Reference SC30-3533
  15.10 and 15.11, and lib5250).  Read Input Fields gets every format-table
  field at full length with no SBA orders and nulls sent as blanks, and only
  while some field's MDT is on.  Read MDT Fields and Read MDT Alternate get
  SBA plus data for each modified field with trailing nulls left off.  Only
  Enter, Roll, auto-enter and PF keys the SOH does not mask carry field data.
  MDT flags now stay on until a control character resets them, as on a
  display, where before the client cleared them after every reply.  Typing
  into a field leaves the rest of it null, as Field Exit does.  The new
  `tn5250drive_replies` test checks these records without an emulator.
- `twx1_as36_devices` skips on the licensed SSP 7.5 volume, whose station 0.1 is not a 27x132 display. It runs on the r5 volume as before.
- The host-boundary gate refuses the exclusive "x" mode of `fopen`, which the
  C runtime of a MinGW build does not have.
- New quick gate `message_style` checks every message in `src/` against the style guide. It fails on any violation.
- A unit test checks that the machine's control processor is the native model, and that it is reached through the checked accessors.
- `tests/MediaSetTests.cpp` checks three things: the native devices see the machine's drives; a medium change made at the drive reaches the diskette's ready latch; and the drives outlive the devices over them.
- `tests/MediaSetTests.cpp` checks that an owned volume is the set's disk and that releasing the station backends leaves no attachment behind; `tests/ConfigTests.cpp` checks the backing size per control processor kind.
- The SSP 5 installation gate for the 5362 also passes with the panel card's
  program set (`SIM36_FIRMWARE_5362_PANEL`).
- The LISTLIBR, diskette round-trip, diskette write-protect and
  COMPRESS/CONDENSE gates now run on the r5 volume autoinstall builds, so
  they no longer need the licensed SSP 7.5 volume. Each gate builds its own
  library on the guest first: a source member and a procedure entered with
  SEU, and a disk file. COMPRESS/CONDENSE now types STOP SYSTEM the same way
  autoinstall does, instead of at a fixed screen position.
- Nine more volume gates run on the volumes autoinstall builds, so they no
  longer need the licensed SSP 7.5 volume: csp_query_transient,
  storage_svcs, udt_walk and volume_inspection (r5, r5.1, r4, r3),
  atr_ownership and ipl_source (r5, r4, r3), cnfigssp_print_regression and
  cnfigssp_tn5250_printer_regression (r5, r4, r3, r5.1) and
  catalog_regression (r5).  They take the values that differ between
  releases from the volume at run time (a #RPGLIB member, the #LIBRARY
  extent, sector 26, the UDT walk's records, the first SVC 11 return) and
  find CATALOG's fields by their captions.  On r5 the printer gates and
  CATALOG give the machine its system printer at 1.0, where the r5 volume
  configures it.  They still pass on the licensed volume.
- New unit tests on synthetic inputs cover what only SSP 7.5 on an
  Advanced/36 reaches: the unit definition table's LAN, storage and 3487
  console records and the walk's other arms, transient 3E (the hosted-M36
  TFRM36 transfer list) and transient 37's set date and time.
- The `live_monitor`, `snapshot` and `wsc_config` gates run on autoinstall
  volumes (r5, r5.1, r4, r3) as well as on the licensed volume.  They read
  the SIGN ON panel's fields and the WSC record's location at run time, and
  compare runs with each other instead of pinning instruction counts, an IAR
  or a sector: `snapshot` checks that a checkpoint reloaded in the same
  process and one loaded by a new process both continue exactly like a
  machine that was never saved.
- New unit tests cover finding the WSC table on both volume layouts and
  refusing volumes without one.
- The IPL and sign-on gates (machine_lifecycle, station_power_cycle,
  station_multiplex, ipl_main_session, ipl_unattended_main_session) run on the
  autoinstall r5 volume as well as on the licensed SSP 7.5 one.  They share
  test/s36signon.py, which answers the system console's IPL sign-on (a fresh
  volume asks for the date and time even on an unattended IPL), R5's IPL
  OVERRIDES MENU and the display stations' sign-on, on r3, r4, r5, r5.1 and
  SSP 7.5.
- A new fixture, autoinstall_volume_r5p, reconfigures a copy of the r5 volume
  with CNFIGSSP for the shipped printer topology (printer at 0.1, displays at
  0.2..0.6) in about 15 seconds.  ipl_printer_rebuild (now on the usual
  volume selection) and history_regression run on it, with a new
  printer_topology gate: the printer at 0.1 in SSP's printer chain and spool
  writer, and the notice a display SSP has no work station for shows.
- New end-to-end gates on autoinstall volumes: an RPG II report program entered with SEU, compiled, run and read back
  from the printer (and a BASIC program on 5.1); `panic` during an RPGC compile; the licensed-program checks on the
  installed volume; sign-on, a command and STOP SYSTEM on r3, r4, r5 and r5.1; and the MLCA link-level gate on the
  r5.1 fixture's volume.
- `ssp75_lpp_regression` now prints its DisplayWrite/36 document to the system printer W2 and checks the printed
  text, so the gate has no known failures left.
- `ssp75_lpp_regression` no longer holds the job queue while it prints its DisplayWrite/36 document, so the print job
  starts at once. It also prints with option 6 from inside Work with documents, and checks that the print job opens
  the folder the DW/36 session still has open: the job stops at TXT-0802 (printer P1 not supported), never at
  TXT-0019 (folder in use). The gate then cancels that job, so none is left waiting.
- A new volume gate, `ssp75_lpp_regression` (labels `volume` and `lpp75`), drives the licensed programs on the
  licensed SSP 7.5 volume as an operator would, with our own programs and text. It runs SEU, RPG II and COBOL compiles
  and runs, POP's library list, browse and full-screen editor, and a BASIC program run, saved and loaded back. It
  starts Query/36, IDDU, SDA, DFU and WSU, and on the console a DisplayWrite/36 document is created, saved and revised.
- `compress_condense_regression` again checks on the licensed SSP 7.5 volume that STOP SYSTEM completes without another
  key. Since the gate learned to run on autoinstall volumes it pressed Enter first, which hid that failure.

## 0.5.0 (2026-12-17)

Autoinstall release: `autoinstall <release>` installs SSP from the bitsavers
diskettes together with every licensed program bitsavers has for that release,
checks it, shuts down and leaves a disk ready to IPL.

Before upgrading:

- **Snapshots from 0.4 do not load.** The snapshot format moved from version 23
  to 40; a snapshot loads only in the release that wrote it.  Finish or discard
  saved sessions before upgrading.
- **`r5.1` is the one SSP 5.1 release**: SSP 5.1 on a 5364, with the 5.25-inch
  licensed programs and declared 8-inch substitutions.
- **Windows needs Windows 8 / Server 2012 or later**; the build moved to
  Visual Studio 2022.
- **snusnu is experimental.**  On SSP 7.5 an APPC conversation with
  SNUSNU.PING works against the public network.  On SSP 5.1 the link and the
  session group come up, but APING stops at `RC 80C1`: mapped conversations
  need SSP-ICF base, which no bitsavers 5.1 set contains.
- **`save config`** now writes only the settings that differ from the
  defaults, so a saved file follows future default changes.

### Features

- `autoinstall r5.1` is now the one SSP 5.1 installation and the most complete
  system `autoinstall` builds. It installs the 5.25-inch SSP 5.1 on a 5364 with
  BASIC, Query/36 and DisplayWrite/36 at R5 M1, and takes COBOL, MSRJE and
  display station pass-through, which that set lacks, from other bitsavers
  copies that run there. `autoinstall programs r5.1` and the end of the run
  list each program taken from outside the release's own set, with the
  reason, as a substitution.
- `autoinstall r5.1` installs every communications feature bitsavers has for
  5.1. It then uses CNFIGICF to write an SNA/SDLC line member `APPCLINE` and an
  APPC subsystem `APPCSUBS` in `#CNFGLIB`, set up for snusnu's `SNUSNU.PING` as
  snusnu's System/36 guide describes, and sets line 1 nonswitched with
  SETCOMM. It also saves an APPC ping program for BASIC, `APING`, in
  `#LIBRARY`. `docs/autoinstall.md` gives the steps after the installation
  and says what is still needed before the link works end to end.
- `set line<n> snusnu-cp` also takes a CP name without a NETID. The CP then
  joins the NETID that the concentrator assigns to the token.
- The message-waiting indicator works. When SSP queues a message for a display's message log, for example SYS-5677
  after STOP SYSTEM is typed in a menu session, the controller now carries out the Set Message Waiting command that
  SSP stages in the unit block. A 5250 client sees its message-waiting light come on (RFC 1205 Turn On / Turn Off
  Message Light). The monitor's console log shows `MESSAGE WAITING ON` / `OFF`, and `console show` reports when the
  indicator is lit. A client that attaches while the indicator is on is told about it.
- `console sysreq` and `console attn` press the console's Sys Req and Attn keys from the monitor. They are delivered
  the same way as a 5250 client's keys, so console mode can now be reached without a client.
- A System/36 on a 5360, 5362 or (with the 5364 line support) 5364, SSP R5 or 5.1, can now be the SDLC primary over a snusnu link, which is how an
  `autoinstall r5.1` system reaches `SNUSNU.PING`: `ENABLE APPCSUBS,#CNFGLIB,1` and `STRTGRP PING` start the
  session group (XID, SNRM/UA, the SNASVCMG BIND, CNOS and the user session BIND).  The 5360 line model now walks
  SSP's poll list during MLCA autopoll (`8800`/`8900`) the way the adapter's microcode does: a queued transmit ends
  autopoll and hands the station back to SSP, a contacted station is polled with RR, and any other answer goes to a
  receive IOB.  The station at the far end of the line is the link's: it carries XID and TEST, answers SNRM with UA,
  answers polls with the partner's PIUs, and asks for a disconnect when the partner ends the call.
- A transmit whose buffer is an offset into an SNA task's work area (the `IS` block's `+5` bit 40) now sends that
  data on the 5360 too; before, the CNOS Attach went out as zeros.
- Known limit: APING on SSP 5.1 ends with return code 80C1 ("mapped conversation not allowed"): SSP-ICF base, which carries
  the mapped-conversation overlay `$IRMAP`, is in no bitsavers 5.1 set.
- A communications line can be configured from the monitor: `set line1 sdlc` (lines 1 to 8, `set line<n> none`
  removes one) gives the machine a 2609 SDLC line, `show devices` lists it, and `save config` and snapshots keep
  it. SSP 7.5 sees the line: CNFIGSSP defines it without the "not defined by hardware" caution, `STATUS COMM` shows
  its hardware configuration, and `ENABLE` of an APPC subsystem on it gets past its configuration checks and opens
  the line. There is no line backend yet, so the open is refused and `ENABLE` reports a DLC open failure.
- Communications lines (`set line<n> sdlc`) can be carried by a snusnu SNA
  network concentrator:
  `set line<n> snusnu-token env:NAME|file:PATH` (the public concentrator by
  default, or `set line<n> snusnu <url>` for another), `snusnu-ca-file`,
  `snusnu-cp` and `snusnu-partner`.  The emulator acts as a
  small snusnu router for the System/36, publishes its CP and LU, and carries
  XIDs, link activation, PIUs and disconnects over circuits to other routers
  and to the concentrator's services.  The guest-side line model is not wired
  yet; see docs/snusnu-link.md.
- A router token typed with `set line<n> snusnu-token` is never shown, saved,
  snapshotted, put in a panic dump, logged or kept in the console history;
  `show config` and `save config` show only an `env:` or `file:` source.
- SSP's communications requests (SVC 44) are now answered by an SDLC line model taken from the Advanced/36's own
  line tasks. Line open, enable, open station, XID, SNRM, TEST, write, disconnect and terminate complete with the
  statuses a real line gives, and incoming traffic arrives in read blocks posted to the owning task.
- Every machine has communications line 1 by default, with nothing connected. It behaves as a line whose modem has
  no partner: `ENABLE` succeeds, and XID, SNRM and TEST time out after the IOP's retries (24 seconds).
- A line open now runs the SSP module `#CARW` first, as the Advanced/36 does, which files the line's descriptor on
  system queue 5F. Without it the APPC line task ended abnormally (MIC 8469), and `ENABLE` never enabled the line;
  now it enables the line and the subsystem shows as enabled.
  `set line1 none` removes the line. `show config`, `save config` and snapshots include the default line.
- A line with a snusnu attachment connects when SSP opens it (the first step of `ENABLE`) and disconnects when SSP
  detaches it. XIDs, TEST, link activation, PIUs and disconnects
  travel over the link, so the System/36 can reach partners on the snusnu network.
- New `comm` monitor command: shows each line's state, read blocks, pending requests and link counters.
- SVC 45, diskette data compression, is now modelled from the Advanced/36's own implementation. SSP can restore
  compressed diskette files to the disk and save disk files to diskette compressed. Before this, SIM/36 declined the
  request, and installing IDDU from the SSP 5.1 diskettes stopped in `RESTFLDR #USERDCT` with SYS-9101.
- `docs/installing-ssp-5.1.md` has a new section on installing IDDU.
- Over a snusnu link, a 5360 or 5362 line plays the primary station for the System/36: the partner's XID reaches SSP, SSP's XID3 answer goes back, the partner's link ready arrives as SNRM, and after SSP's UA the PIUs pass both ways. A primary System/36 over a link, and BSC, X.21, X.25 and autocall lines, are not modelled yet (their enable ends with a controller check).
- `set machine storage <n>K` installs a smaller main storage size that the model was also sold with, and `set machine storage default` returns to the largest. `show machine` lists each model's sizes, and `save config` and snapshots keep a chosen size.

### Fixes

- SSP Release 4 no longer reports SYS-2847 "Other tasks are running" when
  you press Enter at "IPL from disk". Just before that IPL, SSP R4 and R5
  read the control processor's task table (transient 03 with a header of
  88). SIM/36 now answers with the table a System/36 control processor
  holds after IPL with no other task running, decoded from the 5360, 5362,
  5363 and 5364 microcode. SIM/36 used to leave SSP's buffer unchanged,
  which R4 read as another task running. `autoinstall r4` no longer has to
  answer the message, and R4 now goes on to the IPL as R5 does.
- Loading the functional microcode during SSP generation no longer fails with
  `SYS-3913` on the System/36 system unit models (`5360`, `5360-s3`, `5362`,
  `5363`, `5364`). SSP links and copies the microcode from its diskette onto
  the fixed disk, as on a real machine, and the generation completes. Before,
  the unresolved references overflowed SSP's error list on Release 1 to 4, and
  SSP 5.1 looped for ever after linking `DSKT12`.
- On a volume whose own hardware table declares communications lines, SSP refused every line (`STATUS COMM`
  SYS-2196, `ENABLE` SYS-7914): the IPL now files each line's presence bits in low storage as the Advanced/36 does.
- A line-open request (SVC 44) that SIM/36 cannot serve was answered in a way SSP read as a successful open; it is
  now refused in the request's own result field.
- The decoded work station display no longer drops null and other non-order control bytes in a Write To Display or Write Error Code; each takes its screen cell, so field data after a null stays in place in the guest's Read Input Fields record.
- Clear Unit and Clear Unit Alternate now leave the screen null-filled and put the cursor at row 1 column 1.
- The Write To Display CC1 byte now resets MDT bits and nulls non-bypass input fields as the 5250 architecture defines.
- Start of Header now clears the format table before it is read.
- A Roll with its top below its bottom or an area off the screen is ignored instead of looping for billions of iterations.
- Write Structured Field payloads, read-command control bytes and Roll operands are no longer painted on the decoded screen as text.
- A Write To Display without Insert Cursor now places the cursor at the last Insert Cursor address since the unit was cleared, else the first non-bypass input field, else row 1 column 1.
- Start of Field now writes the ending attribute after output fields too, and not when it redefines an existing field; Repeat to Address leaves the write address after its last cell.
- Read-mode selection (Controller Text Assist versus ordinary reads) now reads the data stream with a length-aware tokenizer, so bytes such as a Set Buffer Address to row 4 (`11 04 11`) are never mistaken for a Write To Display.
- Legacy INI definitions refuse out-of-range ports (a listen port of 70000 used
  to wrap to 4464), malformed numbers, and boolean typos such as `ture`, which
  used to read as "no"; `signon_router_key` must be hexadecimal and fit 24 bits.
- Number errors name the value instead of printing .NET runtime text such as
  "Input string was not in a correct format."
- Configuration errors and traces no longer point at documents that are not in
  the repository.
- The system console no longer stops responding when a TN5250 client answers a panel while the emulator is busy, for example when the host is under heavy load. A key could arrive after the emulator had checked for input but before it checked for attentions, or while SSP's console task was still between its write and its read. The emulator then took the key's attention as the console's power-on. It printed `station 0.0: bind/powerOn complete` and `prompt session ready`, the key never reached SSP, and SSP waited for it. A key now keeps its attention until its status reaches SSP, as the work-station controller keeps a power-on and a waiting key apart.
- An Attention or System Request key no longer clears the attention of a key that is still waiting for SSP to read it.
- With the experimental `ws_interactive` setting, a display that has already been presented no longer loses a key that arrives before SSP can read it.
- Leaving a help panel with Enter no longer hangs the display that the help was called from. Typing a value and pressing Enter afterwards, as in CNFIGICF after Help, now reaches the program again, on the console and on TN5250 stations alike. Two emulator faults caused the hang. A task that had waited for a Test and Set bit (SVC 23) ran the call a second time when it was woken, and then waited for ever on the bit it had just set. The read that followed the help panel also returned the old Enter that closed the panel instead of the operator's new answer.
- Reconnecting a TN5250 client to the console (W1) through the multiplexer, or returning from Help on the console,
  could leave a strict 5250 client such as em34xx with a garbled screen: labels missing and every input field packed
  against the one before it, so typed input reached the wrong field (SIGN ON answered SYS-5520 Invalid user ID).
  The console's screen image now addresses every field and every run of text with its own Set Buffer Address, as the
  guest's own panels do, instead of running the whole screen straight through each Start of Field.
- `snapshot save` no longer refuses a machine whose printers write to the console, a file or a job directory, such as the default printer 0.1. Only a TN5250 printer with a connected client still prevents a save. A local printer's unfinished line or job is saved and restored with the machine.
- `snapshot save` no longer refuses while the guest waits for input on a display (an outstanding PUT-with-invite, such as the IPL sign-on or a menu). The checkpoint already carried those operations, and the restored machine completes them when the operator answers.
- `snapshot load` keeps the current session's listeners: the terminal multiplexer setting and address, and each station's listen address. It no longer rebinds to the addresses recorded when the checkpoint was saved, such as the default 127.0.0.1:2300.
- After `snapshot load`, a TN5250 client that connects to the console W1 gets the console's restored screen and, when the guest is waiting for input, an unlocked keyboard and the outstanding read, the same as at any other reconnect. Before, the screen was blank and the keyboard stayed locked until `console send Enter`.
- The console log and `console show` no longer show text under a nondisplay attribute (x'27', x'2F', x'37', x'3F'), such as the generation sign-on's password and reply prompts. They log the position and length of the hidden text instead. Values typed into a nondisplay field are echoed by length only.
- A fixed-disk sector the host cannot read or write now completes with 41, permanent I/O error. Before, a failed read gave the guest a zero sector (a scan could hand it uninitialised bytes) and a failed write completed as if it had succeeded.
- A fixed-disk read checks its guest buffer before it reads the volume.
- A fixed-disk image that is not a whole number of 256-byte sectors is refused with a message naming the partial sector. Before, the trailing bytes were silently ignored.
- `tools/imd2flat.py` refuses sectors that ImageDisk recorded with a data error unless `--allow-bad` is given. It also refuses truncated sector maps, repeated sector ids, repeated or missing tracks and gaps in the cylinders, and it warns about deleted-data marks.
- A diskette read, write or seek addressed by cylinder, head and record now reports the address of the next record back in the I/O block, as the Advanced/36's diskette driver does. SSP 5.1's `TOLIBR` builds each label read from that field, so it no longer asks for record 0 after the first `HDR1` and ends silently with nothing copied; it now walks the whole label track and copies the file from the product diskette.
- CNFIGSSP no longer refuses the Release 1 and Release 2 program diskettes with `SYS-2038 Incorrect diskette vol label for this system`. SSP's own volume 9 was refused the same way. A deleted label on the label cylinder carries a deleted-data address mark, and the read data command (D1) does not read a record with that mark (SA21-9243-4 8-8). The drive returned those records as data. On the R1 and R2 diskettes, head 1 of cylinder 0 is all deleted labels. The second half of each 256-byte record holds the duplicator's leftover bytes. SSP took those bytes for a foreign label. Now D1 on the label cylinder stops at a record that carries the mark. It completes 44, end of track, with the next address and residual that the Advanced/36's driver posts. A flat image has no address marks, so on 8-inch media the record's leading `D` stands for the mark. On every 8-inch label cylinder in the ImageDisk captures of the releases, the two agree. 5.25-inch captures record their deleted labels without the mark, and the drive reads those as before.
- After SSP wrote a data set to a diskette (`SAVE`, `FROMLIBR`), the next `TOLIBR`, `RESTORE` or `FROMLIBR` on that diskette stopped with `SYS-2038 Incorrect diskette vol label for this system`. SSP deletes the unused data-set labels with one write-control-record request (D6) whose count, 26, means "to the end of the track". The drive treated it as 27 records taken one after another from the buffer, so whatever followed the one deleted label in main storage was written over the rest of the label track, including the whole of head 1. The drive now writes that one label to every record from R to the end of the track and completes with 44, end of track, as the Advanced/36's diskette driver does.
- A request for one of the alternate cylinders 75 and 76 now completes without doing anything, and a 1024-byte request that runs past the last record of cylinder 74 completes with 42, end of volume, as the Advanced/36's driver does.
- `dsktwrite` now issues a plain write (D5) rather than a write-control-record request.
- Changing diskettes with `diskette eject` and `diskette insert` while SSP is running no longer leaves the drive failing every request. Before, the next job on the new diskette got "permanent error" until something recalibrated the drive, which SSP's `INIT` never does, so it stopped. The drive now handles a change the way the Advanced/36's driver does. Between jobs the request just runs on the new diskette. Within a job, SSP has written a stamp to label record 3, and the drive compares it with record 3 of the diskette now in the drive. The same diskette put back carries on. A different one gets completion 43 until the right diskette is back or the job ends.
- A diskette attached read-only no longer stops the machine when SSP writes to it. The drive now
  presents it as a write-protected diskette. Reads work, and each write completes with the drive's
  write-protect status (45), so SSP shows its own message (SYS-1468 for SAVE, SYS-2042
  for DELETE, SYS-2081 for INIT) with its retry, end-job-step and cancel options.
- DisplayWrite/36's editor now draws on the console. Creating or revising a document cleared W1 and then showed
  nothing: the editor screen is a 5250 text support data stream (DEFINE TEXT SCREEN FORMAT, WRITE TEXT SCREEN), and
  the console took those structured fields by their lengths and painted nothing. The console now keeps a text (WP mode)
  screen: it draws the text lines, lets `console put` key text onto the lines that accept input, and answers the read
  with a READ TEXT SCREEN response carrying the changed lines, so a document can be typed, saved and revised.
- A missing host file is now reported as `file "<path>" does not exist`, and a path whose folder is missing as `folder "<folder>" does not exist (for "<path>")`, instead of the .NET runtime's "Could not find file" and "Could not find a part of the path" wording. `save config` into a missing folder and a `savemain` that cannot create its file say so in the same plain style.
- The default `advanced36` model presents the Advanced/36's own system identity (89) and no longer the 5364's (8D), so a freshly generated SSP 7.5 system recognises the machine it runs on.
- The 5362 now presents its own identity (8F), so SSP R3, R4 and R5 generation asks for the 5362 microcode set (DSKT01-03) without a `poke 0850`.
- Machine types other than the Advanced/36 no longer claim to be hosted by an AS/400: the hosted-M36 bit at 0x08E0 and the host processor description are written only for the Advanced/36 models.
- On SSP release 5, applying a new configuration with CNFIGSSP option 12 no longer loops forever without a message. A timer that SSP registers through the control-storage timer transient now expires once and posts its owner. The work-station control task therefore ends after IPL, as it does on a real machine, and the suspend step the apply runs first can now proceed.
- On the 5360 and 5362 models (SSP R3 to R5.1), `ENABLE` of an APPC subsystem now opens the communications line. SSP's line modules on these machines drive the multiline communications adapter (MLCA) themselves, with adapter commands the line model did not know, so the line stayed closed while `STATUS SUBSYS` said `Enabled`. The adapter's SDLC commands are now answered as a nonswitched modem with nothing behind it answers them: the enable completes, receives wait, `DISABLE` turns the line off, and `comm` shows the line's held IOBs.
- Each machine model now presents the main storage it was sold with: 1024K on a 5364, 2048K on a 5362 and 7168K on a 5360. Before, every model presented 8192K. SSP 5.1's CNFIGSSP then proposed a main storage size that it refused itself (valid range 0128-7168). The Advanced/36 models still present 8192K. No source gives the 5363's sizes, so it also keeps 8192K, and `set machine storage` accepts any multiple of 2K from 128K to 8192K for it.
- Windows paths now survive the monitor command line: a backslash outside quotes escapes only a backslash, a quote, `;` or whitespace and is kept before any other character, so `snapshot load C:\Users\op\a.snap`, `tape load`, `diskette insert`, `attach`, `do` and `panic` receive the path as typed. Inside double quotes a backslash escapes only `\` and `"`, as `save config` writes them; inside single quotes nothing is special, which keeps UNC paths such as `'\\server\share\a.img'` intact. `help` now prints these rules.
- Bad numeric arguments to monitor commands (`dump`, `set`, `sector`, `diskread`, `poke`, `patch`, `step`, `watch`, `xferid`, `ace`, `iob`, the task and work station diagnostics) are refused with a message that names the argument and the range it accepts, for example `iar value '10000' is not a hexadecimal number from 0 to FFFF`, instead of messages such as "Could not find any recognizable digits." or "Value was either too large or too small for an Int32.".
- `sector` past the end of the volume now says `sector N is outside the volume: sectors run from 0 to M`; an over-long diskette record write and a fixed-disk volume too large for low storage are reported in one plain sentence each instead of with "Parameter name: … Actual value was …" lines.
- `set psr` now says when the hardware's PSR rules change the loaded value: exactly one of bits 5, 6 and 7 (high, low, equal) stays on, so `set psr 03` reports `psr = 0001 (03 loaded as 01: bit 7 (equal) on forces bits 5 (high) and 6 (low) off)` instead of silently reading back 01.
- A TN5250 printer with no client connected no longer swallows output. Output Data and Clear Printer now answer the guest with the controller's device-not-attached status (completion 41), as a switched-off twinax printer would, so SSP keeps the spool file. Printers that write to txtout, pdfout, file or the console print with no client, as before.
- A txtout or pdfout job that cannot be written no longer jams the printer. Its raw data stream is saved as `job-NNNNNN.failed` beside the output, or beside the output folder when that folder is the problem, a trace line says so loudly, and the next job starts clean.
- Configuring a pdfout printer now fails at once with a clear message when the bundled font is missing. Before, the first print job failed instead. The font is looked for beside the executable, one level above it, and relative to the working directory.
- The PDF renderer counts columns in UTF-8 characters, so it never splits a multi-byte character at column 132. Text past column 132 is still cut off, as on a 132-column printer, and a trace line now reports this once per job.
- Printer text rendering now follows SCS. A carriage return goes back to column 1 without ending the line, so overprinting merges (underscores never hide text). NL, LF, BS, HT, AHPP, RHPP and RVPP move the print position. An AVPP to a line above the current one ejects to a new page. Unknown controls and mid-line format controls no longer split a line.
- A data stream longer than one RFC 2877 print record can carry is now sent as a first/last-of-chain series of records. Before, the 16-bit record length wrapped.
- SVC 50 no longer reports a control storage transient as done when it did not run: a transient with no body, an error-stub entry, an identifier above 40, or a body that refuses the request (including an unresolvable parameter address) now stops the machine with a reason that names the transient, its inline parameters and its XR1/XR2 blocks. SVC 18 does the same for a queued transient.
- Every control storage transient call SSP 7.5 makes during IPL, sign-on, CNFIGSSP, the regression gates and STARTREK now has an explicit body, so the strict SVC 50 refusal stops only on a shape nothing has modelled:
  - Transient 0E answers #MSTR's two trace-status requests (A6 and 66) with "no trace active", clearing exactly the bytes and bits the caller reads back.
  - Transient 0A operation 00 writes the current date at TRB+8..+13 for a privileged caller, as the native routine does before it dispatches. An unprivileged caller is refused.
  - Transient 0A operation 20 accepts the type-4 timer shapes 84 nn (#CCJS, #CPSC), with the immediate task post, and 44 nn ($FRE0). The interval is in seconds. For 44, the caller waits until expiry posts it with 04.
  - Transient 0A operation 38 cancels a timer of any key, so it covers #CPSC's 08 02 as well as #CPTC's 08 01.
  - Transient 3F returns WR4 = 0000 without touching its blocks. That is the native routine's exit for a unit with no native device object.
- A transient 37 operation 04 whose block is not a packed date and time is now refused instead of declined silently.
- A storage reference outside main storage made by the control storage processor while servicing an SVC or XFER now stops the machine with a machine check naming the call, instead of being discarded at the next instruction.
- Add Zoned Decimal and Subtract Zoned Decimal are exact for every operand length the Q-byte encodes (up to 31 and 16 digits); operands of 19 digits or more no longer overflow the host integer arithmetic. Edit's status byte no longer depends on that arithmetic either.
- Loading a private-core module checks the whole private core against the end of main storage before clearing it, so a corrupt program-block page count can no longer write past guest storage.
- A ready list (system queue 40) whose chain runs outside storage or never ends is now a machine check that stops the machine, instead of a task post or wait silently leaving the task off or on the list.
- On a System/36 (5360, 5362, 5363, 5364) a diskette change now makes the drive not ready until SSP recalibrates it, the way the diskette attachment's 'diskette ready' latch works. SSP learns of the change from that and reads the new volume label. Before, SSP kept the previous diskette's label: the R3 communications install asked for `COMMBASE` and then rejected the right diskette with SYS-1493 ("Volume ID PPOLPD is not equal to PACK param"). The Advanced/36 keeps its record 3 stamp check.
- A seek with a CHRNX cylinder byte of FF is a recalibrate and completes; it was refused as a cylinder past the end of the volume.
- A call through SVC 10 now hands the called module the caller's ARR and PSR, as the Advanced/36 supervisor does by copying the caller's request block. R3's `ENABLE` of an APPC subsystem stopped with a program check at IAR 0000 in `#IANZ`, which returns through the ARR it is entered with; it now opens the line.
- On an Advanced/36, a communications line could be opened only once per IPL. After `DISABLE` (or after the subsystem ended because the partner dropped the connection, as a snusnu circuit reset does), the next `ENABLE` failed with `SYS-1916 DLC open failure 43`. The line's detach now runs SSP's `#CARW` again to release the line, as the real machine does, so `ENABLE` works again without an IPL.
- `console put R C TEXT` no longer removes every `'` and `"` at either end of TEXT, so a typed BASIC line keeps the closing quote of a string literal (`PRINT "X"`). TEXT is now quoted like any other monitor argument: one outer pair of quotes is removed and everything inside is kept as typed. See RUNNING.md.
- A post from a device, a timer or a monitor command no longer reloads the current task's registers from its request block. Five post functions (device present, work station present, router element, native SSP call, job-task wake) did so unconditionally. When the target was not dispatched, a task that was still running was rewound to its last supervisor call and repeated work it had already done.
- A dispatch while the machine is stopped for a reason other than the idle wait (for example `stop`, or a monitor command issued while stopped) now saves the outgoing task's registers before it switches. Before, it switched without saving them, and that task later resumed from stale registers.
- A monitor command that issues a supervisor call while the machine is parked at its idle wait (`wswrite`, `wsread`, the media commands) no longer overwrites the parked task's saved registers with the monitor's arguments. The arguments pass through the parked task's request block only for the length of the call, and its saved registers are put back afterwards.
- `step` on a machine parked at its idle wait no longer runs registers that belong to no task. Like `start`, it resumes only when host work dispatches a task.
- `set station 0.0 role printer` no longer crashes the monitor (the IPL still refuses a printer at 0.0).
- Copying a machine definition now keeps `set autoinstall cache`.
- A System/36 configured as the primary SDLC station can now contact a partner over a snusnu link. Its SNRM is
  answered by the link as soon as the circuit to the partner is open, and the partner is told the link is ready.
  Before, the SNRM waited for the partner to signal its own link ready, which snusnu routers and services never do,
  so the SNRM timed out after 24 seconds and SSP took the line down.
- Two System/36 guests can now hold APPC sessions with each other over
  snusnu links. A guest configured as the SDLC secondary is now handled
  properly in four ways:
  - It answers the partner's XID with the XID from its line configuration.
  - It reports the configured station address.
  - On contact, it reports the partner's XID before the SNRM. Before this
    fix, SSP ended the line task with MIC 2115.
  - Sends whose data lies in a task work area reach the line. These
    include APPC's FMH-5 Attach and CNOS. Before this fix, the PIU went
    out without its data.
- The line type that SETCOMM sets now survives. Before, running a program
  with a large work space, such as Query/36, could reset line 1 to NONE.
  `STATUS COMM` then showed NONE, and `ENABLE` answered SYS-7914 "Line is not
  configured on the system". The cause: a program's swap area and SSP's own
  records could be given the same task work area sectors. SSP keeps its copy
  of the line configuration in those sectors, and clearing the swap area
  wiped it. Swap areas now come from the same task work area allocation as
  SSP's own requests, as on the real machine.
- A refused SVC 51 (task work area access, which SEU uses for its work file) now says why the machine stopped: the disk address, the sectors, and for a translated buffer the logical pages the transfer spans and which page's translation register has no frame. It used to stop with "handler returned false without a diagnostic".
- A snapshot of a machine whose fixed disk is attached `overlay` now carries the guest's disk writes: the saved image is the file with the overlay's sectors laid over it, and the disk is restored as an overlay of that image. Before, the guest's writes since attach were lost.
- A snapshot taken while the guest waits at its idle event wait now resumes after it is loaded: the idle-wait latch is saved, and `start` on a machine stopped there re-enters the idle park instead of running stale registers. The same applies to `stop` followed by `start` on a running machine.
- The transient program block in use and the native (CPTC) timers are now saved in a snapshot. A restored timer keeps its remaining interval, so a cancel after a restore no longer reports 00:00:00.
- A snapshot load that fails no longer destroys the running machine: the checkpoint is restored into a trial machine first, and the current machine is released only when that succeeds.
- `snapshot save` is refused while the machine is running.
- `wait idle` no longer reads the guest thread's instruction counter without synchronisation.
- Building the panic dump's runtime record no longer leaves a temporary file behind when the record cannot be written.
- A snapshot now keeps the terminal multiplex setting, so loading one made with `set terminal multiplex off` no longer opens the multiplexer port.
- Long SSP jobs ran several times slower than they should: after every system queue space assign and free, the emulator re-checked the whole heap and copied its ownership journal. It now checks only what the operation changed when the heap was consistent before it, and falls back to the full check otherwise, so the invariant history is the same. Installing SSP 5.1 with all its licensed programs went from about 36 minutes to about 5.
- A freshly generated SSP 5.1 volume no longer stops at its first IPL from disk. Since the emulator began stopping on control-storage transients it could not service, the first IPL stopped with `SVC 50: transient 18 (I/O error stop): no body here`. Transients 0F, 10, 18, 1F, 23, 29, 2B and 35 now complete without changing anything, which is all the Advanced/36 does for them.
- Installing licensed programs from several diskettes no longer stops at the second diskette with `SYS-2176 Diskette drive is not ready` that no retry clears. After a diskette change, the drive reported "diskette changed" on every request, so SSP could not continue with the new diskette. Now only the first request after a change reports it, as on the Advanced/36, and SSP retries on the new diskette by itself. CNFIGSSP now installs the utilities and RPG II from the SSP 5.1 media.
- After a few SEU or RPGC jobs, SSP stopped the machine with "SVC 51 handler returned false" or a level-5 protection check in the work station data management (#WDDA, #WDDB). Every display output kept the small area SSP takes for it from the work station work space, so the space ran out. The controller now gives the area back when it handles that output, as the Advanced/36 does, and the space stays free however many jobs run.
- A free of work space that is already free, or that runs past the end of the space, is now refused and leaves the space unchanged, instead of counting the same space as free twice.
- A task suspended inside a system transient (a module run in place at real address 1000) could be dispatched again after another task had loaded a different transient over it. It then resumed in the other module's code. Under host load this intermittently sent a high-priority job task through the wrong module into an endless chain walk, and a workstation program such as STARTREK stopped responding to input. The displaced module's image is now kept when another transient replaces it, and is put back, with the working storage the module had stored inside it, before any task suspended in it resumes. This happens both when the task is dispatched and when a caller is returned to.
- When SSP powers the system off, every display station, including a TN5250 client mirroring the console, is now cleared with a Clear Unit and left keyboard-locked. Its connection stays open, so the next `ipl` presents the same client. Before, clients kept showing SSP's last panel.
- A TN5250 printer whose client connects after the IPL walks the station list but before SSP reads the configuration (for example `ipl pause`, then lp5250d, then `start`) is now in that Read Current Configuration. Before, it was left out and CNFIGSSP reported "SYSTEM PRINTER does not exist on system".
- The decoded display's Roll command now reads its top and bottom operands as 1-based line numbers, as the 5494 Functions Reference (SC30-3533, ROLL command) defines them. It rejects the documented parameter errors (a top line of zero, a bottom line past the last line, a top line not above the bottom one, a count larger than the area) without changing the screen.
- SVC 3F, which SSP Release 2's spool writer issues once after a print file is written, now completes and returns to the next instruction instead of stopping the machine with "SVC 3F is not an implemented R-byte". `CATALOG ALL,F1` on an SSP R2 volume runs to completion. The other R-bytes from 37 to 3E are still refused, and no other release issues SVC 3F.
- SSP Release 2 (5727-SS1 R2) no longer stops with a level 5 storage protection check in `#CPRT` right after the IPL SIGN ON panel. The disk IPL now reaches the MAIN menu without a workaround.
- A device request (SVC 40 to 4B) with Q bit 7 set ("wait on this event") now waits for its own completion and takes its completion element back. Before, the element stayed on the task's complete event queue, and a later multiple-event wait could take a stale disk or console completion as its event. SSP Release 2 collected more than 400 such elements during IPL. Release 3 failed in `#CPRT` the same way. Release 5's generation sign-on panel was repainted three extra times, because its wait took stale console Put completions.
- A multiple-event wait now treats a device request's translated IOB as a candidate only if the IOB was marked for multiple wait when the request was issued. Before, the waiting program's own address map was used to look at that byte, so an unrelated byte could make an old element match.
- Tape image writes now go straight to the `.tap` file, and folder tapes are saved when the emulator quits, resets or loads a snapshot, so a guest's tape writes are no longer lost when the cartridge was never unloaded.
- Tape media the host will not let SIM/36 write is mounted read-only with a note, and the guest sees a write-protected cartridge instead of writes that fail later.
- A host read or write failure under the tape drive now completes the guest's request with a device error instead of stopping the emulator with the request half done.
- Saving a folder tape no longer deletes every `.dat` file in the folder first: new blobs and the manifest are written under new names, the manifest is swapped in atomically, and only blobs the old manifest named are removed afterwards.
- SIMH images written without the odd-length pad byte now mount, data after an end-of-medium marker is ignored, half gaps are skipped, and a record carrying the SIMH error flag reaches the guest as a data check with the tape left on the bad block rather than as a tape mark.
- Folder-tape manifests with block counts that do not fit an integer, or that the blob cannot hold, are refused before anything is allocated for them.
- Folder-tape blob paths containing `:` or a symbolic link in any component are refused, by both the simulator and `tools/tape-folder.py`.
- A folder tape whose last file was written without a closing tape mark no longer gains a tape mark when it is mounted again.
- A tape write that the medium does not complete is no longer reported to the guest as successful.
- A task that ends no longer leaves its queued work behind. Timer and I/O requests it still had queued were kept, still naming the ended task. They are now removed when it ends, and its timers stop with it.
- The timer transient now handles the timer requests it used to stop the machine on: asking how long a timer has left without cancelling it, waiting for a timer to expire, cancelling a timer with its remaining time in seconds or timer units, and converting a time value. Every timer request now gets the date written back, as on the real machine.
- Timers are kept in the system's own storage, so a snapshot carries them with nothing else to save. Snapshots are now version 32, and files from earlier versions are refused.
- On SSP 7.5, `ENABLE` of a communications line no longer stops the machine at the timer transient. The transient now accepts a timer whose interval is given as hours, minutes and seconds, either as a delay or as a time of day; a time that has already passed today runs to the same time tomorrow.
- Timer transient 0A operation 40 now answers every representation the Advanced/36 time formatter handles: 2 (the time of day in 8.192 ms timer units as a binary fullword at TRB+4..+7), 4 (whole seconds since midnight as a binary fullword), and 1 and 8 (zoned HHMMSS). Before, only representation 8 worked and the machine stopped with "representation 2 is not implemented" when CNFIGICF saved an SNA/SDLC line member on SSP 7.5 or when the Release 5 disk IPL reached #MSRR.
- An invalid request to SVC 06 (assign), SVC 04 (transfer by identifier), SVC 20, SVC 33 or SVC 35 now takes the Advanced/36 supervisor-call error exit. In an ordinary task, the task ends abnormally with the error code as its MIC (SVC 06 is MIC 0052) and continues through the system's abnormal-termination program, as an SVC 22 dump does. In a system task (task ID 0009 or 0019), or in a task that is already ending abnormally, the machine stops and the stop message now names the system termination and its code. Before, every such request stopped the machine with "handler returned false without a diagnostic".
- SVC 22 (dump/terminate task) now follows the Advanced/36 abnormal-end rules. A MIC below 0100 other than 0010 and 0038 is a system program check: the machine stops, and the stop message names the system termination and the MIC in decimal (for example 0239, SYS-0239, for MIC 00EF). A MIC of 0100 or more, or 0010, stops the machine in a system task (task ID 0009 or 0019) and otherwise ends the task through the system's abnormal-termination program. Before, the low-MIC stop carried no diagnostic, and a MIC of 0100 or more in the IPL task continued instead of stopping.
- A TN5250 client's negative response, Cancel Invite acknowledgement, Test Request or Help-in-error record no longer replaces a keystroke the guest has not read yet, and a negative response is no longer mistaken for a keystroke; only Put/Get or No-op records carrying a cursor and AID are input.
- A console Save Screen now completes whether or not a TN5250 client mirrors the console, and no longer hangs when that client disconnects during the save: the console answers it from its own display.
- A client attaching to the console mid-session receives one image of the current screen, unlocked only when the guest has a read outstanding, instead of a replay of the last 64 records, and live output can no longer interleave with that image.
- A client that stops reading can no longer block the emulator: writes give up after 5 seconds and close that session. TCP keepalive is enabled on client connections.
- A connection that does not finish Telnet negotiation within 30 seconds is dropped, and a new client may replace a station session that never finished negotiating instead of being refused.
- The guest loop no longer sleeps at every preemption point while a client is negotiating; it yields at most once every 5 milliseconds.
- Station listeners are re-pointed to the chassis before a machine is destroyed, and a listener thread can no longer reach a machine that is being torn down.
- Oversized client records and sub-negotiations close the session instead of growing without limit, socket waits use poll instead of select, and the station multiplexer accepts at most 32 clients on its selector menu at once.
- When a machine is reset, re-IPLed or released, attached displays are cleared with the keyboard locked, and keys typed on the old screen are discarded instead of reaching the next session.
- SSP Release 1 disk IPLs get past `#MSTR` again. Its trace request to control-storage transient 0E (request 46) stopped the machine with `request 46 00 is not a modelled shape`. It now gets the answer the Advanced/36 control storage gives when no `#SYSTRAC` trace control area is in storage: return code 01, trace status 00.
- Control-storage transient 0E now answers SSP's trace requests the way the Advanced/36 does. It reads the `#SYSTRAC` trace control sector named by low storage `0A0F`. When that sector is missing it answers 01, and SSP then writes a fresh one and asks again. Otherwise the A6 request returns the stored trace settings, and the 66 (Release 1: 46) request installs them: the function trace ID table at `0250`, the main storage trace table, and the per-SVC trace flags. The trace status goes back to the sector. Before, A6 always answered "no trace" and 66 only cleared a few flag bits.
- SVC 1A (Log Trace Information) now writes a 32-byte entry into the main storage trace table when its function ID is enabled. It no longer stops the machine. SSP's default trace settings enable function 10, which `#SVAT` logs at every job start.
- A client that picked a display station SSP was never configured with (for example 0.2 on a volume whose SSP
  configuration has only W1 and a printer) used to be left frozen on the multiplexer's selector screen with the
  keyboard locked, because the guest builds no terminal unit block for that address and so never writes to it.
  Once IPL has built the work-station topology, the client is now shown a panel saying the station is not
  configured in SSP and naming the display stations that are, and the monitor prints the same, once per client.
- A work space that fills up no longer stops SEU and other programs. A work space assign (SVC 2C) whose area would end past the work space now moves the space to a larger task work area allocation and goes on, as the machine does. Before this change it answered Low, and the program ended or stopped the machine.
- An assign that asks to wait for space (Q bit 7) now waits. The task is issued the call again when another task frees work space. Before this change it answered Low.
- Pages a map entry gives from part-way into a work space are now mapped up to the space's high-water mark counted from that page, as the machine maps them. Before this change some of those pages were left protected.
- Disk, tape, diskette, work station, communications and task work area (SVC 51) transfers into a translated buffer now find the buffer through the issuing program's map table and module, as the machine does. Before this change they used the live translation registers, so a transfer into a page those registers did not map was refused.
- BASIC's first RUN after an APPC session started could stop the machine with an SRC CHECK (`SVC 2C ... XR1 is neither a storage block nor a program block`). It happened when the concentrator answered more slowly than a local one, as the public snusnu concentrator does. With that timing, SSP starts the PING session before the CNOS session's UNBIND response arrives, so the APPC task briefly holds two type-FF task work spaces. SSP's SVC 35 delete for the old session names its own work space at parameter list +9..11. SIM/36 ignored that address and deleted the newest work space of the type, which belonged to the new session. SVC 35 now does what the Advanced/36 does: a nonzero address at +9..11 selects exactly that work space, for a delete and for a conditional create. A conditional create with such an address used to be refused.
- A communications line no longer corrupts the system queue space. The line model gave back its #CARW parameter blocks and read blocks with the length it had asked for, not the larger size the heap had carved out: 19 bytes of a 32-byte #CARW block, 620 of a 768-byte read block. The free lists and the ownership journal then disagreed, which the `csp` trace reported as `SQS INVARIANT VIOLATION` from the first ENABLE on. The line model's storage now goes back whole.

### Changes

- `autoinstall r1` to `r4 --check` now use the licensed programs each release installs, as `r5` and `r5.1` do:
  - all four: SEU enters an RPG II member in a new library SIM36CHK, RPGC compiles it and OCL loads and runs it, and SDA starts;
  - `r3` also: SEU enters a COBOL member, COBOLC compiles it without diagnostics and it runs; Query/36 (`QRY`), IDDU (`IDDUDFN`) and DisplayWrite/36 (`TEXTDOC`) start;
  - `r4` also: IDDU (`IDDUDFN`) starts.
  - The forms come from each release's own panels: SEU has no COBOL member type before R5, so the COBOL member is source (S) saved with subtype 33 (COB); the IDDU and DW/36 menus are help menus, so the checks start the procedures behind them.
- `autoinstall --check` on `r5.1` also starts DisplayWrite/36 (Work with
  documents), and loads `APING` in BASIC.
- New `autoinstall` command. `autoinstall list` shows the SSP releases SIM/36 knows and whether each installs today. `autoinstall <release>` downloads that release's diskettes from bitsavers, checks their SHA-256 fingerprints, converts them, and drives the whole installation to a signed-on MAIN menu on the fixed disk attached as disk0. Six releases install: R1 to R5 on 8-inch diskettes, and `r5.1`, SSP 5.1 on 5.25-inch. See docs/autoinstall.md. SIM/36 ships no IBM software: the media are fetched on your request.
- `autoinstall` refuses to run without a fixed disk and suggests `create disk0 <file> 200M`. It asks before erasing a disk that holds data or resetting a machine, and refuses in a command file or piped input unless given `--yes`. `--force` tries a release marked blocked, `--offline` never downloads, `--download-only` only fills the cache, and `--verbose` shows every key it presses.
- Downloaded media are kept in a per-user cache folder (`~/.cache/sim36`, `~/Library/Caches/SIM36` or `%LOCALAPPDATA%\SIM36\cache`); `set autoinstall cache <dir>` chooses another, and `save config` keeps that choice.
- ImageDisk (`.IMD`) diskettes are converted inside SIM/36 by the same rules as `tools/imd2flat.py`, so an installation needs no Python.
- New monitor command `create` makes a blank image and attaches it in one step. `create disk0 <image> <size>` writes a blank fixed disk. Sizes are megabytes with an `M` suffix (M = 1048576 bytes, so `200M` is the 209715200-byte disk the SSP 5.1 guide used to make with `truncate`) or exact byte counts. A size SSP would refuse with SYS-2848, because it is not a whole number of 10-sector blocks, is refused with the nearest usable sizes. `create diskette0 <image> 8|5.25|2D|1 [256|512|1024]` writes a diskette with an initialized label track, which SSP's INIT, SAVE and FROMLIBR can use as it is. If the file exists or the slot holds media, `create` asks before overwriting or detaching. From a command file or a pipe it refuses unless `--yes` is given. `save config` records the result as an `attach` line. `help` lists the command, and tab completion offers the slots, the usual sizes and the diskette types.
- `reset` and `save config` share one confirmation helper with `create`. Their prompts and messages are unchanged.
- `autoinstall` waits for SYS-5677 again before powering off. It presses Sys Req, enters STOP SYSTEM, and reads
  SYS-5677 in console mode.
- The `csp` trace for SVC 0B action 2D (R3's 29) now follows the controller past its scan: its message-waiting check
  selects each display unit block with a staged message-waiting command, issues command 33 or 43, the response clears
  the staging, and the scan's end releases the 08B2 lock and posts 2000. The `actions` report names the 2D disposition
  as modelled: the controller's scan and its message-waiting commands.
- Snapshots do not keep the indicator. A restored machine shows it off until SSP next lights it.
- A System/36 system unit model now keeps a control storage load-module
  directory on the fixed disk (sectors 48 to 87). The first IPL writes the
  directory a machine has before SSP is installed, on a volume whose sectors
  there are blank. SSP generation then writes the rest. The Advanced/36 models
  are unchanged.
- On those models the IPL marks the machine's attachments in the map that
  SSP's microcode link reads at main storage `0E00`, the system disk area
  locator (transient 03) answers from the directory, and transient 18 finds the
  module its direct area word names and completes. Each IPL sets the direct
  area 2 transient words from the directory again. Direct area word 41 now returns the
  directory's sector on every model, and a write to it is refused.
- Communications lines work on a 5363 or 5364 (SSP 5.1, `autoinstall r5.1`). SSP 5.1 for those machines carries the same SDLC line modules as R5.1 on the 5360, byte for byte apart from the SVC opcode, so SIM/36 answers its SVC 44 requests with the same MLCA model: `ENABLE` of an APPC subsystem opens the line, and over a snusnu link the XID exchange and the SNRM/UA reach the guest as on a 5360. On SSP 5.1, line 1 must first be set with `SETCOMM 1,NONSWTCH,NOCLOCK` and an IPL (docs/snusnu-link.md).
- When no machine model is set, `ipl` now chooses one from the attached media. It uses IBM's unit definition table on the disk if there is one. Otherwise, on a diskette IPL, it uses the IPL diskette's SSP product: 5727-SS1 is a 5360 and 5727-SS6 a 5364. Failing that, it uses the table SIM/36 wrote at the volume's last IPL, and finally advanced36. SSP 5.1, the 8-inch releases and SSP 7.5 now IPL without `set machine model`.
- `show machine` says where the model came from. `save config` writes the model only when it was set. `set machine model auto` returns to detection.
- Snapshots record where the model came from, so the checkpoint version is now 33, and older checkpoints are refused.
- Snapshots are now version 28; earlier snapshots are refused.
- The SVC 44 trace shows the decoded request block, its data, and the module that issued it.
- A communications line's host side replaces its free-form backend setting:
  `set line<n> snusnu off` detaches the link and keeps the line, and
  `show devices` lists each line with what is connected to it.
- Checkpoint version 34: a communications line is saved as its number and
  protocol only; its snusnu settings and credential stay with the session.
  Earlier checkpoints are refused, as before.
- Lines configured with `set line<n>` replace the volume's own line definitions, and a machine with no lines
  removes them.
- Snapshots are now version 36 and carry the lines' state; earlier snapshots are refused.
- New trace classes: `comm` (alias `svc44`), `comm-data`, `snusnu` and `snusnu-frames`. The SVC 44 trace moved
  from `disk` to `comm`.
- The console shows a line opening, the link going up or down, and refused connections, including the TLS
  library's message. Each is printed once per change, and repeats are summarised at most once a minute. The router
  token is never printed.
- Snapshots are now version 37. They carry the state of an SVC 45 request that is waiting for the next diskette
  sector. Earlier snapshots are refused.
- The `disk` trace shows each SVC 45 request, the diskette and disk requests it makes, and its completion code.
- A partner's XID3 that arrives over a snusnu link now carries link fields for the System/36's SDLC line: the ABM bit is cleared, the partner's maximum BTU is capped at the largest information field the concentrator carries (at most 16384), and its I-frame window is capped at 7 (modulo 8). An XID3 from an LLC2 partner, such as an IBM i behind a snusnu router, no longer tells SSP the line is in ABM or that it may run modulo 128. An XID3 from another System/36 is unchanged. See docs/snusnu-link.md.
- The routes the System/36 publishes to the concentrator are marked native-only, so a snusnu router opens a native circuit to it (an LLC guest dialing the System/36 gets its link on one native circuit) instead of a session-profile circuit that SIM/36 refuses.
- The decoded display can build a full-screen 5250 data stream (`ConsoleDisplay::screenImage`) that reproduces its screen, fields and cursor, for a newly attached client or a Save Screen image.
- `autoinstall` now gives a complete system. After SSP it runs CNFIGSSP and installs every licensed program that bitsavers has for the release and CNFIGSSP can install. Then it ends the run with STOP SYSTEM, powers the machine off and reports that the disk is ready for IPL.
  - On `r5` and `r5.1` that is 16 programs each; `autoinstall programs <release>` lists them.
  - Programs that cannot be installed are skipped, and the reason is given in the definition, in `autoinstall programs <release>` and in the summary at the end.
- `autoinstall list` has a new column counting the programs each release installs and skips. `autoinstall programs <release>` lists them.
- `autoinstall --check` uses the installed programs before the shutdown: SEU, RPGC and the compiled program, Query/36, IDDU and BASIC.
- A release definition can declare known media damage: an exact SSP message and text that a damaged volume causes. `autoinstall` goes past only that message and lists it as a workaround. R1's damaged volume 2 uses this for the missing SYS-5676 text at STOP SYSTEM.
- `autoinstall r1` to `r4` now install the licensed programs that SSP used to refuse after a diskette change. On a System/36 the drive now reports a changed diskette as not ready until it is recalibrated, which is how SSP sees each new diskette.
  - `r1` installs 4 programs: help text, utilities, RPG II and extended SSP (feature 6000).
  - `r2` installs 5 programs: help text, utilities, RPG II, extended SSP and tape (feature 6000), and communications with X.25 and extended communications (feature 6001).
  - `r3` installs all 10 programs, communications included.
  - `r4` installs all 6 programs.
- `r1` now runs as a 5360 and `r2` as a 5362, the machines those releases ran on: R1's microcode is the 5360 DIAG24 set, and R2's DSKT02 is the 5362 set. As an Advanced/36 their diskette drive reported changes the way the Advanced/36 does, which these releases do not expect.
- `r4` uses the damaged SSP volume 13 as known damage. The apply installs online problem determination from that volume; SSP reports SYS-2520 "#ONLPD --Invalid directory entry in this file", `autoinstall` answers 2, and the run goes on without it. R4 communications stays skipped because it needs PD3.COMM, which is on the same damaged volume.
- `sim36 --version` prints the version, which comes from `vcpkg.json` alone.
- The communications guide says which diskettes hold the communications
  features of SSP R3, R4, R5 and R5.1, how CNFIGSSP installs them, and that no
  line opens on these releases yet: their SSP drives the 5360's
  communications adapter directly, which SIM/36 does not model.
- Checkpoint version 30: checkpoints now carry each printer's local output state, each display's screen and format table, and the console's outstanding read command. Earlier checkpoints are refused, as before.
- A test now pins the console's Save Screen answer to the model: ESC 12 followed by the image of the console's own buffer and its error line.
- Disk and diskette images are locked on the image file itself for as long as they are attached: exclusive when writable, shared for read-only and overlay attaches. The operating system releases the lock on any exit, including a crash or Ctrl-C. Two emulators can no longer write one image, and neither can read one that another emulator is writing. The `<image>.lock` sidecar file is gone; a leftover one from an older build blocks nothing and can be deleted.
- Fixed-disk and diskette writes are flushed to stable storage (fsync) when the image is detached or ejected.
- `autoinstall r1` installs additional help text, DFU, WSU, SEU, SDA and RPG II. Its extended SSP feature is skipped for the same reason as R2's features (below).
- `autoinstall r2` installs RPG II. Several programs are skipped, each with its reason. These are the additional help text, the utilities and the two feature diskettes. SSP does not see the diskette change when a data set runs on onto the next SSP diskette (SYS-1486), or when the feature diskette goes in (SYS-1493, then SYS-1494). R3 and R4 show the same with their program diskettes.
- R1 and R2 do not stop for the IPL after CNFIGSSP. They show "IPL from disk" and return to the MAIN menu, so `autoinstall` IPLs from there.
- Release 1 and 2 BLDLIBR ask whether to install the SEU format source members. `autoinstall` answers Y. A release definition can now answer a question that a procedure writes into the rolling Input-Output display, but only while it is the last line written.
- The diskette drive formats. SSP's `INIT ...,FORMAT` and `INIT ...,FORMAT2` work on any diskette, blank or not. As in the Advanced/36's driver, the format request for the first data track formats the whole diskette. A format that changes the data-sector size rewrites the image in the new layout and resizes the file.
- A zero-filled image whose length matches a diskette layout (for example 1255168 bytes for an 8-inch 2D diskette, or 1258496 for a 5 1/4-inch one) mounts as an unformatted diskette. Reads and writes on it find no record until it is formatted.
- A one-sided Diskette 1 formatted with 512-byte sectors (8 sectors a track, the layout `INIT ...,FORMAT2` gives it) is recognised by its image length.
- `set diskette0 readonly|writable` now applies to the next diskette inserted while the machine runs.
  `diskette` shows "read-only: the guest sees a write-protected diskette" and counts the writes the
  drive refused.
- `console fields` lists the text lines of a WP-mode screen, and which of them inhibit input.
- Snapshots are now version 40. A display's state includes its text mode: the text format, the home position and
  each text line's description. Earlier snapshots are refused.
- `set machine model` accepts every System/36 machine type: `advanced36`, `9402-236`, `9402-436`, `5360`, `5360-s3`, `5362`, `5363` and `5364`, plus the older names `5360-s1`, `5360-s2` and `5360-d`. Every model runs on the virtual control storage processor.
- `show machine` describes the selected model: the identity bytes it presents, whether it is a hosted M36, its host processor, its storage ceiling and the microcode volumes SSP asks for. It also lists the other models.
- Selecting `9402-236` or `9402-436` sets the host processor description to that system unit; a later `set machine host-*` still overrides it.
- SSP 5.1 now needs `set machine model 5364` (or `5363`): with the default it stops with SYS-0239. A volume generated by SIM/36 takes the identity of the model it is started with, so start it with the model it was generated for. See `docs/machine-models.md`.
- The timer transient now accepts any request whose interval is in timer units or in seconds, not only the few recognised shapes. A request that asks to be posted keeps its element on system queue 29 until the timer expires or is cancelled. None of these timers re-arms daily any more. The `timers` command shows each expiry as one shot.
- `trace comm` decodes an MLCA request (`MLCA 80C0 (control) line 1 (+18=16) protocol +07=02 station +0C=01 ...`) and its completion; `comm-data` adds each frame. Snapshots are version 38 and older ones do not load.
- The snapshot format is now version 35. Snapshots from earlier versions cannot be restored.
- `set` refuses values wider than the register: the PSR and the PACT prefixes (`pxr1`, `pxr2`, `pdir`, `piar`) take 0 to FF, the other registers 0 to FFFF.
- `patch` with a missing operand says which one (`patch mem: missing value`).
- The printer end-of-job trace now says that job boundaries follow the guest's Clear Printer (command 40), with `prtend` as the manual way to end a job.
- The main storage processor no longer formats every instruction's text when instruction tracing is off, decodes into a fixed buffer instead of allocating, dispatches on the operation instead of comparing mnemonic strings, and resolves the issuing member of an SVC only while tracing or where the call records it. A tight instruction loop runs roughly two and a half times faster; trace output is unchanged.
- Trace and diagnostic messages describe the emulator's behaviour instead of naming a retired development tool.
- Snapshots are now version 39, because they carry a line's `#CARW` descriptor and any release that is still running. Older snapshots are refused.
- The control storage processor now tracks which task owns the main storage processor's registers: none (the idle park), a running task, or a task whose registers are saved in its request block while the control processor works for it. Registers move only at a supervisor call's entry and exit, at the host driver's preemption point, on resume from the idle park and before the monitor resumes the guest. A post readies its task and leaves the switch to the next of these points.
- Reloading registers over a running task, or saving them into any request block but the running task's, is now a control processor machine check. The stop reason begins `machine check: register ownership:` and names the call site.
- New gate `register_ownership` (label `gate`): it fails if any code outside the register-owner code moves registers between the main storage processor and a request block. `register_ownership_self_test` proves the gate catches such a call.
- Snapshot files are now version 26. Besides the images of displaced system transients, they record the register owner and any dispatch still pending at a host boundary, in place of the idle-wait latch. Version 25 files are refused.
- `save config` writes only the settings that differ from a fresh session. A machine left at its defaults saves the single line `# all settings are at their defaults`. Replaying the file as a startup file, or with `do` in a fresh session, rebuilds the same definition. Model-dependent values are compared with what the saved model gives: a hosted model's host description is written only when it differs from the model's own. `attach` lines are always written; a `set disk0|diskette0|tape0` mode only when it is not the default.
- Stations are saved as changes to the default seven-station set: `set station default`, a `remove station` for each default station that is gone, then only the station settings that differ. A default station set writes no station lines.
- New command `set station default`: replaces the station set with the built-in seven stations.
- A storage size kept through `set machine model auto` now replays (as a model that takes it, the size, and `set machine model auto`) instead of failing the saved file.
- A snusnu line switched off with `set line<n> snusnu off` keeps its settings in the saved file.
- The guest has one clock. Machine time is the host's monotonic time since the machine started, carried across a snapshot. The guest's time of day is machine time plus a guest epoch that starts at the host's local time. SVC 2E, transient 37 operation 05 and transient 0A operation 40 read it, and native timers count in machine time. The SVC 2E, transient 37 and transient 0A traces now name the guest clock instead of the host's local clock.
- Transient 37 operation 04, which the guest issues when the operator confirms a new date and time (for example on the attended IPL panel), now sets the guest's date and time. It moves only the guest epoch, so armed timers keep their remaining time. A two-digit year below 40 is read as 20yy.
- Snapshot files are now version 24, and earlier versions are refused. The error names the version this build reads and says that checkpoints do not migrate.
- Scheduler.h no longer claims that runs are deterministic. No device posts to that queue, and guest time follows the host's monotonic clock.
- The snusnu link's network thread no longer polls every 20 ms: it sleeps until
  a frame arrives, a timer is due or the emulator queues something, so a frame
  the guest sends leaves at once (it used to wait up to 20 ms) and an idle link
  wakes about once every two seconds instead of fifty times a second.
- `sim36_snusnu_probe --test-echoes N` measures the link's added latency, and
  `--idle-seconds` reports the network thread's idle wakeups on Linux.
- `docs/installing-ssp-5.1.md` matches what current SIM/36 shows. It now answers N to "Load functional microcode?", so generation needs no microcode diskette and ends without `SYS-3913` errors. It also covers the generation sign-on panel, the converter's label-track warnings and signing on to the new system.
- `docs/installing-ssp-5.1.md` now covers installing DFU, WSU, SEU, SDA and RPG II with CNFIGSSP, and compiling and running an RPG II program.
- Read Input Fields copies the terminal's fields into the work station work space only while the unit block still names an area there. Once the area is given back, the fields go only to the read's own destination. Otherwise they would overwrite whatever SVC 2C has since put at that place, which made SSP report SYS-5465 (screen format not found) at the attended IPL's overrides.
- The attended IPL reaches its idle wait after the operator's answer in 58117 instructions instead of 58184, because SVC 2C no longer searches past leaked areas. The `live_monitor` and `snapshot` gates pin the new count, and `ipl_unattended_main_session` pins the new Read Input Fields trace line.
- Snapshot files are now version 25, because they also record the images of displaced system transients. Version 24 snapshots are refused.
- The SSP 7.5 attended IPL now idles at the SIGN ON panel after 51458 instructions, and answering the panel idles after 58444. Before, the IPL also woke the console handler for a stale console completion, which raised the counts to 71796 and 78784.
- Snapshot files are now version 27, because the ACE provenance record also stores whether the mask is a device request's issue-time copy. Version 26 files are refused.
- AWSTAPE `.aws` images are supported alongside SIMH `.tap`; the file name decides the framing.
- A missing tape path is refused instead of silently created as a blank tape; `tape load <path> new` and `attach tape0 <path> new` create one deliberately.
- On Windows, listeners use SO_EXCLUSIVEADDRUSE instead of SO_REUSEADDR, a failed WSAStartup is reported, and an access-denied or address-in-use bind names `netsh int ipv4 show excludedportrange protocol=tcp`.
- A listener that cannot bind is now an error in command files and piped input; at the interactive prompt it remains a warning.
- Snapshots now carry the native trace state. The checkpoint version is 31, so older snapshots no longer load.
- SVC 2C answers for a work space larger than 64 KB now keep every address bit instead of wrapping at 80FFFF.
- When a translated SVC 51 buffer cannot be placed, the refusal now gives the map table's reason (for example `logical page 12 is in no map entry … I/O error stop, code 81`) instead of an unmapped translation register.

### Build

- The ci workflow now runs 30 of the volume gates on every pull request. They use a volume that `autoinstall` builds from the bitsavers media (release R5 with its licensed programs). Only the downloaded media are cached. The volume is built during the job, deleted at its end and never uploaded. The SonarQube workflow runs the same gates, so its coverage no longer depends only on the private volume.
- The emulator links libcurl for the downloads. TLS trust comes from the host (Schannel, Apple SecTrust or the distribution's CA bundle); no CA bundle is shipped.
- A new workflow, `autoinstall`, installs every release whose status is `works` from a cached copy of the bitsavers media. It runs weekly, on demand, and on pull requests that touch the CSP, devices, monitor or installer.
- New dependencies: libcurl (WebSocket client; Schannel on Windows, OpenSSL
  with Apple trust evaluation on macOS, OpenSSL with the distribution's
  certificate store on Linux) and protobuf with its compiler.  The snusnu
  protocol definitions are vendored under `proto/snusnu`.
- The Windows static build may now depend on crypt32, secur32, iphlpapi and
  dbghelp (all part of Windows).
- `scripts/changelog.sh` accepts a `### Features` heading, listed first.
- The vendored snusnu protocol definitions are updated to snusnu `5b2fa8a`, which adds `RouteExport.native_only`.
- Warnings are errors only with `SIM36_WARNINGS_AS_ERRORS=ON` (the presets and
  CI turn it on); `SIM36_SANITIZE` builds with sanitizers, and a
  `linux-sanitize` preset and CI job run ASan and UBSan.
- Python is needed only for the Python-driven gates, not to build.
- CI: job timeouts, cancelled superseded pull-request runs, documentation-only
  changes skip the builds, a vcpkg binary cache saved only from main, pinned
  action versions, read-only permissions, and macOS in the release.
- Release notes are gathered from `changelog.d/` fragments by
  `scripts/changelog.sh` into `CHANGELOG.md`.
- Operating-system specifics (image locks, durable flushes, 64-bit seeks, owner-only permissions, the temporary directory, whole-file replacement, calendar clocks and standard output buffering) now live behind small classes in src/Host; a new `host_boundary` gate fails the build's tests when a platform `#ifdef`, an OS header or a direct OS call appears anywhere else in src/.
- The vcpkg baseline moves to vcpkg master of 2026-12-17 (128b6e2f), which updates the libraries built into SIM/36: curl 8.22.0 to 8.24.0, protobuf 6.33.4 to 7.37.0 (protobuf v37.0), zlib 1.3.2 to 1.4, fmt 12.2.0 to 12.2.1, libpng 1.6.58 to 1.6.59, abseil 20260107.1 to 20260817.0, and OpenSSL 3.6.4 to 3.5.10.
- The Windows build moves from Visual Studio 2019 (the v142 toolset) to Visual Studio 2022 (v143), because abseil 20260817.0 no longer accepts older compilers. The `windows-static` preset and its overlay triplet (now `x64-windows-static-v143`) select v143, and the CI job is now `windows-msvc143-static`.
- The Windows release runs on 64-bit Windows 8 or Windows Server 2012 and later. Earlier release notes said Windows 7, but the Windows 7 claim was already wrong before this change: minizip-ng opens files with `CreateFile2`, which Windows 7 lacks. The v143 build imports no other function that Windows 8 lacks.
- OpenSSL moves from the 3.6 series to the 3.5 long-term-support series on purpose. OpenSSL 3.6 reached end of life after 3.6.5 and gets no more security fixes; 3.5 is supported until April 2030, and 3.5.10 carries every fix the last 3.6 release had plus the December 2026 ones. OpenSSL is used for HTTPS and the snusnu link on Linux and macOS; Windows uses Schannel.
- Security fixes that reach SIM/36 through this update: OpenSSL 3.5.9 and 3.5.10 (26 CVEs missing from 3.6.4, the most severe rated High, among them an out-of-bounds access after `SSL_set_SSL_CTX()` during a handshake and a TLS 1.3 key-share out-of-bounds read); curl 8.23 and 8.24 (among them CVE-2026-111484, OpenSSL with Apple SecTrust accepting bad OCSP staples on macOS, CVE-2026-111952 and CVE-2026-111878, use-after-frees with OpenSSL, and CVE-2026-124335, a Schannel use-after-free on Windows); zlib 1.4 (the `gzwrite()` buffer overflow CVE-2026-85091 and several inflate and gzip-stream fixes; checkpoints are gzip files); libpng 1.6.59 (CVE-2026-46675); fmt 12.2.1 (an out-of-bounds read parsing `std::error_code` format specifiers).
- protobuf 7 marks `SerializeToString()` and `ParseFromString()` `[[nodiscard]]`; the snusnu link code now states why it does not check them. The snusnu wire format is unchanged.

### Testing

- Volume gates can now run on volumes built by `autoinstall`. A new fixture, `autoinstall_volume_<release>`, builds `<build>/autoinstall-volumes/<release>.img` from `SIM36_AUTOINSTALL_MEDIA`. For R5 it then uses CNFIGSSP to add display stations at 0.1 to 0.6. Each migrated gate names the releases it runs on and falls back to `SIM36_VOLUME`. `SIM36_VOLUME_SOURCE=licensed|autoinstall` forces one or the other, and `ctest -L autoinstall` runs the fixture and its gates. See "Volume gates" in docs/autoinstall.md.
- These gates now run on autoinstall volumes:
  - the SVC, timer, task, tape, printer and workstation probes and the monitor's volume commands, which pass on R3, R4, R5, R5.1 and SSP 5.1;
  - on R5, `multi_session_signon` and `create_media_volume`.
  The gates that check SSP 7.5's own UDT, nucleus state, menus, printer setup or communications configuration still need the licensed volume.
- The 5250 test driver now fills in the IPL sign-on's date and time when a fresh volume asks for them. It also answers SYS-5519 "Date not changed", and it matches field labels whatever their blanks ("Overrides ?").
- The `csp_query_transient` gate runs R4's and R5's reads, checks the bytes
  they get back, and checks that a read outside the modelled table is
  refused and leaves the buffer unchanged. New unit tests cover the table
  and the read.
- Ran `autoinstall r1`, `r2`, `r3` and `r4 --offline --yes --check`, end to end.
- A unit test pins the commands each release's checks type.
- The `autoinstall_offline` gate installs `r5.1` by default. After the
  installation it IPLs the disk in a new session with no machine model set.
  It checks that the machine model comes from the disk and matches the model
  used for the installation. The autoinstall workflow runs the same check.
- Unit tests for SHA-256 (FIPS 180-4 vectors), the ImageDisk reader on synthetic captures, the ZIP path-traversal guard, the media cache, the release definitions' consistency, and the step engine against a scripted console.
- New gate `autoinstall_offline`: a complete installation from a local copy of the media with downloads off. It runs when `SIM36_AUTOINSTALL_MEDIA` names a folder holding the files, and is skipped otherwise.
- Doctests cover size parsing, every diskette geometry mounted back through the drive, the exclusive-create and replace paths, the refusal from a command file, attach-after-create, `save config` and completion. The `create_media` gate drives the executable through a command file, a pipe and (POSIX) a terminal. The `create_media_volume` gate IPLs the volume with a created diskette and has SSP's INIT rename it.
- New `stop_system_message_waiting` volume gate. On the console's MAIN menu, STOP SYSTEM lights the 5250 client's
  message-waiting light, the `csp` trace shows the controller's message-waiting check issuing command 33, and `console show` reports it. It runs on
  an autoinstall r5 volume when there is one, else on `SIM36_VOLUME`.
- `action_controller` also checks the 2D consumer's trace. New unit tests cover the console and TN5250 indicator,
  re-sending it to a client that attaches later, the console's Sys Req and Attn keys, and the release definitions'
  shutdown.
- New `microcode_load` gate (label `media`): generates Release 3 as a `5360`,
  Release 4 as a `5362` and SSP 5.1 as a `5364` with the functional
  microcode loaded, then IPLs each generated disk. It needs
  `SIM36_RELEASE_MEDIA`, the directory holding the release media, and is
  skipped without it.
- New doctests cover the directory format, the baseline directory, the
  attachment map for each model, direct area word 41, the transient 03 lookup
  and its fallback, and transient 18.
- New gate `mlca_enable_5364`: the `mlca_enable` sequence on an SSP 5.1 volume on a 5364 (`SIM36_MLCA_5364_VOLUME`); skipped without it. A unit test fixes which models answer the MLCA form.
- New gate `mlca_primary`: an `autoinstall r5.1` disk (a 5364; a 5360 R5.1 disk also works) (`SIM36_MLCA_PRIMARY_VOLUME`, or installed from
  `SIM36_AUTOINSTALL_MEDIA`) against a local QA concentrator: ENABLE, STRTGRP PING and an active APPC session.
- Unit tests for the line's hardware record, the IPL's handling of it, configuration and snapshot round trips,
  and the SVC 44 refusal; a volume gate (`comm_line`) that configures line 1 and checks `STATUS COMM`.
- Unit tests for the snusnu wire encoding, the router protocol against a
  scripted concentrator (welcome, route snapshot, circuit open, XID, link
  ready, PIU, close), credit accounting, reconnect epochs, credential
  redaction and the in-process fake line.
- `snusnu_qa` gate: builds the snusnu QA concentrator, runs it on
  127.0.0.1:18081 and completes an APING with `SNUSNU.PING` through the
  real libcurl link, including after an idle spell; skipped without Go or a
  snusnu checkout.
- Unit tests for block decoding, the nothing-connected outcomes, the snusnu mapping through the in-process fake
  link, snapshot round trips, rate-limited messages and token redaction in the trace.
- `comm_enable` volume gate: on the default line, `STATUS COMM` shows the line, `ENABLE` opens it through `#CARW`,
  enables it as a secondary station, and `STATUS SUBSYS` shows the subsystem enabled and not communicating.
- Unit tests for the `#CARW` parameter block, its results and the line open's protocol byte.
- Unit tests for the compressed record format, built from the decoded rules: literals, blank runs and repeats, the
  63-byte limit near the end of a piece, the 01 record, many-piece round trips, a record that continues on the next
  request, the leading sector, end of volume, the completion codes and the snapshot state.
- The `ssp51_install` gate now also installs IDDU with a second CNFIGSSP pass and runs it after the IPL.
- Unit tests check that every published route is native-only, that an ABM XID3 with a large BTU and window reaches the line with ABM cleared and both clamped, and that a System/36 XID3 crosses byte for byte.
- Step-engine tests cover:
  - the licensed-program volume keys and requests, including the SYS-1493, SYS-1494 and SYS-1485 answers;
  - the guards against a diskette SSP keeps refusing and an answered request that does not go on;
  - a program CNFIGSSP never offers or never reports installed;
  - declared and undeclared damage;
  - the power off.
- The `autoinstall_offline` gate and the `autoinstall` workflow now install the licensed programs and run `--check`. They pass only on the final "done:" line.
- Ran `autoinstall r1`, `r2`, `r3` and `r4` with `--check`, end to end.
- The configuration surface is checked against golden transcripts
  (`test/config-transcripts.sh`) instead of an external differential run; the
  other differential gates became volume gates (`config_volume`,
  `volume_inspection`), a decoder unit test, or were retired where existing
  gates cover them.
- ctest labels `unit`, `gate`, `volume` and `media` select a tier (`ctest -L gate`).
- Gates that bind the default station ports share one resource lock; station
  drivers kill their emulators on any exit.
- New doctest cases replay the console events in the orders that failed: a key held while its task runs, a key whose attention rises between the two halves of one pass, an Attention key arriving while a key is held, and a held key on a display presented by `ws_interactive`.
- Unit tests cover the next-record arithmetic for one- and two-sided media, the label cylinder and the data cylinders, and check that a read and a seek write back only the completion fields.
- Unit tests cover D1 on deleted labels:
  - a head-0 deleted label ends the read 44 with the address of head 1;
  - a Release 2 head-1 record is never read as data;
  - a multi-record read stops at the first deleted label;
  - D2 still reads deleted records;
  - 5.25-inch media are unchanged.
- A step-engine test checks that a question in the rolling display is answered once.
- Unit tests cover the media-change stamp, the control-record write that caused SYS-2038, the format sequence for a blank diskette and for a change of sector size, one-sided formats, out-of-sequence format requests, the alternate cylinders and the end-of-volume test, and mounting unformatted images.
- A new volume gate, `diskette_round_trip`, has SSP 7.5 format a zero-filled 8-inch image with `INIT ...,FORMAT2`, write a library member and a disk file to it, and read both back with `TOLIBR` and `RESTORE`. The gate also changes to a second blank diskette and formats it. If `SIM36_DISKETTE` names an IBM-written diskette image, the gate repeats the round trip on a copy of it.
- Unit tests for the text support data streams, built from the published field layouts: the editor screen, nulling a
  row, the home position, clipping, two-byte line lengths, keyed text in the READ TEXT SCREEN response, leaving WP
  mode, the screen image, the retained state and the snapshot.
- `autoinstall --check` on `r5.1` (and so the `autoinstall_offline` gate) now creates a DisplayWrite/36 document,
  waits for the editor's screen and ends the document without saving.
- The `mlca_primary` gate picks a free port for its QA concentrator and checks that its own concentrator is the one listening there, instead of a fixed 18085, as `snusnu_s36_pair` does. When the concentrator it is given resets the circuit at the System/36's XID3 (a build older than snusnu's support for back-level LEN nodes), the gate now says so instead of failing only on "SNUSNU.PING's XID comes back".
- Unit tests for the MLCA form with synthetic IOBs: enable and disable, held receives, the stop order, a primary's idle detect, controller checks, snapshots, and the SDLC frames a secondary exchanges over a fake link.
- New gate `mlca_enable` (label `media`): IPLs an R5 or R5.1 volume with communications configured (`SIM36_MLCA_VOLUME`), enables the APPC subsystem and, with the snusnu QA concentrator and the probe, checks XID, SNRM and UA over the link. `SNUSNU_QA_CONCENTRATOR` can name a prebuilt concentrator.
- New doctest for the not-ready latch after a diskette change, and new gate `call_transfer_registers` for the registers an SVC 10 callee inherits.
- Unit tests for the `#CARW` release on detach: the release block, an open that waits for the release, a release that cannot be posted, re-enabling after the partner resets the circuit (with the fake link), and snapshots.
- `comm_enable` now disables the subsystem and enables it again, and checks that the line opens a second time.
- A unit test for how `console put` handles quoting.
- Unit tests per category, and a round-trip property test: random command sequences, rendered, replayed into a fresh session both as a startup file and interactively, give the same definition.
- New gate `snusnu_s36_pair`: two guests start an APPC session group with
  each other through a local snusnu QA concentrator.
- `autoinstall --check` on `r5.1` runs `STATUS COMM` after the licensed
  program checks and requires line 1 to still be NONSWITCHED.
- The `autoinstall_offline` gate IPLs the installed disk twice more when
  the release set a line type, runs Query/36, and requires `STATUS COMM` to
  show NONSWITCHED each time.
- New unit test: SVC 51 reads seven sectors through a translated buffer that crosses into a second, nonadjacent page frame, and names the unmapped page when the second page has none.
- The SSP 5.1 gate (`ssp51_install`) now also runs a 60-statement SEU session, saves it, reopens the member and reads every statement back.
- A randomized test runs thousands of assigns, partial frees and frees and checks that the per-operation check and the full check agree, including on a bad free.
- New media gate `ssp51_install` follows the SSP 5.1 install guide from the bitsavers diskettes to a signed-on `CATALOG`. It needs `SIM36_SSP51_MEDIA`, the directory `S36-5.25.zip` was extracted into, and is skipped without it.
- The `ssp51_install` media gate continues after `CATALOG`. It installs the utilities and RPG II, IPLs again, and compiles and runs an RPG II program that prints `HELLO`. It now also needs `S36UTIL1.IMD`, `S36UTIL2.IMD` and `S36RPGII.IMD` from the archive. The gate's output appears as it runs, with the elapsed time of each step, so a stall shows where it stopped.
- Doctests cover the controller's free of the unit block's output area, an SVC 2C area given back by forty display outputs in a row, and the refused double free. The `ssp51_install` gate runs five more SEU and RPGC jobs after the first, which used to exhaust the space.
- New doctest cases cover the Q bit 7 wait on a device request and the issue-time multiple-wait rule for translated device IOBs. The `live_monitor` and `snapshot` gates expect the new instruction counts.
- New unit tests for work space growth, the wait for space and the re-issued call, the Low answers, whole-space assigns, the map entry page count, and map-table buffer resolution, all on synthetic storage.
- A unit test creates two task work spaces of one type and checks that an SVC 35 delete or conditional create naming one of them finds that one. It also checks that a name not on the chain is not found, and that without a name the type search still works.
- A unit test assigns and frees a #CARW block and a read block through the line model's host hooks, then checks that the heap's used count returns to where it started and that its invariants hold.
- On Linux, the tests that bind fixed ports (2300 for the multiplexer, 2301..2306 for the stations, and others) now
  run each in a private network namespace when the host allows unprivileged user namespaces, so `ctest -j N` and
  several test suites on one machine no longer collide on a port.  Elsewhere (macOS, Windows, restricted Linux) they
  stay serialised on the `sim36_station_ports` resource lock.  Configuring prints the mode;
  `SIM36_TEST_NETNS=AUTO|ON|OFF` overrides it.  RUNNING.md describes both modes.
- New tests declare `BINDS_PORTS` (isolated or serialised) or `NEEDS_NETWORK` (never isolated, labelled `network`)
  through `sim36_add_test()`.
- The unit tests, `config_transcripts`, `task_dispatcher`, `action_controller` and `resource_svcs` bind fixed ports
  but were not serialised with the other port gates; they now are, or run isolated.
- Every test gets a private `TMPDIR` under the build directory, emptied at the start of each run, so temporary files
  (including the STARTREK gate's private volume copy left behind by an interrupted run) no longer pile up in `/tmp`
  or meet another test's files.
