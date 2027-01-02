### Fixes
- On the Advanced/36 control storage processor the system queue space filled
  up with every command until SSP stopped with "cannot assign a request block".
  SSP gets back all of an area it frees, and a task that ends gives back its
  task block, its request blocks and the areas queued to it. Later commands no
  longer get slower.

### Changes
- A checkpoint saved by this version does not load in 0.6.1 and earlier.
  Theirs still load here.

### Testing
- Unit tests for the system queue space: an area is freed whole, adjacent free
  areas merge, an ended task's storage comes back, and both checkpoint forms load.
