### Fixes
- `autoinstall --check` and `autoinstall check` no longer type a command
  while the guest is still busy with the previous one.  A step that types
  or presses a key now waits until W1 invites input, not only until the
  screen has stopped changing.  On a slow host the old wait could type
  `// LOAD` while RPGC was still compiling, which lost it and ended the check
  with SYS-1158 "RUN statement must be preceded by a LOAD statement".

### Testing
- The TN5250 test driver's `type_into`, `type_at` and `type_field` calls,
  the new `type_at_cursor`, and the e2e gates' command line now wait until
  their field is an input field and the guest invites input.  SEU paints its
  prompt before its entry line, so `e2e_compile_run_print` and
  `e2e_panic_under_load` could fail on slow (coverage) builds by typing into
  SEU's status line.
