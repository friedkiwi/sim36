### Testing
- Nine more volume gates run on the volumes autoinstall builds, so they no
  longer need the licensed SSP 7.5 volume: csp_query_transient,
  storage_svcs, udt_walk and volume_inspection (r5, r5.1, r4, r3),
  atr_ownership and ipl_source (r5, r4, r3), cnfigssp_print_regression and
  cnfigssp_tn5250_printer_regression (r5, r4, r3, r5.1) and
  catalog_regression (r5).  They take the values that differ between
  releases from the volume at run time (a #RPGLIB member, the #LIBRARY
  extent, sector 26, the UDT walk's records, the first SVC 11 return) and
  find CATALOG's fields by their captions.  On r5 the printer gates and
  CATALOG give the machine its system printer at 1.0, where the r5 volume
  configures it.  They still pass on the licensed volume.
- New unit tests on synthetic inputs cover what only SSP 7.5 on an
  Advanced/36 reaches: the unit definition table's LAN, storage and 3487
  console records and the walk's other arms, transient 3E (the hosted-M36
  TFRM36 transfer list) and transient 37's set date and time.
