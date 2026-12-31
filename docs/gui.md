# The Windows GUI: design

Status: design. Nothing here is built unless a section says so.

`sim36w` is a Windows program over the same emulator core as the `sim36`
command line. The work is two pull requests: the first makes the core usable
by either program, the second adds the GUI.

## Structure

```
sim36 (CLI)          sim36w (Win32)
        \            /
     SessionController      command thread, events, status snapshots
              |
     SimulatorSession -> Machine
```

| Part | Work |
| --- | --- |
| `sim36core` | The emulator, the monitor commands and the session. No terminal, no UI. |
| `sim36cli` | The prompt, line editing and history. |
| `OperatorIo` | What the core asks of its program: output, yes/no, questions, progress. |
| `SessionController` | Owns the session on a thread of its own. A program queues commands and gets events; it never touches `Machine`. |

The CLI's output does not change: the gate scripts assert it.

### Progress and cancellation

Built. `OperatorIo` reports long work as one task at a time: begun, advanced, ended.

- A download is a task per file. An installation is its downloads, then one
  install task with a step number, step count and text.
- Nothing is reported for a file that is already in the cache.
- Cancel sets `OperatorIo::cancellation()` from any thread. The core throws
  `host::Cancelled`, which is not a failure. The program resets the token
  before the next operation.
- An error carries the command line's text and a short reason for a dialog.
- `planAutoInstall` fills the review page; `autoInstall` starts the
  installation and asks nothing.
- Cancelling an installation stops and releases the machine. A failed one
  leaves the machine as it was, for inspection.

## Configuration files

Both programs open and save the same command files (`save config`).

- Opening a file starts a new session, because a saved file lists only what
  differs from the defaults.
- `save config` drops comments and commands such as `ipl`. The GUI warns
  before it replaces a file that holds more than `save config` would write,
  that was not read to its end, or that another program has changed.
- A command does the same from a button, a menu and the monitor: all go through
  `MainWindow::perform`. Only a typing error shows in the monitor and not in a
  message box.
- Exit, Open, New, `quit` and `panic` ask to save settings that the file does
  not have. A changed diskette or tape alone does not count.
- The window position, the recent images and Station Configuration are
  per-user settings, not in the file.

## Terminals

A display station is reached in one of three ways, chosen per station:

```
set terminal gui on|off|default
set station <port.address> access gui|multiplex|listener|default
```

| Access | Reached through |
| --- | --- |
| `gui` | a tab of the GUI |
| `multiplex` | the station multiplexer |
| `listener` | the station's own TN5250 port |
| `default` | `set terminal gui`, else what the program and `set terminal multiplex` give |

- A station has one owner. The multiplexer offers only its own stations.
- With nothing chosen, the GUI uses tabs and the CLI the multiplexer. The
  file is not changed by opening it. `set terminal gui default` goes back to
  nothing chosen.
- `set terminal multiplex off` still means direct listeners.
- A bus on TWX1 keeps its cable.

A CLI that opens a file with `gui` stations serves those through the
multiplexer, even with `multiplex off`, and says so once after the file has
loaded. The definition keeps `gui`, so saving loses nothing.

A GUI terminal is a 5250 session inside the process. It joins the station
where the multiplexer hands over its clients, not as a twinax cable: a cable
takes the whole bus, and with it the console commands, `autoinstall`'s
console and the declared printers. `DisplayTerminal` is that session's
client; `TwinaxScreen` gives it the screen, field and keyboard rules a TWX1
display has.

`SimulatorSession::localTerminals` has the sessions of the `gui` stations. A
tab attaches two callbacks to one and hands it the operator's records. The
console's tab gets the current screen when it attaches; another station's
gets what was written while it had no tab.

### Station Configuration

Machine > Station Configuration, and the menu of a station's tab: the font and
its size, the cursor, column separators, the console beep, the colours and the
keys. All station tabs share them. The default font is the first one
installed of IBM3270, IBM 3270, Cascadia Code, Consolas and Courier New; a font
the user chose stays. Nothing beeps during an installation. The model and
keyboard type of a station are the machine's, in the Configuration tab.

### Keys

Built. These are the defaults; the keypad's Enter can have a function of its
own. A key does one thing, and a function can have several keys.

