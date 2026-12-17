### Fixes
- DisplayWrite/36's editor now draws on the console. Creating or revising a document cleared W1 and then showed
  nothing: the editor screen is a 5250 text support data stream (DEFINE TEXT SCREEN FORMAT, WRITE TEXT SCREEN), and
  the console took those structured fields by their lengths and painted nothing. The console now keeps a text (WP mode)
  screen: it draws the text lines, lets `console put` key text onto the lines that accept input, and answers the read
  with a READ TEXT SCREEN response carrying the changed lines, so a document can be typed, saved and revised.

### Changes
- `console fields` lists the text lines of a WP-mode screen, and which of them inhibit input.
- Snapshots are now version 40. A display's state includes its text mode: the text format, the home position and
  each text line's description. Earlier snapshots are refused.

### Testing
- Unit tests for the text support data streams, built from the published field layouts: the editor screen, nulling a
  row, the home position, clipping, two-byte line lengths, keyed text in the READ TEXT SCREEN response, leaving WP
  mode, the screen image, the retained state and the snapshot.
- `autoinstall --check` on `r5.1` (and so the `autoinstall_offline` gate) now creates a DisplayWrite/36 document,
  waits for the editor's screen and ends the document without saving.
