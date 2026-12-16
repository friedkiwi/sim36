### Fixes

- SSP Release 1 disk IPLs get past `#MSTR` again. Its trace request to control-storage transient 0E (request 46) stopped the machine with `request 46 00 is not a modelled shape`. It now gets the answer the Advanced/36 control storage gives when no `#SYSTRAC` trace control area is in storage: return code 01, trace status 00.