| Key | 5250 key |
| --- | --- |
| Enter | Enter |
| Right Ctrl, Ctrl+Enter | Field Exit |
| Keypad + and - | Field+ and Field- |
| F1 to F12, with Shift | PF1 to PF12, PF13 to PF24 |
| Page Up, Page Down | Roll Down, Roll Up |
| Esc, Shift+Esc | Attn, SysRq |
| Left Ctrl, Ctrl+R | Error Reset |
| Tab, Shift+Tab, Shift+Enter | next field, previous field, New Line |
| Home, End | Home, end of the text in the field |
| Alt+F1, Ctrl+P, Pause | Help, Print, Clear |
| Alt+Insert, Alt+End | Dup, Erase Input |
| Alt+B, Alt+U, Alt+W, Alt+J | In DisplayWrite/36: bold, underline, word underline, end of these |
| Alt+Y, Alt+H | In DisplayWrite/36: half a line up, half a line down |
| Alt+C | In DisplayWrite/36: center the line |
| Alt+S, Alt+N, Alt+P | In DisplayWrite/36: stop code, next stop code, page end |
| Alt+T | In DisplayWrite/36: show the codes in the text, or only the one at the cursor |

In DisplayWrite/36:

- Bold and underline together: press the second key on the first one's place
  in the text, the blank before the word.
- Superscript is Alt+Y, the text, Alt+H. Subscript is Alt+H, the text, Alt+Y.
  They and the word underline are not seen on the display, only in print.
- While a block is marked for Move or Copy, a character moves the cursor to
  the next one like it.

Each station's tab has a toolbar with Attn, SysRq, Reset, Field Exit and
Cancel. Cancel is PF19, the command key SSP's displays give it.

A Ctrl key counts when it is released with no other key in between. A click
moves the cursor; dragging selects a rectangle for Ctrl+C. Ctrl+V types into
the input fields from the cursor on.

## Window

One window, a toolbar and tabs. The toolbar shows the operator panel's
four digits at its right end, whichever tab is open.

| Tab, in this order | Shows |
| --- | --- |
| Operator Panel | the 5362 panel, and under it the monitor |
| Configuration | the machine definition |
| Console | the console; not closable, connected from start-up and across `reset` and `ipl` |
| Printers | the spool manager |
| One per GUI station | the terminal, like the console |

Toolbar: IPL (with IPL paused), Start, Stop, Reset, Diskette, Tape and, set
apart, Panic. A button is off when its command would be refused. After a
panic dump the GUI offers a new session. Panic, and `panic` in the monitor, has
one dialog: what happened, how to reproduce it, and Save and terminate,
which asks for the file. Cancel lets the machine run on. Function keys go to the terminal
that has the focus. Stop also ends a long command such as `wait` or `step`.

Diskette and Tape, in the toolbar and in the Media menu, have New: a file and
a diskette type or a volume ID. It writes the blank medium with `create` and
puts it in the drive. It asks before it replaces a file. The diskette types
offered are those with a use of their own; `create` has more:

| Type | For | Drives of |
| --- | --- | --- |
| 8-inch, 1225K | saves | 5360, 5362, Advanced/36 |
| 8-inch, 997K | files for other systems | 5360, 5362, Advanced/36 |
| 8-inch single-sided, 250K | files for older systems | 5360, 5362, Advanced/36 |
| 5.25-inch, 1229K | saves | 5363, 5364, Advanced/36 |
| 5.25-inch, 1001K | files for other systems | 5363, 5364, Advanced/36 |

The first type offered is the one for saves on the machine's model.

Recent, in the same menus, has the last ten images that were in the drive,
whether a menu, a command or the opened file put them there. Those of an
installation are not added.

### Operator Panel

Laid out like the panel of a 5362, with its diskette slot beside it, and
worked like it (SY31-9016 and SC21-9026):

1. With the mode switch at Service, where it starts, Power switches the
   machine on without an IPL. Function shows 1 and the display 0000.
2. Select Function steps through the functions.
3. The Input keys raise the digits of the IPL option.
4. Start Function does the function: 1 IPLs from the disk, 2 reloads.

At Normal, Power IPLs from the disk at once and only function 1 can be
selected. IPL in the toolbar and the `ipl` commands are shorthands and do not
need the panel.

The four digits, here and on the toolbar, show the first of these that applies:

| State | Digits |
| --- | --- |
| Power off | dark |
| Lamp test | `8888` |
| Digits keyed, or a function's answer, since the machine last started | those |
| Running, SSP's IPL complete | `----` |
| Running, during an IPL | the CSP's reference code, as it changes |
| Stopped | the code it stopped with |
| Power on, no IPL yet | the IPL option, `0000` |

The codes of a running machine and `----` are a choice of the GUI, not what
the known 5362 panel program does: that shows a code only when the CSP stops
([hardware-csp.md](hardware-csp.md), section 18.10), and `show panel` answers
as it does. The digits change at most five times a second, so not every code
of an IPL is seen; `trace src` lists them. The advanced36 CSP posts only 0000
during an IPL.

