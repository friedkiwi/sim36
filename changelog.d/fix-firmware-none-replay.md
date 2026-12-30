### Fixes
- `save config` writes `set firmware 5362-panel none` as it was given. It wrote
  a path ending in `none`, which failed when the file was run.
