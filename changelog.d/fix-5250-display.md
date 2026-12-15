### Fixes

- The decoded work station display no longer drops null and other non-order control bytes in a Write To Display or Write Error Code; each takes its screen cell, so field data after a null stays in place in the guest's Read Input Fields record.
- Clear Unit and Clear Unit Alternate now leave the screen null-filled and put the cursor at row 1 column 1.
- The Write To Display CC1 byte now resets MDT bits and nulls non-bypass input fields as the 5250 architecture defines.
- Start of Header now clears the format table before it is read.
- A Roll with its top below its bottom or an area off the screen is ignored instead of looping for billions of iterations.
- Write Structured Field payloads, read-command control bytes and Roll operands are no longer painted on the decoded screen as text.
- A Write To Display without Insert Cursor now places the cursor at the last Insert Cursor address since the unit was cleared, else the first non-bypass input field, else row 1 column 1.
- Start of Field now writes the ending attribute after output fields too, and not when it redefines an existing field; Repeat to Address leaves the write address after its last cell.
- Read-mode selection (Controller Text Assist versus ordinary reads) now reads the data stream with a length-aware tokenizer, so bytes such as a Set Buffer Address to row 4 (`11 04 11`) are never mistaken for a Write To Display.

### Changes

- The decoded display can build a full-screen 5250 data stream (`ConsoleDisplay::screenImage`) that reproduces its screen, fields and cursor, for a newly attached client or a Save Screen image.
