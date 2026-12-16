### Features

- `set machine storage <n>K` installs a smaller main storage size that the model was also sold with, and `set machine storage default` returns to the largest. `show machine` lists each model's sizes, and `save config` and snapshots keep a chosen size.

### Fixes

- Each machine model now presents the main storage it was sold with: 1024K on a 5364, 2048K on a 5362 and 7168K on a 5360. Before, every model presented 8192K. SSP 5.1's CNFIGSSP then proposed a main storage size that it refused itself (valid range 0128-7168). The Advanced/36 models still present 8192K. No source gives the 5363's sizes, so it also keeps 8192K, and `set machine storage` accepts any multiple of 2K from 128K to 8192K for it.

### Changes

- The snapshot format is now version 37. Snapshots from earlier versions cannot be restored.
