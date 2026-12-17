### Fixes
- SSP Release 4 no longer reports SYS-2847 "Other tasks are running" when
  you press Enter at "IPL from disk". Just before that IPL, SSP R4 and R5
  read the control processor's task table (transient 03 with a header of
  88). SIM/36 now answers with the table a System/36 control processor
  holds after IPL with no other task running, decoded from the 5360, 5362,
  5363 and 5364 microcode. SIM/36 used to leave SSP's buffer unchanged,
  which R4 read as another task running. `autoinstall r4` no longer has to
  answer the message, and R4 now goes on to the IPL as R5 does.

### Testing
- The `csp_query_transient` gate runs R4's and R5's reads, checks the bytes
  they get back, and checks that a read outside the modelled table is
  refused and leaves the buffer unchanged. New unit tests cover the table
  and the read.
