### Fixes
- Display station pass-through from a System/36 to an IBM i now carries typed
  input.  Toward an IBM i, SSP reads the local display with work station
  command 22 (Read modified fields), which SIM/36 left pending for ever: OS/400
  got only the cursor and the AID key, typed sign-on was refused
  (`CPF1296`), and the console wedged on the next read.  Command 22 now
  returns the cursor and each modified field behind its address, both as
  screen offsets (80 or 132 columns), followed by X'04', as the Advanced/36
  microcode does.

### Changes
- The controller now remembers whether a display is in 27x132 mode (an output
  that begins with Clear Unit Alternate) and reports it in the read status.
  Snapshots move to version 41 to carry it; older snapshots are not read.

### Testing
- Unit tests cover command 22's address conversion, its truncation to the IOB
  length, 27x132 mode, and the console's modified-field record.
