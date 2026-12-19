### Testing
- The `snusnu_s36_pair` and `mlca_primary` gates now wait for their QA
  concentrator the way `snusnu_qa` does: first its "QA accounts" log line,
  then the port accepting, then the process still running with no failed
  listen a moment later, trying another free port if it lost the one it
  picked.  Before, a port that accepted was taken as ready, so another server
  holding it could have the guests talk to the wrong concentrator.  The
  three gates share this in `test/snusnu-qa-listen.sh`.  `snusnu_s36_pair`
  also takes an already built QA concentrator from `SNUSNU_QA_CONCENTRATOR`,
  so it runs without Go, and it no longer leaves its temporary directory
  behind when the concentrator fails to start.
