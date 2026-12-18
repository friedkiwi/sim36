### Testing
- The `comm_enable` gate no longer fails now and then when another test run on
  the same machine also runs it.  Its snusnu QA concentrator listens on the
  fixed port 18082, so the gate now runs in a private network namespace (or on
  the shared port lock where namespaces are not available), and it checks that
  the concentrator it talks to is its own.
