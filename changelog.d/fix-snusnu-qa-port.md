### Testing
- The `snusnu_qa` gate no longer fails with "address already in use" when
  something else on the machine holds port 18081.  It runs on the host network,
  so its snusnu QA concentrator now listens on a free port the gate picks
  (`SNUSNU_QA_PORT` still fixes one), and the gate checks that the
  concentrator listening there is its own.  It also takes an already built QA
  concentrator from `SNUSNU_QA_CONCENTRATOR`, as `comm_enable` does, so it can
  run without Go.
