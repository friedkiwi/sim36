### Testing
- macOS builds and tests run as a workflow of their own, started and watched by the CI run. A CI run no longer fails when
  GitHub has no macOS machine for it; it warns that macOS was not tested. A macOS build or test failure still fails it.
