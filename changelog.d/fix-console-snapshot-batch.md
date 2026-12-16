### Fixes

- `snapshot save` no longer refuses a machine whose printers write to the console, a file or a job directory, such as the default printer 0.1. Only a TN5250 printer with a connected client still prevents a save. A local printer's unfinished line or job is saved and restored with the machine.
- `snapshot save` no longer refuses while the guest waits for input on a display (an outstanding PUT-with-invite, such as the IPL sign-on or a menu). The checkpoint already carried those operations, and the restored machine completes them when the operator answers.
- `snapshot load` keeps the current session's listeners: the terminal multiplexer setting and address, and each station's listen address. It no longer rebinds to the addresses recorded when the checkpoint was saved, such as the default 127.0.0.1:2300.
- After `snapshot load`, a TN5250 client that connects to the console W1 gets the console's restored screen and, when the guest is waiting for input, an unlocked keyboard and the outstanding read, the same as at any other reconnect. Before, the screen was blank and the keyboard stayed locked until `console send Enter`.
- The console log and `console show` no longer show text under a nondisplay attribute (x'27', x'2F', x'37', x'3F'), such as the generation sign-on's password and reply prompts. They log the position and length of the hidden text instead. Values typed into a nondisplay field are echoed by length only.

### Changes

- Checkpoint version 28: checkpoints now carry each printer's local output state, each display's screen and format table, and the console's outstanding read command. Earlier checkpoints are refused, as before.
- A test now pins the console's Save Screen answer to the model: ESC 12 followed by the image of the console's own buffer and its error line.
