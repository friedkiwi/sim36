### Changes
- `show diskette0` and `attach diskette0` list the image type (`raw` or `ImageDisk`) and the access (`read-only` or `read-write`) as rows of the table. The explanations after the path are gone.
- Messages, tables and trace lines throughout the emulator no longer carry explanations in parentheses or after a dash. Scripts that match on the old wording need the new one.

### Testing
- `tools/check-messages.py` checks every string in `src/`, not only the first argument of a message call, and refuses explanatory asides and ordinary words in capitals. The new test `message_style_tool` checks that a bad string is found wherever it stands.
