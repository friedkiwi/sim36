### Fixes
- A printer that writes to `txtout` or `pdfout` now publishes each report as soon as SSP has finished printing it. Before, the last report printed stayed open until something else printed, or until `end <printer>`. The emulator now also ends a job at the spool writer's end-of-queue sequence, a form feed followed by AVPP to line 1 sent on its own. A TN5250 printer client gets its end-of-job record at the same point.
- No more empty `job-NNNNNN.txt` files. SSP's spool writer positions the paper before its first Clear Printer, and that was written out as an empty first job. A job that prints nothing now makes no file, no PDF, no TN5250 end-of-job record and no console `[end of job]`.

### Changes
- `end <printer>` says "nothing printed since the last job; no job to end" when there is nothing to end. The end-of-job trace now says what ended the job: Clear Printer, the spool writer's end of queue, or `end`.

### Testing
- New unit tests (`tests/PrinterJobTests.cpp`) replay the spool writer's sequence through the printer device. They check that the last file is published when the queue empties, that no empty file is ever written (txtout and pdfout), that a page break inside a file does not end the job, and that a TN5250 printer sends no end-of-job record for an empty job.
