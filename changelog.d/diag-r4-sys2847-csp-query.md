### Changes
- The `csp` trace now names the control storage query that SSP R4 and R5
  make just before "IPL from disk" (transient 03 with a header of 88), says
  that SIM/36 leaves the answer buffer unchanged, and shows the byte R4 then
  reads as SYS-2847 "Other tasks are running". That message on R4 comes from
  this query, not from a task that does not end.

### Testing
- New gate `csp_query_transient` checks that the query leaves the caller's
  buffer unchanged and that the trace reports it.
