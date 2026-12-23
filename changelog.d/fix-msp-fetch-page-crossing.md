### Fixes
- An instruction that crosses a 2K page boundary in a translated program is
  now read correctly when the two pages are not next to each other in real
  storage. SIM/36 used to take the end of the instruction from whatever
  followed the first page.
