### Testing
- A new volume gate, `ssp75_lpp_regression` (labels `volume` and `lpp75`), drives the licensed programs on the
  licensed SSP 7.5 volume as an operator would, with our own programs and text. It runs SEU, RPG II and COBOL compiles
  and runs, POP's library list, browse and full-screen editor, and a BASIC program run, saved and loaded back. It
  starts Query/36, IDDU, SDA, DFU and WSU, and on the console a DisplayWrite/36 document is created, saved and revised.
  Printing that document is reported as a known failure: the print job stops at TXT-0802, and the cause is not known yet.
