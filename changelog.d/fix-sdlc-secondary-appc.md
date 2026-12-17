### Fixes
- Two System/36 guests can now hold APPC sessions with each other over
  snusnu links. A guest configured as the SDLC secondary is now handled
  properly in four ways:
  - It answers the partner's XID with the XID from its line configuration.
  - It reports the configured station address.
  - On contact, it reports the partner's XID before the SNRM. Before this
    fix, SSP ended the line task with MIC 2115.
  - Sends whose data lies in a task work area reach the line. These
    include APPC's FMH-5 Attach and CNOS. Before this fix, the PIU went
    out without its data.

### Testing
- New gate `snusnu_s36_pair`: two guests start an APPC session group with
  each other through a local snusnu QA concentrator.
