### Fixes

- A refused SVC 51 (task work area access, which SEU uses for its work file) now says why the machine stopped: the disk address, the sectors, and for a translated buffer the logical pages the transfer spans and which page's translation register has no frame. It used to stop with "handler returned false without a diagnostic".

### Testing

- New unit test: SVC 51 reads seven sectors through a translated buffer that crosses into a second, nonadjacent page frame, and names the unmapped page when the second page has none.
- The SSP 5.1 gate (`ssp51_install`) now also runs a 60-statement SEU session, saves it, reopens the member and reads every statement back.
