# The twinax work station controller

`set terminal twx1 <bus> listen <host>:<port>` makes a bus a TWX1 cable
([RUNNING.md](../RUNNING.md)). On the microcode CSP, IBM's own controller code
drives it. On the Advanced/36 CSP there is no such code: there the
Advanced/36 host code did the controller's work. SIM/36 has a controller of
its own for it, described here.

## Where it is attached

SSP's work station requests end at a `WorkStationSlot`, one per address, whose
host end is an `IWorkStationBackend` or an `IPrinterBackend`. Above that
interface is what every station shares: the requests, unit blocks and status
the guest sees. Below it, for a TN5250 station, is a client that understands
5250 data streams. A twinax display station does not, so this is where the
controller goes. No TN5250 session or client is involved.

| Part | Work |
| --- | --- |
| `TwinaxScreen` | One display's screen, format table and keyboard: the data stream, field rules, operator errors, read records, save and restore. No I/O. |
| `TwinaxWorkstation` | The station model (`VirtualWorkstation`) answering from a `TwinaxScreen`. |
| `TwinaxPrinter` | A printer's data, in blocks of up to 256 bytes. |
| `TwinaxController` | One bus: a thread that polls its seven addresses and sends twinax commands over a `host::TwinaxCable`. |

The screen lives in the controller, so saving and reading it need no answer
from the terminal, and a terminal that comes back is painted again.

## Stations

Every address of the bus gets a slot that can be a display or a printer; the
machine definition need not declare it. An address with nothing on it is
polled every 500 ms. One that answers is taken through Set Mode and the
identification reads, and comes on line as what it says it is. Until SSP
configures the slot, its kind follows what answered; then SSP's configuration
record decides. A station on line is polled every 25 ms, and again at once
after a key. Three polls without an answer, or power-on status, and it is
gone.

- The console, 0.0, is part of the machine. SSP's output is kept with or
  without a terminal, so an IPL waits at its first display until one is
  plugged in, and unplugging it is no power-off.
- At any other address the terminal is the station. When it goes, SSP sees a
  display switched off; when it answers again, one switched on.

## What is sent

The controller compares what a display should show with what it has sent and
writes the difference: a clear for a run of nulls, a short write queued with
its address, or Write Immediate Data and a Write Activate of up to 240 cells.
Then the cursor, the control byte (screen size, alarm, blinking cursor) and
the indicators. A real terminal can report itself free and still be storing data, so after a
Write Activate the next command waits for two polls that find it free. An
exception means a command was refused, perhaps because the one before it was
lost: the controller resets it and sends the last write again, command and
data, and the cursor and control byte. After four refusals in a row, or a line
parity error, it sends the whole screen. A printer's block is sent again the
same way. One message queues at most 16 frames, apart from a Write
Activate's data.

## Keys

Scan codes are those of the 122-key typewriter keyboard, or of the Enhanced
keyboard when the keyboard identification has bit 80 on. The Enhanced
keyboard's table has not been tried with a real terminal. Characters are US
English, code page 37.

Field rules follow SC30-3533, operator error numbers GA27-3960. A key pressed
while the keyboard is locked is lost, except Attn, Sys Req and Reset.

## Limits

- In DisplayWrite/36's editor, Cmd and a letter give the functions of its
  legend and the next stop code. Symbols and the next text column are not
  there.
- No magnetic stripe reader, light pen, ideographic or extended attributes.
- A checkpoint is refused while a station other than the console, or a
  printer, is on the cable. The console's screen is saved.
- A signed numeric field read with Read Input Fields keeps its full length,
  with a blank in the sign's position, as TN5250 stations here return it.
- Printer status other than "buffer full" is shown by `show stations` and not
  reported to SSP.
