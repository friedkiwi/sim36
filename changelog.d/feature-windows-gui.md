### Features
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

### Fixes
- Without the panel's own program, `press panel select` and `press panel input`
  follow the switch as the real panel does: at Normal only function 1, no digits.
- After `load snapshot` on a microcode CSP the session status has the system
  reference code before the machine runs.
- `save snapshot` names a command that exists when a display is connected.
