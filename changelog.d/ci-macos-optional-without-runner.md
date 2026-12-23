### Testing
- A CI run no longer fails when GitHub has no macOS machine for it: the run passes with a "macOS not tested" warning.
  A macOS build or test failure still fails the run, and a release still needs the macOS build.
