### Fixes
- A System/36 configured as the primary SDLC station can now contact a partner over a snusnu link. Its SNRM is
  answered by the link as soon as the circuit to the partner is open, and the partner is told the link is ready.
  Before, the SNRM waited for the partner to signal its own link ready, which snusnu routers and services never do,
  so the SNRM timed out after 24 seconds and SSP took the line down.
