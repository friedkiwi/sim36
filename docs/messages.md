# Messages

How SIM/36 words its errors, warnings, command results and trace lines.
The model is simh: one short line that names the object and says what is wrong.

## The rules

**1. One line: what happened, then what to do if the user has to act.**
Format: `<command or device>: <problem>[; <action>]`.

- Before: ``{} is already attached by another emulator ({}). Two emulators writing one image corrupt each other's runs. Use a private copy; if the other emulator only reads it, attach this one `overlay` to keep its writes in memory without touching the file.``
- After: `{} is already attached by another emulator ({}); use a private copy or attach it overlay`

**2. Short.** Errors, warnings and command results: at most 100 characters.
Trace lines: at most 120. Both are counted on the format string, before the values are filled in.

- Before: `{}: SSP switched this station to 27x132 (Clear Unit Alternate), but the client negotiated {}, a {} display. SSP takes the screen size from ...` (310 characters)
- After: `{}: SSP set 27x132, but {} is a {} display; connect as IBM-3477-FC or use a 24x80 device code`

**3. No reasoning.** Say what happened, not why the emulator behaves as it does.
Don't use "because", "so that", "which is why", "rather than", "faithful", "verbatim",
"the A/36 host would", "this emulator does not model" or "emulator decision".
Don't say what real hardware would do, unless that is the message.

- Before: `'security' has been removed: it never reached guest storage. Use 'listener-auto-signon [on|off]' (inverted sense: old 'security on' is 'listener-auto-signon off').`
- After: `'security' has been removed; 'security on' is now 'set machine listener-auto-signon off'`

This holds for asides too: no explanation in parentheses or after a dash.
Put a fact the user needs in its own table row; drop the rest.

- Before: `diskette drive: {} (an ImageDisk capture, mounted from memory: writes are not kept)`
- After: `diskette drive: {}`, then the row `  image type  ImageDisk`

**4. No citations.** No manual numbers, RFCs, sections or chapters in output.
They belong in the docs.

- Before: `{}: REFUSED - ... TERMINAL-TYPE {}, which is a {} type (RFC 1205 section 2 lists the display types, ...)`
- After: `{}: session refused: terminal type {} is a {}, this is a {} station`

**5. Lowercase words.** Capitals only for hex, registers, mnemonics, IBM IDs (SYS-nnnn, SRC),
program names and other names. No all-caps verdicts (REFUSED, NOT, PENDING, EXPERIMENTAL).
"experimental" appears at most once, in a command's help line.

- Before: `program {}: NOT RESIDENT - no loader-attributed program block (this says nothing about whether the member exists on disk)`
- After: `program {}: not resident`

**6. Plain terms.** `sectors`, not `sector(s)`, when the count is a value.
Name the object and its value: `unknown release '{}'`.

- Before: `... the last {} byte(s) are a partial sector. The image is truncated or is not a raw volume image.`
- After: `{}: {} bytes is not a whole number of {}-byte sectors ({} bytes left over)`

## Exempt

By call kind, not one message at a time:

- data dumps: `show`, `dump`, `describe` and status functions, and indented table lines;
- help and usage lines (`break <hexaddr> [report] ...`).

They skip the length rule only. The other rules hold everywhere.

## The check

`tools/check-messages.py` reads every string literal in `src/` and in the scripts in `tools/`, and checks rules 2 to 6.
The call a literal is passed to decides its kind: a message (`MonitorError`, `fmt::print`, ...)
or a trace line (`trace_.csp`, `ws`, `refuse`, ...). Any other literal that reads as words is
"text": a fill-in value such as `readOnly ? " (read-only)" : ""`, a returned or appended string,
a table entry. Text has the trace lines' length limit and all the other rules.
The ctest `message_style` (labels `gate`, `quick`) runs the check;
`message_style_tool` tests the check itself.

The check cannot judge tone. Read each new string against the rules as well.

The test fails on any violation. To see them:

```sh
tools/check-messages.py --list       # file:line: rule: text
tools/check-messages.py --dump       # every message the check reads, with its kind
```

A message that breaks a rule is rewritten; there is no list of exceptions.