The IPL is complete when SSP says so in main storage: its IPL program sets bit
40 of 08AB as the command task goes on as the command processor
(`IplCompletion`). This is the same on both CSPs, and a restored checkpoint
has it. An unattended IPL gets there before the SIGN ON display. An IPL that
stops at IPL SIGN ON gets there after that sign-on; until then SSP tells the
other displays that the IPL is in progress. While SSP is generated or reloaded
from diskette, the code stays.

| Control | Does |
| --- | --- |
| Power, with the power on | `reset`: the power goes off |
| Start Function, 1 to 3, on a running machine | asks, stops it and IPLs |
| Diskette slot | insert or eject |

On the microcode CSP the keys are the `set panel` and `press panel` commands,
answered by the panel's own program when there is one. The advanced36 CSP has
no panel, so the tab plays it (`FrontPanel`): Select Function has functions 1,
2, 5, 6, 8 and 9 there, of the 1 to E of the microcode CSP, and the IPL option
has no effect.

The lights, all of which the lamp test lights as well:

| Light | On |
| --- | --- |
| Power On | While the power is on; `POWER OFF` at the console puts it out. |
| Temp, Voltage, Current | Never. On a 5362 they report a hardware fault that has switched the system off: too warm, or a wrong output of a power supply (SC21-9026-1 page 1-11, SA21-9436-5 page 2-11). SIM/36 has no such fault. |
| Console | Microcode CSP: when SSP reports that the system console is not in operation, until it reports the opposite. advanced36: never; that CSP makes no such report. |
| Program | The machine stopped at a program error the system cannot correct. |
| Processor | The machine stopped at an error the processing unit found and cannot correct. On advanced36 also a supervisor call it cannot do. |
| Diskette in Use | From the first request of SSP to the diskette drive until 2 seconds after the last. |
| Output Display | Microcode CSP: with the code of a stop, or after the Display key. advanced36: never. |

Diskette in Use is steady, not a blink for each access: on a 5362 it is on
while the system has the drive reserved (SA21-9436-5 page 2-11). SIM/36 sees
seeks, reads, writes and formats, not the reservation, so the 2 seconds are our
choice, and the light can go out while a job still holds the drive.

### Network Terminals

Machine > Network Terminals opens a window of its own, which keeps its place
and can stay open: the multiplexer's address, its sessions, direct listeners
and TWX1 buses.

One row per multiplexer session: state, client address, terminal type,
connected since, traffic. Clients still on the station menu have a row.

| Action | Command | Effect |
| --- | --- | --- |
| Disconnect | `disconnect station <port.address>` | The client is closed. SSP sees the display switched off; a display on the microcode CSP stays on. |
| Disconnect, on the station menu | `disconnect client <address:port>` | The client is closed. |
| Reset | `reset station <port.address>` | The display is switched off and on; the client stays connected. On the microcode CSP a signed-on display stays blank until SYS-7300 is answered on the system console (RUNNING.md). |

