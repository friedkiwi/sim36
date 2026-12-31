### Fixes
- `POWER OFF` on SSP 7.5 with the advanced36 CSP switches the machine off. It used to stop with "SVC not serviced", because SSP's power-off call (`SVC 50`, transient 22) was not supported.
