### Fixes

- After a few SEU or RPGC jobs, SSP stopped the machine with "SVC 51 handler returned false" or a level-5 protection check in the work station data management (#WDDA, #WDDB). Every display output kept the small area SSP takes for it from the work station work space, so the space ran out. The controller now gives the area back when it handles that output, as the Advanced/36 does, and the space stays free however many jobs run.
- A free of work space that is already free, or that runs past the end of the space, is now refused and leaves the space unchanged, instead of counting the same space as free twice.

### Changes

- Read Input Fields copies the terminal's fields into the work station work space only while the unit block still names an area there. Once the area is given back, the fields go only to the read's own destination. Otherwise they would overwrite whatever SVC 2C has since put at that place, which made SSP report SYS-5465 (screen format not found) at the attended IPL's overrides.
- The attended IPL reaches its idle wait after the operator's answer in 58117 instructions instead of 58184, because SVC 2C no longer searches past leaked areas. The `live_monitor` and `snapshot` gates pin the new count, and `ipl_unattended_main_session` pins the new Read Input Fields trace line.

### Testing

- Doctests cover the controller's free of the unit block's output area, an SVC 2C area given back by forty display outputs in a row, and the refused double free. The `ssp51_install` gate runs five more SEU and RPGC jobs after the first, which used to exhaust the space.
