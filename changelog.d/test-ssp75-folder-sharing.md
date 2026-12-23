### Testing
- `ssp75_lpp_regression` no longer holds the job queue while it prints its DisplayWrite/36 document, so the print job
  starts at once. It also prints with option 6 from inside Work with documents, and checks that the print job opens
  the folder the DW/36 session still has open: the job stops at TXT-0802 (printer P1 not supported), never at
  TXT-0019 (folder in use). The gate then cancels that job, so none is left waiting.