Both ask first. The console is never switched off: Disconnect closes only its
client, and Reset repaints it. GUI terminals have Reset in their context menu.
`disconnect station` switches a GUI terminal's display off, which `save
snapshot` needs on the advanced36 CSP, with the machine running so that SSP
sees it; Reset switches it on. A display on the microcode CSP stays on: only its
terminal is disconnected, and Reset connects it.

### Printers

The jobs SSP has printed, not SSP's own spool queue.

- `set station <port.address> output tray <folder>` keeps each job there: one folder
  with the raw data stream and a description. The CLI can write one too.
- A job ends where `txtout` and `pdfout` end theirs.
- List: time, printer, title, pages; unread in bold. Preview on the
  configured paper.
- Actions: print, save as PDF, text or raw data, mark read, delete, clear all,
  end job. Nothing is deleted automatically.
- `output console`, which printer 0.1 has by default, comes here in the GUI and
  is text in the CLI. The definition is the same; the program names the folder.

### Configuration

Pages: Machine; Disk, Diskette, Tape; Stations; Communication Lines; Advanced.

- Choices come from the core's tables, so only valid ones are offered. Each
  has one short label: no keyword with a description after it, no device code.
  The labels are in `Gui/Model/ChoiceLabels` and the resource file.
- DBCS displays are not offered. A value that is set but not offered stays,
  as the current choice.
- Disks, stations and lines have Add or Attach and Remove buttons; the diskette
  and tape drives have those of the Media menu.
- Edits go to a draft. Apply checks the whole draft and commits it in one
  step; an error is shown beside its field.
- With a machine constructed the fields are read-only, and a bar offers Reset
  Machine.
- The draft follows the session's definition. An edited setting keeps the edit;
  the others still follow. Open, New and Exit ask before edits are lost, and
  Save and IPL before they leave them out.
- A page that does not fit the window scrolls.
- Show Commands lists the draft as `save config` writes it.
- Stations has the list and, beside it, the settings the selected station uses:
  a printer has no Access, a display no Output, and Listener is there only for
  a station with a direct listener. A listener that is not shown is kept.
- Under All stations are the multiplexer and its listener. The default display
  access and the TWX1 listeners are under Advanced settings.
- A page or a station with a problem has a warning sign in its list. A problem
  under Advanced settings is shown beside that button. When Apply finds one,
  the tab goes to its field.
- The Stations page and the dialogs have access keys.
- A line has Connect to snusnu and a masked token field; the defaults do the
  rest. Endpoint, CA file, local CP and partner are under Advanced settings.
  A token from a variable or a file stays until one is typed: the field shows
  the name of its source, never the token. A typed one is marked as not saved.
- Apply leaves the diskette and tape drives alone; they have their own
  commands. A listener that cannot open does not undo it: the draft is applied
  and the field gets a warning, as at the prompt. Other edits can still be
  applied.

Built: `Gui/ConfigPage` with a `Gui/ConfigForm` per page, over
`Gui/Model/ConfigDraft`, which has no Windows in it. In the core:

| Part | Where |
| --- | --- |
| Tables and rules, shared with the `set` commands | `Configuration/SettingRules` |
| Check, each problem with its field | `Configuration/ConfigCheck` |
| Choices | `Configuration/ConfigChoices` |
| Check and apply on a session | `SimulatorSession::checkConfiguration`, `applyConfiguration` |
| Show Commands | `ConfigurationRenderer::renderCommands` |
| What replacing a file would lose | `Monitor/CommandFileReview` |

**Firmware** appears with `csp-type microcode`, a row per file of the model:
path, Browse, Download, and `Found`, `Missing` or `Invalid file`. The optional
panel program also has "Don't use". Download is offered when the firmware
table has a URL, asks first, saves to the per-user folder and puts the full
path in the draft. An IPL without its IPL ROS offers the same download.

### Autoinstall

Built: `Gui/NewMachineWizard`, and `Gui/TaskWindow` for progress.

File > New Machine: install SSP, use an existing disk, import from an OS/400
save file, or start empty. The install wizard asks for the release, then the
disk, then shows what will be downloaded, erased or reset. That page is the
only confirmation. The list has one item for each release `autoinstall` has
working; those on a model's own CSP are named after it, as in "SSP Release 5.1
(Model 5362 CSP)".

`autoinstall` typed in the monitor installs on the machine as it is; from there
on the two are the same.

The installation runs on the Console tab under a progress bar, with the
keyboard locked and only Cancel active. It ends with a summary, or
with the failed step, the reason and a hint. A cancelled installation leaves
an incomplete disk and keeps its downloads.

### Import from a save file

Built: `Gui/NewMachineWizard`, `Gui/Model/ImportReview`. The commands are in
[savf.md](savf.md).

| Page | Shows |
| --- | --- |
| Save file | the file, with Browse |
| Machine | the Advanced/36 machines in it; the problem of one that cannot be imported |
| Disk | the image, first `<machine>.img` in Documents; the configuration goes beside it |
| Summary | the files created or overwritten, the machine stopped or reset, the unsaved changes discarded |

- The Summary page is the only confirmation. The other choices ask about the
  open machine when the first page is left.
- `savf import` typed in the monitor asks its question; from there on the two
  are the same: `importSaveFile`, a dialog with Cancel, and the new
  configuration open in the window.
- A cancelled or failed copy leaves the files and the open machine as they were.

## Dialogs and messages

- Every download has a dialog with a progress bar and Cancel. It closes by
  itself.
- Text follows [messages.md](messages.md). File sizes and hashes are not
  shown; diskette types are given in K.

## Resources and Windows

- Plain Win32. `sim36w.rc` holds the menus, dialogs, tab pages, shortcuts,
  strings, icons and version. Code maps their IDs to commands.
- The program icon follows the covers of the System/36 manuals: a diagonal 36
  and a red rule. `tools/make-gui-icons.py` draws the icons.
- `sim36w.manifest` selects Common Controls 6, per-monitor DPI awareness and
  UTF-8.
- x64, Windows 8 and later. Newer DPI functions are looked up at run time.
- `tools/check-messages.py` reads the resource file too.

## Pull requests

1. Core and CLI: the targets and `OperatorIo`; `SessionController`,
   cancellation and locking for the multiplexer's view of the machine; station
   access and the CLI fallback; session list, disconnect and reset; the tray
   output; the configuration draft and structured progress.
2. GUI: target, resources, manifest, packaging; window, toolbar, terminal
   tabs; Network Terminals; Printers; Configuration, downloads and
   the wizard; the Operator Panel.

Not included: other platforms, 32-bit Windows, dark mode, SSP's spool queue.
