### Fixes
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
