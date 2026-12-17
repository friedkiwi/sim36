### Fixes

- A work space that fills up no longer stops SEU and other programs. A work space assign (SVC 2C) whose area would end past the work space now moves the space to a larger task work area allocation and goes on, as the machine does. Before this change it answered Low, and the program ended or stopped the machine.
- An assign that asks to wait for space (Q bit 7) now waits. The task is issued the call again when another task frees work space. Before this change it answered Low.
- Pages a map entry gives from part-way into a work space are now mapped up to the space's high-water mark counted from that page, as the machine maps them. Before this change some of those pages were left protected.
- Disk, tape, diskette, work station, communications and task work area (SVC 51) transfers into a translated buffer now find the buffer through the issuing program's map table and module, as the machine does. Before this change they used the live translation registers, so a transfer into a page those registers did not map was refused.

### Changes

- SVC 2C answers for a work space larger than 64 KB now keep every address bit instead of wrapping at 80FFFF.
- When a translated SVC 51 buffer cannot be placed, the refusal now gives the map table's reason (for example `logical page 12 is in no map entry … nuerio code 81`) instead of an unmapped translation register.

### Testing

- New unit tests for work space growth, the wait for space and the re-issued call, the Low answers, whole-space assigns, the map entry page count, and map-table buffer resolution, all on synthetic storage.
