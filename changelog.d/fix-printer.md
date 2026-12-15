### Fixes

- A TN5250 printer with no client connected no longer swallows output. Output Data and Clear Printer now answer the guest with the controller's device-not-attached status (completion 41), as a switched-off twinax printer would, so SSP keeps the spool file. Printers that write to txtout, pdfout, file or the console print with no client, as before.
- A txtout or pdfout job that cannot be written no longer jams the printer. Its raw data stream is saved as `job-NNNNNN.failed` beside the output, or beside the output folder when that folder is the problem, a trace line says so loudly, and the next job starts clean.
- Configuring a pdfout printer now fails at once with a clear message when the bundled font is missing. Before, the first print job failed instead. The font is looked for beside the executable, one level above it, and relative to the working directory.
- The PDF renderer counts columns in UTF-8 characters, so it never splits a multi-byte character at column 132. Text past column 132 is still cut off, as on a 132-column printer, and a trace line now reports this once per job.
- Printer text rendering now follows SCS. A carriage return goes back to column 1 without ending the line, so overprinting merges (underscores never hide text). NL, LF, BS, HT, AHPP, RHPP and RVPP move the print position. An AVPP to a line above the current one ejects to a new page. Unknown controls and mid-line format controls no longer split a line.
- A data stream longer than one RFC 2877 print record can carry is now sent as a first/last-of-chain series of records. Before, the 16-bit record length wrapped.

### Changes

- The printer end-of-job trace now says that job boundaries follow the guest's Clear Printer (command 40), with `prtend` as the manual way to end a job.
